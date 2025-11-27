
#include "render/html.h"
#include "render/escape.h"
#include "util/string.h"
#include "core/session.h"

#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

const char *html_get_csrf_token_for_session(SessionStore *store, const char *session_id)
{
    CRM_ASSERT(store != NULL);
    CRM_ASSERT(session_id != NULL);
    CRM_ASSERT(session_id[0] != '\0');

    const char *token = NULL;
    CrmError err = session_get_csrf_token(store, session_id, &token);
    if (err != CRM_OK) {
        return NULL;
    }
    return token;
}

static bool secure_compare(const char *a, const char *b, size_t len)
{
    CRM_ASSERT(a != NULL);
    CRM_ASSERT(b != NULL);
    CRM_ASSERT(len > 0);
    CRM_ASSERT(len < 10000);

    volatile unsigned char result = 0;
    for (size_t i = 0; i < len; i++) {
        result |= (unsigned char)(a[i] ^ b[i]);
    }
    return result == 0;
}

bool html_validate_csrf_token_for_session(SessionStore *store, const char *session_id, const char *token)
{
    if (store == NULL || session_id == NULL || token == NULL) {
        return false;
    }

    CRM_ASSERT(SESSION_CSRF_LEN > 0);
    CRM_ASSERT(SESSION_CSRF_LEN < 10000);

    const char *expected = html_get_csrf_token_for_session(store, session_id);
    if (expected == NULL) {
        return false;
    }


    return secure_compare(token, expected, SESSION_CSRF_LEN);
}


static char g_csrf_token[65] = {0};
static bool g_csrf_initialized = false;

CrmError html_init_csrf(void)
{
    if (g_csrf_initialized) {
        CRM_ASSERT(g_csrf_token[0] != '\0');
        return CRM_OK;
    }


    const char *dummy = "deprecated_global_csrf_token_use_session_based_csrf_instead_";
    CRM_ASSERT(sizeof(g_csrf_token) > 64);
    strncpy(g_csrf_token, dummy, sizeof(g_csrf_token) - 1);
    g_csrf_token[64] = '\0';
    g_csrf_initialized = true;

    return CRM_OK;
}

const char *html_get_csrf_token(void)
{
    CRM_ASSERT(g_csrf_initialized && "html_init_csrf() must be called at startup");
    CRM_ASSERT(g_csrf_token[0] != '\0');
    return g_csrf_token;
}

bool html_validate_csrf_token(const char *token)
{
    if (token == NULL || !g_csrf_initialized) {
        return false;
    }
    CRM_ASSERT(g_csrf_token[0] != '\0');
    CRM_ASSERT(sizeof(g_csrf_token) >= 64);
    return secure_compare(token, g_csrf_token, 64);
}

#define INITIAL_BUF_SIZE 4096

CrmError html_builder_init(HtmlBuilder *hb, Arena *arena, size_t initial_cap,
                           SessionStore *session_store, const char *session_id)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(arena);

    if (initial_cap == 0) {
        initial_cap = INITIAL_BUF_SIZE;
    }

    hb->arena = arena;
    hb->buf = arena_alloc(arena, initial_cap, 1);
    if (hb->buf == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    hb->cap = initial_cap;
    hb->len = 0;
    hb->buf[0] = '\0';


    hb->session_store = session_store;
    if (session_id != NULL) {
        strncpy(hb->session_id, session_id, sizeof(hb->session_id) - 1);
        hb->session_id[sizeof(hb->session_id) - 1] = '\0';
    } else {
        hb->session_id[0] = '\0';
    }

    CRM_ASSERT(hb->buf != NULL);
    CRM_ASSERT(hb->len == 0);
    CRM_ASSERT(hb->cap >= initial_cap);
    return CRM_OK;
}

