#ifndef CRM_RENDER_ESCAPE_H
#define CRM_RENDER_ESCAPE_H

/*
 * LifeCRM - HTML/URL Escaping
 *
 * Security-critical escaping functions.
 * All user content MUST be escaped before rendering.
 */

#include "core/error.h"
#include "core/arena.h"

/*
 * Escape string for HTML context.
 * Escapes: < > & " '
 *
 * @param arena Arena for escaped string
 * @param input Input string
 * @param out_escaped Output escaped string
 * @return CRM_OK on success
 *
 * @pre input != NULL
 * @post out_escaped contains HTML-safe string
 */
CrmError html_escape(Arena *arena, const char *input, const char **out_escaped);

/*
 * Escape string for URL context (query parameters).
 * Percent-encodes all non-alphanumeric characters except - _ . ~
 *
 * @param arena Arena for escaped string
 * @param input Input string
 * @param out_escaped Output escaped string
 * @return CRM_OK on success
 */
CrmError url_escape(Arena *arena, const char *input, const char **out_escaped);

/*
 * Escape string for JavaScript string context.
 * For embedding in JS strings (inside quotes).
 *
 * @param arena Arena for escaped string
 * @param input Input string
 * @param out_escaped Output escaped string
 * @return CRM_OK on success
 */
CrmError js_escape(Arena *arena, const char *input, const char **out_escaped);

#endif /* CRM_RENDER_ESCAPE_H */
