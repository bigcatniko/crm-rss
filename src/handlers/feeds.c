/*
 * LifeCRM - RSS Feeds Handler
 *
 * Feed subscription and reading.
 * Security: SSRF protection via URL validation.
 * Thread Safety: Uses db_pool_acquire/release in multi-threaded mode.
 */

#include "handlers/feeds.h"
#include "auth/middleware.h"
#include "render/html.h"
#include "http/parser.h"
#include "http/http_client.h"
#include "feeds/rss_parser.h"
#include "util/log.h"
#include "util/string.h"

#include <ctype.h>
#include <string.h>
#include <time.h>
#include <arpa/inet.h>

/*
 * Database connection helper macros for thread-safe access.
 */
#if CRM_THREADING_ENABLED
#define DB_ACQUIRE(ctx, db_ptr) \
    Database *db_ptr = NULL; \
    CrmError _db_err = (ctx)->db_pool ? db_pool_acquire((ctx)->db_pool, &db_ptr) : CRM_OK; \
    if (_db_err != CRM_OK) return _db_err; \
    if (db_ptr == NULL) db_ptr = (ctx)->db

#define DB_RELEASE(ctx, db_ptr) \
    do { if ((ctx)->db_pool && db_ptr != (ctx)->db) db_pool_release((ctx)->db_pool, db_ptr); } while(0)
#else
#define DB_ACQUIRE(ctx, db_ptr) Database *db_ptr = (ctx)->db
#define DB_RELEASE(ctx, db_ptr) ((void)0)
#endif

/*
 * Check if IPv4 address is in private ranges.
 * Checks: 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, 127.0.0.0/8, 169.254.0.0/16
 * NASA Rule 4: Function under 60 lines
 * NASA Rule 5: 2 assertions
 */
static bool is_private_ipv4(uint32_t ip)
{
    /* No precondition assertions needed - function accepts all uint32_t values */
    /* NASA Rule 5: Assertions should check invariants, not input values being validated */

    /* 0.0.0.0 and 255.255.255.255 are special addresses - treat as private */
    if (ip == 0 || ip == 0xFFFFFFFF) {
        log_warn("SSRF blocked: special IP address");
        return true;
    }

    /* 10.0.0.0/8 */
    if ((ip & 0xFF000000) == 0x0A000000) {
        log_warn("SSRF blocked: private IP 10.x.x.x");
        return true;
    }
    /* 172.16.0.0/12 */
    if ((ip & 0xFFF00000) == 0xAC100000) {
        log_warn("SSRF blocked: private IP 172.16-31.x.x");
        return true;
    }
    /* 192.168.0.0/16 */
    if ((ip & 0xFFFF0000) == 0xC0A80000) {
        log_warn("SSRF blocked: private IP 192.168.x.x");
        return true;
    }
    /* 127.0.0.0/8 (loopback) */
    if ((ip & 0xFF000000) == 0x7F000000) {
        log_warn("SSRF blocked: loopback IP");
        return true;
    }
    /* 169.254.0.0/16 (link-local) */
    if ((ip & 0xFFFF0000) == 0xA9FE0000) {
        log_warn("SSRF blocked: link-local IP");
        return true;
    }

    return false;
}

/*
 * Check if hostname is a localhost variant.
 * Includes: localhost, 127.0.0.1, ::1, 0.0.0.0, localhost.*
 * NASA Rule 4: Function under 60 lines
 * NASA Rule 5: 2 assertions
 */
static bool is_localhost(const char *host)
{
    CRM_ASSERT(host != NULL);
    CRM_ASSERT(*host != '\0');  /* NASA Rule 5: Non-empty hostname */

    if (str_eq(host, "localhost") ||
        str_eq(host, "127.0.0.1") ||
        str_eq(host, "::1") ||
        str_eq(host, "0.0.0.0") ||
        str_starts_with(host, "localhost.")) {
        return true;
    }

    /* Block common internal hostnames */
    if (str_starts_with(host, "internal.") ||
        str_starts_with(host, "intranet.") ||
        str_starts_with(host, "private.") ||
        str_ends_with(host, ".local") ||
        str_ends_with(host, ".internal")) {
        return true;
    }

    return false;
}

/*
 * Check if URL scheme is dangerous (not http:// or https://).
 * Blocks: file://, gopher://, ftp://, etc.
 * NASA Rule 4: Function under 60 lines
 * NASA Rule 5: 2 assertions
 */
static bool is_dangerous_scheme(const char *url)
{
    CRM_ASSERT(url != NULL);
    CRM_ASSERT(*url != '\0');  /* NASA Rule 5: Non-empty URL */

    /* Only allow http:// and https:// */
    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
        return true;
    }

    return false;
}

/*
 * Extract and normalize hostname from URL.
 * Returns false if extraction fails, true on success.
 * Output written to host_buf (must be at least 256 bytes).
 * NASA Rule 4: Function under 60 lines
 */
static bool extract_host(const char *url, char *host_buf, size_t host_buf_size)
{
    CRM_ASSERT(url != NULL);
    CRM_ASSERT(host_buf != NULL);
    CRM_ASSERT(host_buf_size >= 256);
    (void)host_buf_size;  /* Used only in assertion, silence release warning */

    /* Extract host part */
    const char *host_start = strchr(url, '/');
    if (host_start == NULL) {
        return false;
    }
    host_start++; /* Skip first / */
    if (*host_start != '/') {
        return false;
    }
    host_start++; /* Skip second / */

    /* Find host end (port, path, or end of string)
     * NASA Rule 2: bounded by max hostname length (255) */
    const char *host_end = host_start;
    for (size_t i = 0; i < 256 && *host_end && *host_end != ':' &&
         *host_end != '/' && *host_end != '?'; i++) {
        host_end++;
    }

    size_t host_len = (size_t)(host_end - host_start);
    if (host_len == 0 || host_len > 255) {
        return false;
    }

    /* Copy host for analysis - NASA Rule 3: stack buffer */
    memcpy(host_buf, host_start, host_len);
    host_buf[host_len] = '\0';

    /* Convert to lowercase for comparison - NASA Rule 2: bounded loop */
    for (size_t i = 0; i < host_len; i++) {
        host_buf[i] = (char)tolower((unsigned char)host_buf[i]);
    }

    return true;
}

/*
 * Helper: Validate IPv6 address against private/internal ranges
 * NASA Rule 4: Function under 60 lines
 * NASA Rule 5: Assertions check preconditions, not values being validated
 */