static CrmError ensure_capacity(HtmlBuilder *hb, size_t needed)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(needed < SIZE_MAX / 2);

    if (hb->len + needed < hb->cap) {
        return CRM_OK;
    }


    size_t new_cap = hb->cap;
    size_t target = hb->len + needed + 1;


    for (int i = 0; i < 32 && new_cap < target; i++) {
        if (new_cap > SIZE_MAX / 2) {
            return CRM_ERR_OVERFLOW;
        }
        new_cap *= 2;
    }

    if (new_cap < target) {
        return CRM_ERR_OVERFLOW;
    }

    char *new_buf = arena_alloc(hb->arena, new_cap, 1);
    if (new_buf == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    memcpy(new_buf, hb->buf, hb->len + 1);
    hb->buf = new_buf;
    hb->cap = new_cap;

    CRM_ASSERT(hb->cap >= target);
    return CRM_OK;
}

CrmError html_write_raw(HtmlBuilder *hb, const char *str)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(str);

    size_t len = strlen(str);
    CRM_ASSERT(len < SIZE_MAX / 2);
    CRM_CHECK(ensure_capacity(hb, len));

    memcpy(hb->buf + hb->len, str, len + 1);
    hb->len += len;

    CRM_ASSERT(hb->buf[hb->len] == '\0');
    CRM_ASSERT(hb->len <= hb->cap);
    return CRM_OK;
}

CrmError html_write_escaped(HtmlBuilder *hb, const char *str)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(str);

    const char *escaped;
    CRM_CHECK(html_escape(hb->arena, str, &escaped));
    CRM_ASSERT(escaped != NULL);
    CRM_ASSERT(hb->arena != NULL);
    return html_write_raw(hb, escaped);
}

static CrmError process_format_specifier(HtmlBuilder *restrict hb, char spec, va_list *restrict args)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(args != NULL);

    switch (spec) {
        case 's': {
            const char *arg = va_arg(*args, const char *);
            if (arg != NULL) {
                CRM_CHECK(html_write_escaped(hb, arg));
            }
            break;
        }
        case 'r': {
            const char *arg = va_arg(*args, const char *);
            if (arg != NULL) {
                CRM_CHECK(html_write_raw(hb, arg));
            }
            break;
        }
        case 'd': {
            int arg = va_arg(*args, int);
            char buf[32];
            int ret = snprintf(buf, sizeof(buf), "%d", arg);
            CRM_ASSERT(ret >= 0 && (size_t)ret < sizeof(buf));
            CRM_CHECK(html_write_raw(hb, buf));
            break;
        }
        case 'l': {
            int64_t arg = va_arg(*args, int64_t);
            char buf[32];
            int ret = snprintf(buf, sizeof(buf), "%ld", (long)arg);
            CRM_ASSERT(ret >= 0 && (size_t)ret < sizeof(buf));
            CRM_CHECK(html_write_raw(hb, buf));
            break;
        }
        case '%': {
            CRM_CHECK(ensure_capacity(hb, 1));
            hb->buf[hb->len++] = '%';
            hb->buf[hb->len] = '\0';
            break;
        }
        default: {
            CRM_CHECK(ensure_capacity(hb, 2));
            hb->buf[hb->len++] = '%';
            hb->buf[hb->len++] = spec;
            hb->buf[hb->len] = '\0';
            break;
        }
    }

    return CRM_OK;
}

CrmError html_writef(HtmlBuilder *hb, const char *fmt, ...)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(fmt);

    va_list args;
    va_start(args, fmt);


    const char *p = fmt;
    CrmError err = CRM_OK;

    while (*p && err == CRM_OK) {
        if (*p == '%' && *(p + 1)) {
            p++;
            err = process_format_specifier(hb, *p, &args);
        } else {

            err = ensure_capacity(hb, 1);
            if (err == CRM_OK) {
                hb->buf[hb->len++] = *p;
                hb->buf[hb->len] = '\0';
            }
        }
        p++;
    }

    va_end(args);
    return err;
}

