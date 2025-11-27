#ifndef CRM_RENDER_HTML_H
#define CRM_RENDER_HTML_H

/*
 * LifeCRM - HTML Rendering Utilities
 *
 * Server-side HTML generation for HTMX responses.
 * All output is properly escaped to prevent XSS.
 */

#include <stdbool.h>

#include "core/error.h"
#include "core/arena.h"
#include "core/session.h"
#include "http/server.h"
#include "http/response.h"

/*
 * HTML builder for constructing responses.
 * Uses arena allocation - no cleanup needed.
 */
typedef struct {
    Arena *arena;
    char *buf;
    size_t len;
    size_t cap;
    SessionStore *session_store;  /* Session store for CSRF tokens */
    char session_id[65];          /* Current session ID */
} HtmlBuilder;

/*
 * Initialize HTML builder.
 *
 * @param hb Builder to initialize
 * @param arena Arena for allocations
 * @param initial_cap Initial buffer capacity
 * @param session_store Session store for CSRF tokens (can be NULL)
 * @param session_id Current session ID (can be NULL if no session)
 * @return CRM_OK on success
 */
CrmError html_builder_init(HtmlBuilder *hb, Arena *arena, size_t initial_cap,
                           SessionStore *session_store, const char *session_id);

/*
 * Write raw string (no escaping).
 * Use only for trusted content like HTML tags.
 */
CrmError html_write_raw(HtmlBuilder *hb, const char *str);

/*
 * Write escaped string (HTML entities escaped).
 * Use for all user-provided content.
 */
CrmError html_write_escaped(HtmlBuilder *hb, const char *str);

/*
 * Write format string with escaped arguments.
 * Format specifiers: %s (escaped), %r (raw), %d (int), %l (int64)
 */
CrmError html_writef(HtmlBuilder *hb, const char *fmt, ...);

/*
 * Get final HTML string.
 * Valid until arena is reset.
 */
const char *html_builder_get(const HtmlBuilder *hb);
size_t html_builder_len(const HtmlBuilder *hb);

/* Common HTML fragments */

/*
 * Write full page layout wrapper.
 * For full page loads (not HTMX requests).
 */
CrmError html_layout_start(HtmlBuilder *hb, const char *title, const char *active_nav);
CrmError html_layout_end(HtmlBuilder *hb);

/*
 * Write navigation component.
 */
CrmError html_nav(HtmlBuilder *hb, const char *active);

/*
 * Write card component.
 */
CrmError html_card_start(HtmlBuilder *hb, const char *title);
CrmError html_card_end(HtmlBuilder *hb);

/*
 * Write empty state.
 */
CrmError html_empty_state(HtmlBuilder *hb, const char *message, const char *action_url, const char *action_text);

/*
 * Write form components.
 */
CrmError html_form_start(HtmlBuilder *hb, const char *action, const char *method, const char *hx_target, const char *hx_swap);
CrmError html_form_end(HtmlBuilder *hb);
CrmError html_input(HtmlBuilder *hb, const char *type, const char *name, const char *label, const char *value);
CrmError html_textarea(HtmlBuilder *hb, const char *name, const char *label, const char *value);
CrmError html_button(HtmlBuilder *hb, const char *type, const char *text, const char *class_name);

/*
 * Get CSRF token as JSON value for use with hx-vals attribute.
 * Returns a string like '{"_csrf":"token_value"}' for DELETE/PUT/PATCH requests.
 * The returned string is arena-allocated and valid until arena reset.
 */
const char *html_get_csrf_json(HtmlBuilder *hb);

/*
 * Write DELETE button with form fallback for progressive enhancement.
 * Wraps button in a form with POST method and hidden _method field.
 * When JavaScript/HTMX is disabled, form submits via POST with _method=DELETE.
 * When JavaScript/HTMX is enabled, hx-delete handles the request.
 *
 * @param hb HTML builder
 * @param action Delete action URL (e.g. "/contacts/123")
 * @param button_text Button text (e.g. "Delete")
 * @param button_class CSS class for button (e.g. "btn btn-danger")
 * @param hx_target HTMX target selector (can be NULL)
 * @param hx_swap HTMX swap strategy (can be NULL)
 * @param hx_confirm Confirmation message (can be NULL)
 * @return CRM_OK on success
 */
CrmError html_delete_button_with_fallback(HtmlBuilder *hb, const char *action,
                                           const char *button_text, const char *button_class,
                                           const char *hx_target, const char *hx_swap,
                                           const char *hx_confirm);

/*
 * Escape utilities (for manual use).
 */
CrmError html_escape(Arena *arena, const char *input, const char **out_escaped);
CrmError url_escape(Arena *arena, const char *input, const char **out_escaped);

/* Send HTML response helper */
CrmError html_send(HttpResponse *resp, const HtmlBuilder *hb);
CrmError html_send_fragment(HttpResponse *resp, const HtmlBuilder *hb);

/*
 * CSRF protection utilities - per-session tokens.
 * Token is automatically added to forms via html_form_start.
 * Handlers should validate using html_validate_csrf_token_for_session on POST requests.
 */

/*
 * Get CSRF token for a specific session.
 * Thread-safe lookup using session store.
 *
 * @param store Session store
 * @param session_id Session ID to lookup
 * @return CSRF token or NULL if session not found
 */
const char *html_get_csrf_token_for_session(SessionStore *store, const char *session_id);

/*
 * Validate CSRF token for a specific session.
 * Uses constant-time comparison to prevent timing attacks.
 *
 * @param store Session store
 * @param session_id Session ID
 * @param token Token to validate
 * @return true if valid, false otherwise
 */
bool html_validate_csrf_token_for_session(SessionStore *store, const char *session_id, const char *token);

/*
 * DEPRECATED: Legacy global CSRF functions - DO NOT USE.
 * These functions are kept for compatibility but should not be used in new code.
 * Use the per-session variants above instead.
 */
CrmError html_init_csrf(void);
const char *html_get_csrf_token(void);
bool html_validate_csrf_token(const char *token);

#endif /* CRM_RENDER_HTML_H */