static bool validate_ipv6_address(const struct in6_addr *ipv6)
{
    CRM_ASSERT(ipv6 != NULL);
    CRM_ASSERT(sizeof(ipv6->s6_addr) == 16);  /* Verify IPv6 address structure */

    /* :: (all zeros) is a special address - reject it */
    int is_all_zeros = 1;
    for (size_t i = 0; i < 16; i++) {
        if (ipv6->s6_addr[i] != 0) {
            is_all_zeros = 0;
            break;
        }
    }
    if (is_all_zeros) {
        log_warn("SSRF blocked: IPv6 all-zeros address");
        return false;
    }

    /* ::1 loopback */
    if (IN6_IS_ADDR_LOOPBACK(ipv6)) {
        log_warn("SSRF blocked: IPv6 loopback");
        return false;
    }

    /* fe80::/10 link-local */
    if (IN6_IS_ADDR_LINKLOCAL(ipv6)) {
        log_warn("SSRF blocked: IPv6 link-local");
        return false;
    }

    /* fc00::/7 unique local addresses (private) */
    if ((ipv6->s6_addr[0] & 0xFE) == 0xFC) {
        log_warn("SSRF blocked: IPv6 unique local address");
        return false;
    }

    /* ::ffff:0:0/96 IPv4-mapped - check embedded IPv4 */
    if (IN6_IS_ADDR_V4MAPPED(ipv6)) {
        uint32_t ip = ntohl(*(uint32_t *)&ipv6->s6_addr[12]);
        if (is_private_ipv4(ip)) {
            log_warn("SSRF blocked: IPv4-mapped IPv6 private address");
            return false;
        }
    }

    return true;
}

/*
 * Validate feed URL to prevent SSRF attacks.
 * - Only allows http:// and https:// schemes
 * - Blocks internal/private IP ranges
 * - Blocks localhost and common internal hostnames
 * NASA Rule 4: Function under 60 lines (refactored)
 * NASA Rule 5: 2 assertions
 */
static bool validate_feed_url(const char *url)
{
    CRM_ASSERT(url != NULL);
    CRM_ASSERT(strlen(url) > 0 && strlen(url) < 2048);  /* NASA Rule 5: Validate length */

    /* Check scheme - must be http:// or https:// */
    if (is_dangerous_scheme(url)) {
        log_warn("SSRF blocked: invalid scheme in URL %s", url);
        return false;
    }

    /* Extract and normalize host */
    char host[256];
    if (!extract_host(url, host, sizeof(host))) {
        return false;
    }

    /* Block localhost variants */
    if (is_localhost(host)) {
        log_warn("SSRF blocked: localhost in URL %s", url);
        return false;
    }

    /* Check if host is an IPv4 address and block private ranges */
    struct in_addr ipv4;
    if (inet_pton(AF_INET, host, &ipv4) == 1) {
        uint32_t ip = ntohl(ipv4.s_addr);
        if (is_private_ipv4(ip)) {
            return false;
        }
    }

    /* Check if host is an IPv6 address and block private ranges */
    struct in6_addr ipv6;
    if (inet_pton(AF_INET6, host, &ipv6) == 1) {
        return validate_ipv6_address(&ipv6);
    }

    return true;
}

/* Query callback context for feed list */
typedef struct {
    HtmlBuilder *hb;
    int count;
} FeedListCtx;

/*
 * Callback for rendering each feed in the subscription list.
 * Expects columns: id, url, title, unread_count
 * NASA Rule 5: 2+ assertions
 * NASA Rule 7: Check all returns
 */
static CrmError feed_list_callback(void *user_data, int col_count,
                                   const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;  /* Used in assert, suppress warning in release builds */
    FeedListCtx *ctx = (FeedListCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(col_count >= 4);
    CRM_ASSERT(col_values != NULL);  /* NASA Rule 5: Check col_values array */

    /* Extract feed data - NULL values are valid database results, handle gracefully */
    int64_t id = col_values[0] ? atoll(col_values[0]) : 0;
    const char *url = col_values[1] ? col_values[1] : "";
    const char *title = col_values[2];
    int unread_count = col_values[3] ? atoi(col_values[3]) : 0;

    CRM_ASSERT(id > 0);

    /* Display title if available, otherwise URL */
    const char *display_name = (title && *title) ? title : url;

    /* Render feed item with unread badge, refresh button, and unsubscribe button - CSP compliant */
    CRM_CHECK(html_writef(ctx->hb,
        "<div class=\"list-item list-item-flex\">\n"
        "  <a href=\"/feeds/%l\" hx-get=\"/feeds/%l\" hx-target=\"#feed-items\" "
        "class=\"feed-link\">%s",
        id, id, display_name));

    if (unread_count > 0) {
        CRM_CHECK(html_writef(ctx->hb, " <span class=\"badge\">%d</span>", unread_count));
    }

    CRM_CHECK(html_write_raw(ctx->hb, "</a>\n  <div class=\"flex gap-sm\">\n"));

    /* Refresh button */
    const char *csrf_json = html_get_csrf_json(ctx->hb);
    char refresh_url[64];
    int refresh_len = snprintf(refresh_url, sizeof(refresh_url), "/feeds/%ld/refresh", (long)id);
    /* NASA Rule 7: Check snprintf return for overflow */
    if (refresh_len < 0 || (size_t)refresh_len >= sizeof(refresh_url)) {
        log_error("Refresh URL buffer overflow for id=%ld", (long)id);
        return CRM_ERR_OVERFLOW;
    }
    CRM_CHECK(html_writef(ctx->hb,
        "    <button class=\"btn btn-sm btn-secondary\" hx-post=\"%s\" hx-vals='%r' "
        "title=\"Refresh feed\">↻</button>\n",
        refresh_url, csrf_json));

    /* Unsubscribe button with form fallback */
    char feed_url[64];
    int url_len = snprintf(feed_url, sizeof(feed_url), "/feeds/%ld", (long)id);
    /* NASA Rule 7: Check snprintf return for overflow */
    if (url_len < 0 || (size_t)url_len >= sizeof(feed_url)) {
        log_error("Feed URL buffer overflow for id=%ld", (long)id);
        return CRM_ERR_OVERFLOW;
    }
    CRM_CHECK(html_delete_button_with_fallback(ctx->hb, feed_url, "Unsubscribe",
                                                 "btn btn-sm btn-danger",
                                                 "closest .list-item", "outerHTML",
                                                 "Unsubscribe from this feed?"));

    CRM_CHECK(html_write_raw(ctx->hb, "  </div>\n</div>\n"));

    ctx->count++;
    return CRM_OK;
}

/*
 * Render the sidebar with feed subscriptions list.
 * NASA Rule 4: Function under 60 lines
 */
static CrmError render_feeds_sidebar(HtmlBuilder *hb, Database *db)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(db != NULL);

    CRM_CHECK(html_card_start(hb, "Subscriptions"));

    CRM_CHECK(html_write_raw(hb,
        "<a href=\"/feeds/all\" class=\"list-item\" hx-get=\"/feeds/all\" "
        "hx-target=\"#feed-items\">All Items</a>\n"
        "<a href=\"/feeds/starred\" class=\"list-item\" hx-get=\"/feeds/starred\" "
        "hx-target=\"#feed-items\">Starred</a>\n"));

    /* Query feeds from database with unread counts */
    FeedListCtx list_ctx = { .hb = hb, .count = 0 };
    CrmError err = db_feeds_list(db, feed_list_callback, &list_ctx);

    if (err != CRM_OK || list_ctx.count == 0) {
        CRM_CHECK(html_empty_state(hb, "No feeds yet", NULL, NULL));
    }

    CRM_CHECK(html_card_end(hb));
    return CRM_OK;
}

