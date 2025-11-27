
#include "render/escape.h"

#include <string.h>
#include <ctype.h>

static inline size_t html_char_escaped_size(unsigned char c)
{
    switch (c) {
        case '&': return 5;
        case '<': return 4;
        case '>': return 4;
        case '"': return 6;
        case '\'': return 5;
        default: return 1;
    }
}

static inline char *html_write_escaped_char(char *p, unsigned char c)
{
    switch (c) {
        case '&':
            memcpy(p, "&amp;", 5);
            return p + 5;
        case '<':
            memcpy(p, "&lt;", 4);
            return p + 4;
        case '>':
            memcpy(p, "&gt;", 4);
            return p + 4;
        case '"':
            memcpy(p, "&quot;", 6);
            return p + 6;
        case '\'':
            memcpy(p, "&#39;", 5);
            return p + 5;
        default:
            *p = (char)c;
            return p + 1;
    }
}

CrmError html_escape(Arena *arena, const char *input, const char **out_escaped)
{
    CRM_CHECK_NULL(arena);
    CRM_CHECK_NULL(input);
    CRM_CHECK_NULL(out_escaped);


    size_t input_len = strlen(input);
    size_t output_len = 0;


    for (size_t i = 0; i < input_len; i++) {
        output_len += html_char_escaped_size((unsigned char)input[i]);
    }


    char *output = arena_alloc(arena, output_len + 1, 1);
    if (output == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }


    char *p = output;

    for (size_t i = 0; i < input_len; i++) {
        p = html_write_escaped_char(p, (unsigned char)input[i]);
    }

    *p = '\0';

    CRM_ASSERT((size_t)(p - output) == output_len);
    *out_escaped = output;
    return CRM_OK;
}

static int is_url_safe(unsigned char c)
{
    return isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~';
}

CrmError url_escape(Arena *arena, const char *input, const char **out_escaped)
{
    CRM_CHECK_NULL(arena);
    CRM_CHECK_NULL(input);
    CRM_CHECK_NULL(out_escaped);

    size_t input_len = strlen(input);
    size_t output_len = 0;


    for (size_t i = 0; i < input_len; i++) {
        unsigned char c = (unsigned char)input[i];
        if (is_url_safe(c)) {
            output_len += 1;
        } else {
            output_len += 3;
        }
    }


    char *output = arena_alloc(arena, output_len + 1, 1);
    if (output == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }


    char *p = output;
    static const char hex[] = "0123456789ABCDEF";

    for (size_t i = 0; i < input_len; i++) {
        unsigned char c = (unsigned char)input[i];
        if (is_url_safe(c)) {
            *p++ = (char)c;
        } else {
            *p++ = '%';
            *p++ = hex[c >> 4];
            *p++ = hex[c & 0x0F];
        }
    }

    *p = '\0';

    CRM_ASSERT((size_t)(p - output) == output_len);
    *out_escaped = output;
    return CRM_OK;
}

static inline size_t js_char_escaped_size(unsigned char c)
{
    switch (c) {
        case '\\':
        case '"':
        case '\'':
        case '\n':
        case '\r':
        case '\t':
            return 2;
        default:
            return (c < 0x20) ? 6 : 1;
    }
}

static inline char *js_write_escaped_char(char *p, unsigned char c, const char *hex)
{
    switch (c) {
        case '\\': *p++ = '\\'; *p++ = '\\'; break;
        case '"':  *p++ = '\\'; *p++ = '"';  break;
        case '\'': *p++ = '\\'; *p++ = '\''; break;
        case '\n': *p++ = '\\'; *p++ = 'n';  break;
        case '\r': *p++ = '\\'; *p++ = 'r';  break;
        case '\t': *p++ = '\\'; *p++ = 't';  break;
        default:
            if (c < 0x20) {
                *p++ = '\\';
                *p++ = 'u';
                *p++ = '0';
                *p++ = '0';
                *p++ = hex[c >> 4];
                *p++ = hex[c & 0x0F];
            } else {
                *p++ = (char)c;
            }
    }
    return p;
}

CrmError js_escape(Arena *arena, const char *input, const char **out_escaped)
{
    CRM_CHECK_NULL(arena);
    CRM_CHECK_NULL(input);
    CRM_CHECK_NULL(out_escaped);

    size_t input_len = strlen(input);
    size_t output_len = 0;


    for (size_t i = 0; i < input_len; i++) {
        output_len += js_char_escaped_size((unsigned char)input[i]);
    }


    char *output = arena_alloc(arena, output_len + 1, 1);
    if (output == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }


    char *p = output;
    static const char hex[] = "0123456789abcdef";

    for (size_t i = 0; i < input_len; i++) {
        p = js_write_escaped_char(p, (unsigned char)input[i], hex);
    }

    *p = '\0';

    CRM_ASSERT((size_t)(p - output) == output_len);
    *out_escaped = output;
    return CRM_OK;
}