const char *html_builder_get(const HtmlBuilder *hb)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(hb->buf != NULL);
    CRM_ASSERT(hb->buf[hb->len] == '\0');
    return hb->buf;
}

size_t html_builder_len(const HtmlBuilder *hb)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(hb->len <= hb->cap);
    return hb->len;
}


CrmError html_layout_start(HtmlBuilder *hb, const char *title, const char *active_nav)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(title);

    CRM_CHECK(html_write_raw(hb,
        "<!DOCTYPE html>\n"
        "<html lang=\"en\">\n"
        "<head>\n"
        "<meta charset=\"utf-8\">\n"
        "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
        "<title>"));
    CRM_CHECK(html_write_escaped(hb, title));
    CRM_CHECK(html_write_raw(hb,
        " - LifeCRM</title>\n"
        "<link rel=\"stylesheet\" href=\"/static/style.css\">\n"
        "<script src=\"/static/htmx.min.js\" defer></script>\n"
        "<script src=\"/static/app.js\" defer></script>\n"
        "</head>\n"
        "<body hx-boost=\"true\">\n"
        "<!-- Accessibility: Skip link for keyboard users -->\n"
        "<a href=\"#main-content\" class=\"skip-link\">Skip to main content</a>\n"
        "<!-- Noscript warning for users without JavaScript -->\n"
        "<noscript>\n"
        "  <div class=\"noscript-warning\">\n"
        "    JavaScript is required for full functionality. Some features may not work.\n"
        "  </div>\n"
        "</noscript>\n"));


    CRM_CHECK(html_nav(hb, active_nav));


    CRM_CHECK(html_write_raw(hb,
        "<div id=\"announcements\" class=\"sr-only\" aria-live=\"polite\" aria-atomic=\"true\"></div>\n"));


    CRM_CHECK(html_write_raw(hb,
        "<div id=\"error-notification\" class=\"notification error-notification hidden\" role=\"alert\" aria-live=\"assertive\">\n"
        "  <div class=\"notification-content\">\n"
        "    <span id=\"error-message\"></span>\n"
        "    <button class=\"notification-close\" aria-label=\"Close notification\">&times;</button>\n"
        "  </div>\n"
        "</div>\n"));


    CRM_CHECK(html_write_raw(hb,
        "<div id=\"loading\" class=\"htmx-indicator\" role=\"status\" aria-live=\"polite\" aria-label=\"Loading content\"></div>\n"));

    CRM_CHECK(html_write_raw(hb, "<main id=\"main-content\" class=\"container\" role=\"main\" aria-label=\"Main content\">\n"));

    return CRM_OK;
}

CrmError html_layout_end(HtmlBuilder *hb)
{
    CRM_CHECK_NULL(hb);
    CRM_ASSERT(hb->buf != NULL);

    return html_write_raw(hb,
        "</main>\n"
        "</body>\n"
        "</html>\n");
}

static CrmError render_nav_links(HtmlBuilder *hb, const char *active)
{
    CRM_ASSERT(hb != NULL);

    const char *links[][2] = {
        { "/", "Dashboard" },
        { "/contacts", "Contacts" },
        { "/work", "Work" },
        { "/hobbies", "Hobbies" },
        { "/feeds", "Feeds" },
    };

    for (size_t i = 0; i < 5; i++) {
        int is_active = active && str_eq(links[i][0], active);
        if (is_active) {
            CRM_CHECK(html_writef(hb,
                "<a href=\"%r\" class=\"active\" aria-current=\"page\" "
                "hx-get=\"%r\" hx-target=\"#main-content\" hx-push-url=\"true\">%s</a>\n",
                links[i][0], links[i][0], links[i][1]));
        } else {
            CRM_CHECK(html_writef(hb,
                "<a href=\"%r\" hx-get=\"%r\" hx-target=\"#main-content\" hx-push-url=\"true\">%s</a>\n",
                links[i][0], links[i][0], links[i][1]));
        }
    }

    return CRM_OK;
}