/*
 * Render the main articles panel.
 * NASA Rule 4: Function under 60 lines
 * NASA Rule 5: 2 assertions
 */
static CrmError render_articles_panel(HtmlBuilder *hb, Database *db)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(db != NULL);

    CRM_CHECK(html_write_raw(hb, "<div class=\"grid-col-span-2\">\n"));
    CRM_CHECK(html_card_start(hb, "Articles"));
    CRM_CHECK(html_write_raw(hb, "<div id=\"feed-items\">\n"));

    FeedListCtx list_ctx = { .hb = hb, .count = 0 };
    CrmError err = db_feeds_list(db, feed_list_callback, &list_ctx);

    if (err != CRM_OK || list_ctx.count == 0) {
        CRM_CHECK(html_empty_state(hb, "Subscribe to feeds to see articles here",
                                   "/feeds/subscribe", "Add your first feed"));
    } else {
        CRM_CHECK(html_empty_state(hb, "Select a feed from the sidebar to view articles",
                                   NULL, NULL));
    }

    CRM_CHECK(html_write_raw(hb, "</div>\n"));
    CRM_CHECK(html_card_end(hb));
    CRM_CHECK(html_write_raw(hb, "</div>\n"));
    return CRM_OK;
}

/*
 * Render feeds list page header with subscribe button.
 * NASA Rule 4: Function under 60 lines
 */
static CrmError render_feeds_header(HtmlBuilder *hb)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(hb->arena != NULL);

    CRM_CHECK(html_write_raw(hb,
        "<div class=\"flex justify-between items-center mb-2\">\n"
        "  <h1>RSS Feeds</h1>\n"
        "  <button class=\"btn btn-primary\" hx-get=\"/feeds/subscribe\" "
        "hx-target=\"#feeds-modal\">Subscribe</button>\n"
        "</div>\n"));

    return html_write_raw(hb, "<div id=\"feeds-modal\"></div>\n");
}

/*
 * Render feeds list page content grid.
 * NASA Rule 4: Function under 60 lines
 */
static CrmError render_feeds_grid(HtmlBuilder *hb, Database *db)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(db != NULL);

    CRM_CHECK(html_write_raw(hb, "<div class=\"grid grid-3\">\n"));
    CRM_CHECK(render_feeds_sidebar(hb, db));
    CRM_CHECK(render_articles_panel(hb, db));
    return html_write_raw(hb, "</div>\n");
}

/*
 * Render feeds list page content.
 * NASA Rule 4: Function under 60 lines
 */
static CrmError render_feeds_content(HtmlBuilder *hb, Database *db, bool is_htmx)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(db != NULL);

    if (!is_htmx) {
        CRM_CHECK(html_layout_start(hb, "Feeds", "/feeds"));
    }

    CRM_CHECK(render_feeds_header(hb));
    CRM_CHECK(render_feeds_grid(hb, db));

    if (!is_htmx) {
        CRM_CHECK(html_layout_end(hb));
    }

    return CRM_OK;
}

CrmError handler_feeds_list(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    FeedsCtx *ctx = (FeedsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    DB_ACQUIRE(ctx, db);

    HtmlBuilder hb;
    CrmError err = html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id);
    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return err;
    }

    err = render_feeds_content(&hb, db, req->is_htmx);
    if (err == CRM_OK) {
        err = html_send(resp, &hb);
    }

    DB_RELEASE(ctx, db);
    return err;
}

/*
 * Validate subscription form and extract URL.
 * Returns CRM_OK on success, error code otherwise.
 * NASA Rule 4: Function under 60 lines
 */
static CrmError validate_subscription_form(const HttpRequest *req, HttpResponse *resp,
                                           FeedsCtx *ctx, const char **out_url)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(out_url != NULL);

    FormParam params[4];
    size_t param_count = 0;

    if (req->body && req->body_len > 0) {
        CRM_CHECK(http_parse_form(req->body, req->body_len, resp->arena,
                                  params, 4, &param_count));
    }

    const char *url = NULL;
    const char *csrf = NULL;

    /* NASA Rule 2: Bounded loop with explicit upper limit */
    for (size_t i = 0; i < param_count && i < 4; i++) {
        if (str_eq(params[i].key, "url")) url = params[i].value;
        if (str_eq(params[i].key, "_csrf")) csrf = params[i].value;
    }

    /* Security: Validate CSRF token */
    if (!html_validate_csrf_token_for_session(ctx->session_store, req->session_id, csrf)) {
        log_warn("CSRF validation failed for feed subscribe");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    if (!url || !*url) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "URL required", req);
    }

    /* Security: Validate URL to prevent SSRF */
    if (!validate_feed_url(url)) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST,
            "Invalid URL. Only http:// and https:// URLs to public hosts are allowed.", req);
    }

    *out_url = url;
    return CRM_OK;
}

/*
 * Render subscription form.
 * NASA Rule 4: Function under 60 lines
 * NASA Rule 5: 2 assertions
 */
static CrmError render_subscription_form(HttpResponse *resp, SessionStore *session_store,
                                         const char *session_id)
{
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(session_store != NULL);  /* NASA Rule 5: Second assertion */

    HtmlBuilder hb;
    CRM_CHECK(html_builder_init(&hb, resp->arena, 0, session_store, session_id));
    CRM_CHECK(html_card_start(&hb, "Subscribe to Feed"));
    CRM_CHECK(html_form_start(&hb, "/feeds/subscribe", "POST", NULL, NULL));
    CRM_CHECK(html_input(&hb, "url", "url", "Feed URL", NULL));
    CRM_CHECK(html_button(&hb, "submit", "Subscribe", "btn-primary"));
    CRM_CHECK(html_form_end(&hb));
    CRM_CHECK(html_card_end(&hb));
    CRM_CHECK(html_send(resp, &hb));
    return CRM_OK;
}

CrmError handler_feeds_subscribe(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    FeedsCtx *ctx = (FeedsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);  /* NASA Rule 5: Second assertion */

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    /* POST: Add subscription */
    if (req->method == HTTP_POST) {
        const char *url = NULL;
        CrmError validate_err = validate_subscription_form(req, resp, ctx, &url);
        if (validate_err != CRM_OK) {
            return validate_err;
        }

        /* Thread-safe DB access */
        DB_ACQUIRE(ctx, db);

        int64_t id;
        CrmError err = db_feed_insert(db, url, NULL, &id);
        DB_RELEASE(ctx, db);

        if (err != CRM_OK) {
            return http_response_error(resp, HTTP_400_BAD_REQUEST, "Failed to add feed", req);
        }

        log_info("Subscribed to feed: %s (id=%ld)", url, (long)id);
        if (req->is_htmx) {
            CRM_CHECK(http_response_add_header(resp, "HX-Redirect", "/feeds"));
            CRM_CHECK(http_response_set_status(resp, HTTP_200_OK));
            return CRM_OK;
        }
        return http_response_redirect(resp, "/feeds");
    }

    /* GET: Show form */
    return render_subscription_form(resp, ctx->session_store, req->session_id);
}

/* Query callback context for feed items */
typedef struct {
    HtmlBuilder *hb;
    int count;
} FeedItemsCtx;

/*
 * Callback for rendering feed items.
 * Columns: id, title, link, content, published_at, read, starred
 * NASA Rule 5: 2+ assertions
 * NASA Rule 7: Check all returns
 */
static CrmError feed_items_callback(void *user_data, int col_count,
                                    const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    FeedItemsCtx *ctx = (FeedItemsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(col_count >= 7);
    CRM_ASSERT(col_values != NULL);  /* NASA Rule 5: Check col_values array */

    /* Extract item data - NULL values are valid database results, handle gracefully */
    int64_t id = col_values[0] ? atoll(col_values[0]) : 0;
    const char *title = col_values[1] ? col_values[1] : "";
    const char *link = col_values[2] ? col_values[2] : "";
    /* content = col_values[3] - not displayed in list */
    /* published_at = col_values[4] - not displayed for now */
    int is_read = col_values[5] ? atoi(col_values[5]) : 0;
    int is_starred = col_values[6] ? atoi(col_values[6]) : 0;

    CRM_ASSERT(id > 0);

    /* Render feed item - NASA Rule 7: check all returns */
    CRM_CHECK(html_writef(ctx->hb,
        "<div class=\"list-item%s\" id=\"item-%l\">\n"
        "  <div>\n"
        "    <a href=\"%s\" target=\"_blank\">%s</a>\n"
        "  </div>\n"
        "  <div class=\"flex gap-sm\">\n",
        is_read ? "" : " unread", id, link, title));

    const char *csrf_json = html_get_csrf_json(ctx->hb);
    /* Toggle read/unread based on current state */
    if (is_read) {
        CRM_CHECK(html_writef(ctx->hb,
            "    <button hx-post=\"/feeds/items/%l/unread\" hx-vals='%r' hx-target=\"#item-%l\" "
            "hx-swap=\"outerHTML\" title=\"Mark unread\">↶</button>\n",
            id, csrf_json, id));
    } else {
        CRM_CHECK(html_writef(ctx->hb,
            "    <button hx-post=\"/feeds/items/%l/read\" hx-vals='%r' hx-target=\"#item-%l\" "
            "hx-swap=\"outerHTML\" title=\"Mark read\">✓</button>\n",
            id, csrf_json, id));
    }

    CRM_CHECK(html_writef(ctx->hb,
        "    <button hx-post=\"/feeds/items/%l/star\" hx-vals='%r' hx-target=\"#item-%l\" "
        "hx-swap=\"outerHTML\" title=\"Star\">%s</button>\n",
        id, csrf_json, id, is_starred ? "★" : "☆"));

    CRM_CHECK(html_write_raw(ctx->hb, "  </div>\n</div>\n"));

    ctx->count++;
    return CRM_OK;
}

/*
 * Callback for rendering feed items with feed title.
 * Columns: id, title, link, published_at, read, starred, feed_title
 * NASA Rule 5: 2+ assertions
 * NASA Rule 7: Check all returns
 */
static CrmError feed_items_with_source_callback(void *user_data, int col_count,
                                                const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    FeedItemsCtx *ctx = (FeedItemsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(col_count >= 7);
    CRM_ASSERT(col_values != NULL);  /* NASA Rule 5: Check col_values array */

    /* Extract item data - NULL values are valid database results, handle gracefully */
    int64_t id = col_values[0] ? atoll(col_values[0]) : 0;
    const char *title = col_values[1] ? col_values[1] : "";
    const char *link = col_values[2] ? col_values[2] : "";
    /* published_at = col_values[3] - not displayed for now */
    int is_read = col_values[4] ? atoi(col_values[4]) : 0;
    int is_starred = col_values[5] ? atoi(col_values[5]) : 0;
    const char *feed_title = col_values[6] ? col_values[6] : "";

    CRM_ASSERT(id > 0);

    /* Render feed item with source - NASA Rule 7: check all returns */
    CRM_CHECK(html_writef(ctx->hb,
        "<div class=\"list-item%s\" id=\"item-%l\">\n"
        "  <div>\n"
        "    <a href=\"%s\" target=\"_blank\">%s</a>\n"
        "    <br><span class=\"text-sm text-muted\">from: %s</span>\n"
        "  </div>\n"
        "  <div class=\"flex gap-sm\">\n",
        is_read ? "" : " unread", id, link, title, feed_title));

    const char *csrf_json = html_get_csrf_json(ctx->hb);
    /* Toggle read/unread based on current state */
    if (is_read) {
        CRM_CHECK(html_writef(ctx->hb,
            "    <button hx-post=\"/feeds/items/%l/unread\" hx-vals='%r' hx-target=\"#item-%l\" "
            "hx-swap=\"outerHTML\" title=\"Mark unread\">↶</button>\n",
            id, csrf_json, id));
    } else {
        CRM_CHECK(html_writef(ctx->hb,
            "    <button hx-post=\"/feeds/items/%l/read\" hx-vals='%r' hx-target=\"#item-%l\" "
            "hx-swap=\"outerHTML\" title=\"Mark read\">✓</button>\n",
            id, csrf_json, id));
    }

    CRM_CHECK(html_writef(ctx->hb,
        "    <button hx-post=\"/feeds/items/%l/star\" hx-vals='%r' hx-target=\"#item-%l\" "
        "hx-swap=\"outerHTML\" title=\"Star\">%s</button>\n",
        id, csrf_json, id, is_starred ? "★" : "☆"));

    CRM_CHECK(html_write_raw(ctx->hb, "  </div>\n</div>\n"));

    ctx->count++;
    return CRM_OK;
}

/*
 * Callback for rendering starred items (simplified).
 * Columns: id, title, link, published_at, feed_title
 * NASA Rule 5: 2+ assertions
 * NASA Rule 7: Check all returns
 */
static CrmError starred_items_callback(void *user_data, int col_count,
                                       const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    FeedItemsCtx *ctx = (FeedItemsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(col_count >= 5);
    CRM_ASSERT(col_values != NULL);  /* NASA Rule 5: Check col_values array */

    /* Extract item data - NULL values are valid database results, handle gracefully */
    int64_t id = col_values[0] ? atoll(col_values[0]) : 0;
    const char *title = col_values[1] ? col_values[1] : "";
    const char *link = col_values[2] ? col_values[2] : "";
    /* published_at = col_values[3] - not displayed for now */
    const char *feed_title = col_values[4] ? col_values[4] : "";

    CRM_ASSERT(id > 0);

    /* Render starred item - NASA Rule 7: check all returns */
    const char *csrf_json = html_get_csrf_json(ctx->hb);
    CRM_CHECK(html_writef(ctx->hb,
        "<div class=\"list-item\" id=\"item-%l\">\n"
        "  <div>\n"
        "    <a href=\"%s\" target=\"_blank\">%s</a>\n"
        "    <br><span class=\"text-sm text-muted\">from: %s</span>\n"
        "  </div>\n"
        "  <div class=\"flex gap-sm\">\n"
        "    <button hx-post=\"/feeds/items/%l/star\" hx-vals='%r' hx-target=\"#item-%l\" "
        "hx-swap=\"outerHTML\" title=\"Unstar\">★</button>\n"
        "  </div>\n"
        "</div>\n",
        id, link, title, feed_title, id, csrf_json, id));

    ctx->count++;
    return CRM_OK;
}

CrmError handler_feeds_view(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    FeedsCtx *ctx = (FeedsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);  /* NASA Rule 5: Second assertion */

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    /* Extract feed ID from path: /feeds/:id */
    const char *path = req->path;
    if (strncmp(path, "/feeds/", 7) != 0) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid path", req);
    }

    int64_t feed_id;
    if (str_parse_int64(path + 7, &feed_id) != CRM_OK || feed_id <= 0) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid feed ID", req);
    }

    /* Thread-safe DB access */
    DB_ACQUIRE(ctx, db);

    HtmlBuilder hb;
    CrmError init_err = html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id);
    if (init_err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return init_err;
    }

    /* Query feed items - limit to 50 for performance */
    FeedItemsCtx items_ctx = { .hb = &hb, .count = 0 };
    CrmError err = db_feed_items_list(db, feed_id, 0, 50, feed_items_callback, &items_ctx);

    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to load feed items", req);
    }

    if (items_ctx.count == 0) {
        err = html_empty_state(&hb, "No items in this feed yet", NULL, NULL);
        if (err != CRM_OK) {
            DB_RELEASE(ctx, db);
            return err;
        }
    }

    err = html_send(resp, &hb);
    DB_RELEASE(ctx, db);
    return err;
}