static CrmError render_auth_section(HtmlBuilder *hb)
{
    CRM_ASSERT(hb != NULL);

    int64_t user_id = 0;
    if (hb->session_store != NULL && hb->session_id[0] != '\0') {
        (void)session_get_user_id(hb->session_store, hb->session_id, &user_id);
    }

    if (user_id > 0) {
        const char *csrf_json = html_get_csrf_json(hb);
        const char *csrf_token = html_get_csrf_token_for_session(hb->session_store, hb->session_id);
        CRM_CHECK(html_writef(hb,
            "<form action=\"/logout\" method=\"POST\" class=\"form-inline\">\n"
            "  <input type=\"hidden\" name=\"_csrf\" value=\"%r\">\n"
            "  <button type=\"submit\" class=\"btn btn-logout\" "
            "hx-post=\"/logout\" hx-vals='%r' hx-target=\"#main-content\" hx-push-url=\"true\" "
            "aria-label=\"Log out\">Logout</button>\n"
            "</form>\n",
            csrf_token ? csrf_token : "",
            csrf_json));
    } else {
        CRM_CHECK(html_write_raw(hb,
            "<a href=\"/login\" class=\"btn btn-login\" "
            "hx-get=\"/login\" hx-target=\"#main-content\" hx-push-url=\"true\" "
            "aria-label=\"Log in\">Login</a>\n"));
    }

    return CRM_OK;
}

CrmError html_nav(HtmlBuilder *hb, const char *active)
{
    CRM_CHECK_NULL(hb);

    CRM_CHECK(html_write_raw(hb, "<nav class=\"flex items-center gap\">\n"));
    CRM_CHECK(html_write_raw(hb, "<strong>LifeCRM</strong>\n"));

    CRM_CHECK(render_nav_links(hb, active));

    CRM_CHECK(html_write_raw(hb, "<div class=\"nav-auth\">\n"));
    CRM_CHECK(render_auth_section(hb));
    CRM_CHECK(html_write_raw(hb, "</div>\n"));

    CRM_CHECK(html_write_raw(hb, "</nav>\n"));
    return CRM_OK;
}

CrmError html_card_start(HtmlBuilder *hb, const char *title)
{
    CRM_CHECK_NULL(hb);

    CRM_CHECK(html_write_raw(hb, "<div class=\"card\">\n"));
    if (title != NULL) {
        CRM_CHECK(html_write_raw(hb, "<div class=\"card-header\">"));
        CRM_CHECK(html_write_escaped(hb, title));
        CRM_CHECK(html_write_raw(hb, "</div>\n"));
    }
    return CRM_OK;
}

CrmError html_card_end(HtmlBuilder *hb)
{
    CRM_CHECK_NULL(hb);
    CRM_ASSERT(hb->buf != NULL);
    return html_write_raw(hb, "</div>\n");
}

CrmError html_empty_state(HtmlBuilder *hb, const char *message,
                          const char *action_url, const char *action_text)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(message);

    CRM_CHECK(html_write_raw(hb, "<div class=\"empty-state\">\n<p>"));
    CRM_CHECK(html_write_escaped(hb, message));
    CRM_CHECK(html_write_raw(hb, "</p>\n"));

    if (action_url && action_text) {
        CRM_CHECK(html_writef(hb,
            "<a href=\"%r\" class=\"btn btn-primary\" hx-get=\"%r\" hx-target=\"#main-content\">%s</a>\n",
            action_url, action_url, action_text));
    }

    CRM_CHECK(html_write_raw(hb, "</div>\n"));
    return CRM_OK;
}