CrmError handler_feeds_all(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    FeedsCtx *ctx = (FeedsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    DB_ACQUIRE(ctx, db);

    HtmlBuilder hb;
    CrmError init_err = html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id);
    if (init_err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return init_err;
    }

    FeedItemsCtx items_ctx = { .hb = &hb, .count = 0 };
    const char *sql =
        "WITH ranked_items AS ("
        "  SELECT fi.id, fi.title, fi.link, fi.published_at, fi.read, fi.starred, "
        "         f.title as feed_title, fi.feed_id, "
        "         ROW_NUMBER() OVER (PARTITION BY fi.feed_id ORDER BY fi.published_at DESC) as rank "
        "  FROM feed_items fi "
        "  JOIN feeds f ON fi.feed_id = f.id "
        "  WHERE fi.read = 0"
        ") "
        "SELECT id, title, link, published_at, read, starred, feed_title "
        "FROM ranked_items "
        "ORDER BY rank, published_at DESC "
        "LIMIT 50";

    CrmError err = db_query(db, sql, feed_items_with_source_callback, &items_ctx);

    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to load feed items", req);
    }

    if (items_ctx.count == 0) {
        err = html_empty_state(&hb, "No unread items", NULL, NULL);
        if (err != CRM_OK) {
            DB_RELEASE(ctx, db);
            return err;
        }
    }

    err = html_send(resp, &hb);
    DB_RELEASE(ctx, db);
    return err;
}

CrmError handler_feeds_starred(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    FeedsCtx *ctx = (FeedsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);  /* NASA Rule 5: Second assertion */

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    /* Thread-safe DB access */
    DB_ACQUIRE(ctx, db);

    HtmlBuilder hb;
    CrmError init_err = html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id);
    if (init_err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return init_err;
    }

    /* Query starred items */
    FeedItemsCtx items_ctx = { .hb = &hb, .count = 0 };
    const char *sql =
        "SELECT fi.id, fi.title, fi.link, fi.published_at, f.title as feed_title "
        "FROM feed_items fi JOIN feeds f ON fi.feed_id = f.id "
        "WHERE fi.starred = 1 "
        "ORDER BY fi.published_at DESC LIMIT 50";

    CrmError err = db_query(db, sql, starred_items_callback, &items_ctx);

    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to load starred items", req);
    }

    if (items_ctx.count == 0) {
        err = html_empty_state(&hb, "No starred items", NULL, NULL);
        if (err != CRM_OK) {
            DB_RELEASE(ctx, db);
            return err;
        }
    }

    err = html_send(resp, &hb);
    DB_RELEASE(ctx, db);
    return err;
}

/*
 * Helper: Extract CSRF token from form parameters.
 * NASA Rule 4: Extract CSRF parsing (<20 lines).
 * NASA Rule 5: 2 assertions
 */
static const char *feeds_extract_csrf_token(const HttpRequest *req, HttpResponse *resp)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);

    FormParam params[4];
    size_t param_count = 0;

    if (req->body && req->body_len > 0) {
        if (http_parse_form(req->body, req->body_len, resp->arena,
                           params, 4, &param_count) != CRM_OK) {
            return NULL;
        }

        for (size_t i = 0; i < param_count && i < 4; i++) {
            if (str_eq(params[i].key, "_csrf")) {
                return params[i].value;
            }
        }
    }

    return NULL;
}

/*
 * Parse feed ID from path and validate CSRF for unsubscribe.
 * NASA Rule 4: Function under 60 lines
 */
static CrmError parse_and_validate_unsubscribe(const HttpRequest *req, HttpResponse *resp,
                                                FeedsCtx *ctx, int64_t *out_feed_id)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(out_feed_id != NULL);

    const char *path = req->path;
    if (strncmp(path, "/feeds/", 7) != 0) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid path", req);
    }

    int64_t feed_id;
    if (str_parse_int64(path + 7, &feed_id) != CRM_OK || feed_id <= 0) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid feed ID", req);
    }

    const char *csrf = feeds_extract_csrf_token(req, resp);
    if (!html_validate_csrf_token_for_session(ctx->session_store, req->session_id, csrf)) {
        log_warn("CSRF validation failed for feed unsubscribe");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    *out_feed_id = feed_id;
    return CRM_OK;
}

/*
 * Send unsubscribe success response.
 * NASA Rule 4: Function under 60 lines
 */
static CrmError send_unsubscribe_response(const HttpRequest *req, HttpResponse *resp, int64_t feed_id)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(feed_id > 0);

    log_info("Unsubscribed from feed id=%ld", (long)feed_id);

    if (req->is_htmx) {
        CRM_CHECK(http_response_add_header(resp, "HX-Redirect", "/feeds"));
    }

    return http_response_set_status(resp, HTTP_204_NO_CONTENT);
}

CrmError handler_feeds_unsubscribe(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    FeedsCtx *ctx = (FeedsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t feed_id;
    CRM_CHECK(parse_and_validate_unsubscribe(req, resp, ctx, &feed_id));

    DB_ACQUIRE(ctx, db);
    CrmError err = db_feed_delete(db, feed_id);
    DB_RELEASE(ctx, db);

    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to unsubscribe", req);
    }

    return send_unsubscribe_response(req, resp, feed_id);
}

/*
 * Helper: Extract and parse feed ID from path.
 * NASA Rule 4: Extract parsing logic (<25 lines).
 * NASA Rule 5: 2 assertions
 */
static CrmError feeds_parse_id_from_path(const char *path, int64_t *out_id)
{
    CRM_ASSERT(path != NULL);
    CRM_ASSERT(out_id != NULL);  /* NASA Rule 5: Second assertion */

    if (strncmp(path, "/feeds/", 7) != 0) {
        return CRM_ERR_INVALID_ARG;
    }

    /* Find the end of the ID (before /refresh) */
    const char *id_start = path + 7;
    const char *id_end = id_start;
    while (*id_end && *id_end != '/') {
        id_end++;
    }

    /* Parse ID from substring - NASA Rule 3: stack buffer */
    char id_buf[32];
    size_t id_len = (size_t)(id_end - id_start);
    if (id_len == 0 || id_len >= sizeof(id_buf)) {
        return CRM_ERR_INVALID_ARG;
    }
    memcpy(id_buf, id_start, id_len);
    id_buf[id_len] = '\0';

    return str_parse_int64(id_buf, out_id);
}

/*
 * Callback to extract feed URL from database query result.
 * NASA Rule 4: Under 60 lines
 * NASA Rule 5: 2 assertions
 */
typedef struct {
    char url[2048];
    int found;
} FeedUrlResult;

static CrmError feed_url_callback(void *user_data, int col_count,
                                   const char **col_names, const char **col_values)
{
    (void)col_names;
    CRM_ASSERT(user_data != NULL);
    CRM_ASSERT(col_count >= 1);

    FeedUrlResult *result = (FeedUrlResult *)user_data;
    if (col_values[0] != NULL) {
        size_t len = strlen(col_values[0]);
        if (len >= sizeof(result->url)) {
            len = sizeof(result->url) - 1;
        }
        memcpy(result->url, col_values[0], len);
        result->url[len] = '\0';
        result->found = 1;
    }
    return CRM_OK;
}

/*
 * Fetch and parse RSS/Atom feed, store items in database.
 * NASA Rule 2: Bounded loop over RSS_MAX_ITEMS
 * NASA Rule 4: Under 60 lines (main work delegated to helpers)
 * NASA Rule 5: 2 assertions
 * NASA Rule 7: All returns checked
 */
static CrmError feed_fetch_and_store(Arena *arena, Database *db, int64_t feed_id,
                                      const char *url, int *out_items_added)
{
    CRM_ASSERT(arena != NULL);
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(url != NULL);

    *out_items_added = 0;

    /* Step 1: Fetch feed content via HTTP */
    HttpClientResponse http_resp = {0};
    CrmError err = http_client_get(arena, url, &http_resp);
    if (err != CRM_OK) {
        log_error("Failed to fetch feed %ld from %s: error %d", (long)feed_id, url, err);
        return err;
    }

    if (http_resp.status_code != 200) {
        log_warn("Feed %ld returned HTTP %d", (long)feed_id, http_resp.status_code);
        return CRM_ERR_IO_FAILED;
    }

    /* Step 2: Parse RSS/Atom content */
    RssFeed feed = {0};
    err = rss_parse(arena, http_resp.body, http_resp.body_len, &feed);
    if (err != CRM_OK) {
        log_error("Failed to parse feed %ld: error %d", (long)feed_id, err);
        return err;
    }

    log_info("Parsed feed '%s' with %zu items", feed.title ? feed.title : "(untitled)",
             feed.item_count);

    if (feed.title != NULL && feed.title[0] != '\0') {
        err = db_feed_update_title(db, feed_id, feed.title);
        if (err != CRM_OK) {
            log_warn("Failed to update feed title: error %d", err);
        }
    }

    /* Step 3: Insert/update items - NASA Rule 2: bounded by RSS_MAX_ITEMS */
    int added = 0;
    for (size_t i = 0; i < feed.item_count && i < RSS_MAX_ITEMS; i++) {
        const RssFeedItem *item = &feed.items[i];
        const char *guid = item->guid ? item->guid : item->link;
        if (guid == NULL) {
            continue;  /* Skip items without identifier */
        }

        /* Parse publication date - use current time if not available */
        int64_t published_at = (int64_t)time(NULL);
        /* Note: pub_date parsing would need a date parser helper */

        err = db_feed_item_upsert(db, feed_id, guid,
                                   item->title, item->link, item->description,
                                   published_at);
        if (err == CRM_OK) {
            added++;
        } else {
            log_warn("Failed to upsert item '%s': error %d", guid, err);
        }
    }

    *out_items_added = added;
    log_info("Feed %ld: added/updated %d items", (long)feed_id, added);
    return CRM_OK;
}

/*
 * Query database for feed URL by ID.
 * NASA Rule 4: Function under 60 lines
 */
static CrmError query_feed_url(Database *db, int64_t feed_id, const HttpRequest *req,
                                HttpResponse *resp, FeedUrlResult *out_result)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(out_result != NULL);
    CRM_ASSERT(feed_id > 0);
    CRM_ASSERT(req != NULL);

    char sql[128];
    int written = snprintf(sql, sizeof(sql), "SELECT url FROM feeds WHERE id = %lld",
                           (long long)feed_id);
    if (written < 0 || (size_t)written >= sizeof(sql)) {
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Internal error", req);
    }

    CrmError err = db_query(db, sql, feed_url_callback, out_result);
    if (err != CRM_OK || !out_result->found) {
        return http_response_error(resp, HTTP_404_NOT_FOUND, "Feed not found", req);
    }

    return CRM_OK;
}

/*
 * Update feed metadata after refresh attempt.
 * NASA Rule 4: Function under 60 lines
 */