CrmError html_form_start(HtmlBuilder *hb, const char *action, const char *method,
                         const char *hx_target, const char *hx_swap)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(action);
    CRM_CHECK_NULL(method);

    const char *form_method = method;
    if (str_eq_nocase(method, "PUT") || str_eq_nocase(method, "DELETE") || str_eq_nocase(method, "PATCH")) {
        form_method = "POST";
    }

    CRM_CHECK(html_writef(hb, "<form action=\"%r\" method=\"%r\"", action, form_method));


    if (str_eq_nocase(method, "POST")) {
        CRM_CHECK(html_writef(hb, " hx-post=\"%r\"", action));
    } else if (str_eq_nocase(method, "GET")) {
        CRM_CHECK(html_writef(hb, " hx-get=\"%r\"", action));
    } else if (str_eq_nocase(method, "PUT")) {
        CRM_CHECK(html_writef(hb, " hx-put=\"%r\"", action));
    } else if (str_eq_nocase(method, "DELETE")) {
        CRM_CHECK(html_writef(hb, " hx-delete=\"%r\"", action));
    } else if (str_eq_nocase(method, "PATCH")) {
        CRM_CHECK(html_writef(hb, " hx-patch=\"%r\"", action));
    }

    if (hx_target) {
        CRM_CHECK(html_writef(hb, " hx-target=\"%r\"", hx_target));
    }


    if (hx_swap) {
        CRM_CHECK(html_writef(hb, " hx-swap=\"%r\"", hx_swap));
    }


    CRM_CHECK(html_write_raw(hb, " hx-indicator=\"#loading\">\n"));


    if (!str_eq_nocase(method, "GET")) {

        if (hb->session_store != NULL && hb->session_id[0] != '\0') {
            const char *csrf = html_get_csrf_token_for_session(hb->session_store, hb->session_id);
            if (csrf != NULL) {
                CRM_CHECK(html_writef(hb,
                    "<input type=\"hidden\" name=\"_csrf\" value=\"%r\">\n", csrf));
            } else {

                CRM_CHECK(html_write_raw(hb,
                    "<input type=\"hidden\" name=\"_csrf\" value=\"\">\n"));
            }
        } else {

            CRM_CHECK(html_write_raw(hb,
                "<input type=\"hidden\" name=\"_csrf\" value=\"\">\n"));
        }


        if (str_eq_nocase(method, "PUT") || str_eq_nocase(method, "DELETE") || str_eq_nocase(method, "PATCH")) {
            CRM_CHECK(html_writef(hb,
                "<input type=\"hidden\" name=\"_method\" value=\"%r\">\n", method));
        }
    }

    return CRM_OK;
}

CrmError html_form_end(HtmlBuilder *hb)
{
    CRM_CHECK_NULL(hb);
    CRM_ASSERT(hb->buf != NULL);
    return html_write_raw(hb, "</form>\n");
}

CrmError html_input(HtmlBuilder *hb, const char *type, const char *name,
                    const char *label, const char *value)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(type);
    CRM_CHECK_NULL(name);

    CRM_CHECK(html_write_raw(hb, "<div class=\"form-group\">\n"));

    if (label) {
        CRM_CHECK(html_writef(hb, "<label for=\"%r\">%s</label>\n", name, label));
    }

    CRM_CHECK(html_writef(hb, "<input type=\"%r\" id=\"%r\" name=\"%r\"",
                          type, name, name));

    if (value) {
        CRM_CHECK(html_write_raw(hb, " value=\""));
        CRM_CHECK(html_write_escaped(hb, value));
        CRM_CHECK(html_write_raw(hb, "\""));
    }


    if (str_eq(name, "name") || str_eq(name, "title") || str_eq(name, "url")) {
        CRM_CHECK(html_write_raw(hb, " required aria-required=\"true\""));
    }

    CRM_CHECK(html_write_raw(hb, ">\n</div>\n"));
    return CRM_OK;
}

CrmError html_textarea(HtmlBuilder *hb, const char *name, const char *label, const char *value)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(name);

    CRM_CHECK(html_write_raw(hb, "<div class=\"form-group\">\n"));

    if (label) {
        CRM_CHECK(html_writef(hb, "<label for=\"%r\">%s</label>\n", name, label));
    }

    CRM_CHECK(html_writef(hb, "<textarea id=\"%r\" name=\"%r\" rows=\"4\">", name, name));

    if (value) {
        CRM_CHECK(html_write_escaped(hb, value));
    }

    CRM_CHECK(html_write_raw(hb, "</textarea>\n</div>\n"));
    return CRM_OK;
}