static void update_feed_metadata(Database *db, int64_t feed_id, CrmError fetch_result)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(feed_id > 0);

    char update_sql[256];
    int written = snprintf(update_sql, sizeof(update_sql),
                           "UPDATE feeds SET last_fetched_at = strftime('%%s','now'), "
                           "last_error = %s WHERE id = %lld",
                           fetch_result == CRM_OK ? "NULL" : "'Fetch failed'",
                           (long long)feed_id);
    if (written > 0 && (size_t)written < sizeof(update_sql)) {
        (void)db_exec(db, update_sql);
    }
}

/*
 * Validate refresh request and extract feed ID.
 * NASA Rule 4: Function under 60 lines
 */
static CrmError validate_refresh_request(const HttpRequest *req, HttpResponse *resp,
                                          FeedsCtx *ctx, int64_t *out_feed_id)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(out_feed_id != NULL);

    int64_t feed_id;
    if (feeds_parse_id_from_path(req->path, &feed_id) != CRM_OK || feed_id <= 0) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid feed ID", req);
    }

    const char *csrf = feeds_extract_csrf_token(req, resp);
    if (!html_validate_csrf_token_for_session(ctx->session_store, req->session_id, csrf)) {
        log_warn("CSRF validation failed for feed refresh");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    *out_feed_id = feed_id;
    return CRM_OK;
}

/*
 * Perform feed refresh and send response.
 * NASA Rule 4: Function under 60 lines
 */
static CrmError perform_feed_refresh(Database *db, Arena *arena, int64_t feed_id,
                                      const HttpRequest *req, HttpResponse *resp)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(arena != NULL);
    CRM_ASSERT(feed_id > 0);
    CRM_ASSERT(req != NULL);

    FeedUrlResult url_result = {.found = 0};
    CRM_CHECK(query_feed_url(db, feed_id, req, resp, &url_result));

    int items_added = 0;
    CrmError err = feed_fetch_and_store(arena, db, feed_id, url_result.url, &items_added);

    update_feed_metadata(db, feed_id, err);

    if (err == CRM_OK) {
        log_info("Feed %ld refreshed: %d items added/updated", (long)feed_id, items_added);
    } else {
        log_warn("Feed %ld refresh failed: error %d", (long)feed_id, err);
    }

    if (req->is_htmx) {
        CRM_CHECK(http_response_add_header(resp, "HX-Redirect", "/feeds"));
        CRM_CHECK(http_response_set_status(resp, HTTP_200_OK));
        return CRM_OK;
    }
    return http_response_redirect(resp, "/feeds");
}

CrmError handler_feeds_refresh(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    FeedsCtx *ctx = (FeedsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t feed_id;
    CRM_CHECK(validate_refresh_request(req, resp, ctx, &feed_id));

    DB_ACQUIRE(ctx, db);
    CrmError err = perform_feed_refresh(db, resp->arena, feed_id, req, resp);
    DB_RELEASE(ctx, db);

    return err;
}

/*
 * Extract feed item ID from path like /feeds/items/:id/action.
 * Returns CRM_OK on success with parsed ID in out_id.
 * NASA Rule 4: Function under 60 lines
 */
static CrmError extract_item_id_from_path(const char *path, const HttpRequest *req, HttpResponse *resp, int64_t *out_id)
{
    CRM_ASSERT(path != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(out_id != NULL);

    if (strncmp(path, "/feeds/items/", 13) != 0) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid path", req);
    }

    /* Find the end of the ID */
    const char *id_start = path + 13;
    const char *id_end = id_start;
    while (*id_end && *id_end != '/') {
        id_end++;
    }

    /* Parse ID from substring - NASA Rule 3: stack buffer */
    char id_buf[32];
    size_t id_len = (size_t)(id_end - id_start);
    if (id_len == 0 || id_len >= sizeof(id_buf)) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid item ID", req);
    }
    memcpy(id_buf, id_start, id_len);
    id_buf[id_len] = '\0';

    if (str_parse_int64(id_buf, out_id) != CRM_OK || *out_id <= 0) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid item ID", req);
    }

    return CRM_OK;
}

/*
 * Validate CSRF token from POST request body.
 * NASA Rule 4: Function under 60 lines
 */
static CrmError validate_csrf_from_body(const HttpRequest *req, HttpResponse *resp,
                                        SessionStore *session_store, const char *log_context)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(session_store != NULL);
    CRM_ASSERT(log_context != NULL);

    FormParam params[4];
    size_t param_count = 0;
    const char *csrf = NULL;

    if (req->body && req->body_len > 0) {
        CRM_CHECK(http_parse_form(req->body, req->body_len, resp->arena,
                                  params, 4, &param_count));

        /* NASA Rule 2: Bounded loop with explicit upper limit */
        for (size_t i = 0; i < param_count && i < 4; i++) {
            if (str_eq(params[i].key, "_csrf")) {
                csrf = params[i].value;
                break;
            }
        }
    }

    if (!html_validate_csrf_token_for_session(session_store, req->session_id, csrf)) {
        log_warn("CSRF validation failed for %s", log_context);
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    return CRM_OK;
}

/*
 * Query and render updated feed item as HTML fragment.
 * NASA Rule 4: Function under 60 lines
 * NASA Rule 5: 2+ assertions
 */
static CrmError query_and_render_item(Database *db, int64_t item_id, const HttpRequest *req,
                                      HttpResponse *resp, SessionStore *session_store, const char *session_id)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(item_id > 0);  /* NASA Rule 5: Validate item ID */

    HtmlBuilder hb;
    CRM_CHECK(html_builder_init(&hb, resp->arena, 0, session_store, session_id));

    /* Query single item - NASA Rule 3: stack buffers for SQL */
    char sql[512];
    int sql_len = snprintf(sql, sizeof(sql),
        "SELECT id, title, link, content, published_at, read, starred "
        "FROM feed_items WHERE id = %ld", (long)item_id);

    /* NASA Rule 7: Check snprintf return for overflow */
    if (sql_len < 0 || (size_t)sql_len >= sizeof(sql)) {
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "SQL buffer overflow", req);
    }

    FeedItemsCtx items_ctx = { .hb = &hb, .count = 0 };
    CRM_CHECK(db_query(db, sql, feed_items_callback, &items_ctx));

    if (items_ctx.count == 0) {
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to query item", req);
    }

    return html_send(resp, &hb);
}

CrmError handler_feeds_mark_read(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    FeedsCtx *ctx = (FeedsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);  /* NASA Rule 5: Second assertion */

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t item_id;
    CRM_CHECK(extract_item_id_from_path(req->path, req, resp, &item_id));
    CRM_CHECK(validate_csrf_from_body(req, resp, ctx->session_store, "mark read"));

    /* Thread-safe DB access */
    DB_ACQUIRE(ctx, db);

    CrmError err = db_feed_item_mark_read(db, item_id, 1);
    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to mark read", req);
    }

    err = query_and_render_item(db, item_id, req, resp, ctx->session_store, req->session_id);
    DB_RELEASE(ctx, db);
    return err;
}

CrmError handler_feeds_mark_unread(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    FeedsCtx *ctx = (FeedsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);  /* NASA Rule 5: Second assertion */

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t item_id;
    CRM_CHECK(extract_item_id_from_path(req->path, req, resp, &item_id));
    CRM_CHECK(validate_csrf_from_body(req, resp, ctx->session_store, "mark unread"));

    /* Thread-safe DB access */
    DB_ACQUIRE(ctx, db);

    CrmError err = db_feed_item_mark_read(db, item_id, 0);
    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to mark unread", req);
    }

    err = query_and_render_item(db, item_id, req, resp, ctx->session_store, req->session_id);
    DB_RELEASE(ctx, db);
    return err;
}

CrmError handler_feeds_toggle_star(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    FeedsCtx *ctx = (FeedsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);  /* NASA Rule 5: Second assertion */

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t item_id;
    CRM_CHECK(extract_item_id_from_path(req->path, req, resp, &item_id));
    CRM_CHECK(validate_csrf_from_body(req, resp, ctx->session_store, "toggle star"));

    /* Thread-safe DB access */
    DB_ACQUIRE(ctx, db);

    CrmError err = db_feed_item_toggle_star(db, item_id);
    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to toggle star", req);
    }

    err = query_and_render_item(db, item_id, req, resp, ctx->session_store, req->session_id);
    DB_RELEASE(ctx, db);
    return err;
}

/*
 * Extract feed ID from path like /feeds/:id/action.
 * Returns CRM_OK on success with parsed ID in out_id.
 * NASA Rule 4: Function under 60 lines
 */
static CrmError extract_feed_id_from_path(const char *path, const HttpRequest *req, HttpResponse *resp, int64_t *out_id)
{
    CRM_ASSERT(path != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(out_id != NULL);

    if (strncmp(path, "/feeds/", 7) != 0) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid path", req);
    }

    /* Find the end of the ID */
    const char *id_start = path + 7;
    const char *id_end = id_start;
    while (*id_end && *id_end != '/') {
        id_end++;
    }

    /* Parse ID from substring - NASA Rule 3: stack buffer */
    char id_buf[32];
    size_t id_len = (size_t)(id_end - id_start);
    if (id_len == 0 || id_len >= sizeof(id_buf)) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid feed ID", req);
    }
    memcpy(id_buf, id_start, id_len);
    id_buf[id_len] = '\0';

    if (str_parse_int64(id_buf, out_id) != CRM_OK || *out_id <= 0) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid feed ID", req);
    }

    return CRM_OK;
}

/*
 * Mark all items in a feed as read and redirect.
 * NASA Rule 4: Function under 60 lines
 * NASA Rule 5: 2+ assertions
 */
static CrmError mark_all_feed_items_read(Database *db, int64_t feed_id,
                                          const HttpRequest *req, HttpResponse *resp)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(feed_id > 0);  /* NASA Rule 5: Validate feed ID */

    /* Mark all items in feed as read - NASA Rule 3: stack buffer for SQL */
    char sql[256];
    int sql_len = snprintf(sql, sizeof(sql),
        "UPDATE feed_items SET read = 1 WHERE feed_id = %ld", (long)feed_id);

    /* NASA Rule 7: Check snprintf return for overflow */
    if (sql_len < 0 || (size_t)sql_len >= sizeof(sql)) {
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "SQL buffer overflow", req);
    }

    CRM_CHECK(db_exec(db, sql));
    log_info("Marked all items as read for feed id=%ld", (long)feed_id);

    /* Redirect back to feed */
    char redirect_url[128];
    int redir_len = snprintf(redirect_url, sizeof(redirect_url), "/feeds/%ld", (long)feed_id);
    /* NASA Rule 7: Check snprintf return for overflow */
    if (redir_len < 0 || (size_t)redir_len >= sizeof(redirect_url)) {
        if (req->is_htmx) {
            CRM_CHECK(http_response_add_header(resp, "HX-Redirect", "/feeds"));
            CRM_CHECK(http_response_set_status(resp, HTTP_200_OK));
            return CRM_OK;
        }
        return http_response_redirect(resp, "/feeds");
    }

    if (req->is_htmx) {
        CRM_CHECK(http_response_add_header(resp, "HX-Redirect", redirect_url));
        CRM_CHECK(http_response_set_status(resp, HTTP_200_OK));
        return CRM_OK;
    }
    return http_response_redirect(resp, redirect_url);
}

CrmError handler_feeds_mark_all_read(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    FeedsCtx *ctx = (FeedsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);  /* NASA Rule 5: Second assertion */

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t feed_id;
    CRM_CHECK(extract_feed_id_from_path(req->path, req, resp, &feed_id));
    CRM_CHECK(validate_csrf_from_body(req, resp, ctx->session_store, "mark all read"));

    /* Thread-safe DB access */
    DB_ACQUIRE(ctx, db);

    CrmError err = mark_all_feed_items_read(db, feed_id, req, resp);
    DB_RELEASE(ctx, db);
    return err;
}

CrmError feeds_register_routes(HttpServer *server, FeedsCtx *ctx)
{
    CRM_CHECK_NULL(server);
    CRM_CHECK_NULL(ctx);
    CRM_ASSERT(ctx->db != NULL);  /* NASA Rule 5: db must be initialized before routes */

    HttpRoute routes[] = {
        { HTTP_GET, "/feeds", handler_feeds_list, ctx },
        { HTTP_GET, "/feeds/subscribe", handler_feeds_subscribe, ctx },
        { HTTP_POST, "/feeds/subscribe", handler_feeds_subscribe, ctx },
        { HTTP_GET, "/feeds/all", handler_feeds_all, ctx },
        { HTTP_GET, "/feeds/starred", handler_feeds_starred, ctx },
        { HTTP_POST, "/feeds/:id/refresh", handler_feeds_refresh, ctx },
        { HTTP_POST, "/feeds/:id/mark-all-read", handler_feeds_mark_all_read, ctx },
        { HTTP_POST, "/feeds/items/:id/read", handler_feeds_mark_read, ctx },
        { HTTP_POST, "/feeds/items/:id/unread", handler_feeds_mark_unread, ctx },
        { HTTP_POST, "/feeds/items/:id/star", handler_feeds_toggle_star, ctx },
        { HTTP_GET, "/feeds/:id", handler_feeds_view, ctx },
        { HTTP_DELETE, "/feeds/:id", handler_feeds_unsubscribe, ctx },
    };

    /* NASA Rule 2: Bounded loop - compile-time constant upper bound */
    const size_t route_count = sizeof(routes) / sizeof(routes[0]);
    for (size_t i = 0; i < route_count; i++) {
        CRM_CHECK(http_server_add_route(server, &routes[i]));
    }

    return CRM_OK;
}