CrmError html_button(HtmlBuilder *hb, const char *type, const char *text, const char *class_name)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(type);
    CRM_CHECK_NULL(text);


    CRM_CHECK(html_writef(hb, "<button type=\"%r\" class=\"btn %r\" aria-label=\"%s\">%s</button>\n",
                          type, class_name ? class_name : "btn-primary", text, text));
    return CRM_OK;
}

const char *html_get_csrf_json(HtmlBuilder *hb)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(hb->arena != NULL);


    if (hb->session_store == NULL || hb->session_id[0] == '\0') {
        return "{\"_csrf\":\"\"}";
    }

    const char *csrf = html_get_csrf_token_for_session(hb->session_store, hb->session_id);
    if (csrf == NULL) {
        return "{\"_csrf\":\"\"}";
    }



    char *json = arena_alloc(hb->arena, 128, 1);
    if (json == NULL) {
        return "{\"_csrf\":\"\"}";
    }

    int ret = snprintf(json, 128, "{\"_csrf\":\"%s\"}", csrf);
    CRM_ASSERT(ret >= 0 && ret < 128);
    return json;
}

CrmError html_delete_button_with_fallback(HtmlBuilder *hb, const char *action,
                                           const char *button_text, const char *button_class,
                                           const char *hx_target, const char *hx_swap,
                                           const char *hx_confirm)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(action);
    CRM_CHECK_NULL(button_text);


    const char *csrf_json = html_get_csrf_json(hb);
    const char *csrf_token = html_get_csrf_token_for_session(hb->session_store, hb->session_id);
    if (csrf_token == NULL) {
        csrf_token = "";
    }


    CRM_CHECK(html_writef(hb, "<form action=\"%r\" method=\"POST\" class=\"form-inline\">\n", action));


    CRM_CHECK(html_write_raw(hb, "  <input type=\"hidden\" name=\"_method\" value=\"DELETE\">\n"));
    CRM_CHECK(html_writef(hb, "  <input type=\"hidden\" name=\"_csrf\" value=\"%r\">\n", csrf_token));


    CRM_CHECK(html_writef(hb, "  <button type=\"submit\" class=\"%r\" hx-delete=\"%r\" hx-vals='%r'",
                          button_class ? button_class : "btn", action, csrf_json));


    if (hx_target != NULL) {
        CRM_CHECK(html_writef(hb, " hx-target=\"%r\"", hx_target));
    }


    if (hx_swap != NULL) {
        CRM_CHECK(html_writef(hb, " hx-swap=\"%r\"", hx_swap));
    }


    if (hx_confirm != NULL) {
        CRM_CHECK(html_writef(hb, " hx-confirm=\"%r\"", hx_confirm));
    }


    CRM_CHECK(html_write_raw(hb, " hx-indicator=\"#loading\">"));
    CRM_CHECK(html_write_escaped(hb, button_text));
    CRM_CHECK(html_write_raw(hb, "</button>\n"));


    CRM_CHECK(html_write_raw(hb, "</form>\n"));

    return CRM_OK;
}

CrmError html_send(HttpResponse *resp, const HtmlBuilder *hb)
{
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(hb);
    CRM_ASSERT(hb->buf != NULL);
    CRM_ASSERT(hb->len <= hb->cap);

    CRM_CHECK(http_response_set_content_type(resp, "text/html; charset=utf-8"));
    CRM_CHECK(http_response_write(resp, hb->buf, hb->len));
    return CRM_OK;
}

CrmError html_send_fragment(HttpResponse *resp, const HtmlBuilder *hb)
{
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(hb != NULL);

    return html_send(resp, hb);
}
