#define _DEFAULT_SOURCE

#include "render/sanitize.h"
#include "core/arena.h"
#include "core/error.h"
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdbool.h>

#define MAX_TAG_NAME_LEN 32
#define MAX_ATTR_NAME_LEN 64
#define MAX_ATTR_VALUE_LEN 2048
#define MAX_ENTITY_LEN 16

static const char *SAFE_TAGS[] = {
    "p", "div", "br", "hr", "span",
    "h1", "h2", "h3", "h4", "h5", "h6",
    "ul", "ol", "li",
    "strong", "b", "em", "i", "u", "s",
    "code", "pre", "blockquote",
    "a"
};
#define SAFE_TAGS_COUNT (sizeof(SAFE_TAGS) / sizeof(SAFE_TAGS[0]))

static const char *SAFE_ATTRS[] = {"href", "class"};
#define SAFE_ATTRS_COUNT (sizeof(SAFE_ATTRS) / sizeof(SAFE_ATTRS[0]))

static const char *DANGEROUS_SCHEMES[] = {
    "javascript:", "data:", "vbscript:", "file:", "about:"
};
#define DANGEROUS_SCHEMES_COUNT (sizeof(DANGEROUS_SCHEMES) / sizeof(DANGEROUS_SCHEMES[0]))

typedef enum {
    STATE_TEXT,
    STATE_TAG_OPEN,
    STATE_TAG_NAME,
    STATE_TAG_CLOSE,
    STATE_ATTR_NAME,
    STATE_ATTR_EQUALS,
    STATE_ATTR_VALUE_START,
    STATE_ATTR_VALUE_QUOTED,
    STATE_ATTR_VALUE_UNQUOTED,
    STATE_COMMENT,
    STATE_ENTITY
} ParseState;

typedef struct {
    Arena *arena;
    char *output;
    size_t output_capacity;
    size_t output_len;
    char tag_name[MAX_TAG_NAME_LEN];
    size_t tag_name_len;
    char attr_name[MAX_ATTR_NAME_LEN];
    size_t attr_name_len;
    char attr_value[MAX_ATTR_VALUE_LEN];
    size_t attr_value_len;
    bool in_safe_tag;
    bool is_closing_tag;
    bool attr_is_safe;
    char quote_char;
    ParseState state;
} SanitizerState;

static bool is_safe_tag(const char *tag, size_t len)
{
    CRM_ASSERT(tag != NULL);
    CRM_ASSERT(len > 0 && len < MAX_TAG_NAME_LEN);

    for (size_t i = 0; i < SAFE_TAGS_COUNT; i++) {
        size_t safe_len = strlen(SAFE_TAGS[i]);
        if (len == safe_len && strncasecmp(tag, SAFE_TAGS[i], len) == 0) {
            return true;
        }
    }
    return false;
}

static bool is_safe_attr(const char *attr, size_t len)
{
    CRM_ASSERT(attr != NULL);
    CRM_ASSERT(len > 0 && len < MAX_ATTR_NAME_LEN);

    for (size_t i = 0; i < SAFE_ATTRS_COUNT; i++) {
        size_t safe_len = strlen(SAFE_ATTRS[i]);
        if (len == safe_len && strncasecmp(attr, SAFE_ATTRS[i], len) == 0) {
            return true;
        }
    }
    return false;
}

static bool has_dangerous_scheme(const char *url, size_t len)
{
    CRM_ASSERT(url != NULL);

    for (size_t i = 0; i < DANGEROUS_SCHEMES_COUNT; i++) {
        size_t scheme_len = strlen(DANGEROUS_SCHEMES[i]);
        if (len >= scheme_len &&
            strncasecmp(url, DANGEROUS_SCHEMES[i], scheme_len) == 0) {
            return true;
        }
    }
    return false;
}

static bool is_event_handler(const char *attr, size_t len)
{
    CRM_ASSERT(attr != NULL);
    return (len >= 2 && (attr[0] == 'o' || attr[0] == 'O') &&
            (attr[1] == 'n' || attr[1] == 'N'));
}

static CrmError append_char(Arena *arena, char **out_buf,
                           size_t *capacity, size_t *length, char ch)
{
    CRM_CHECK_NULL(arena);
    CRM_CHECK_NULL(out_buf);
    CRM_CHECK_NULL(capacity);
    CRM_CHECK_NULL(length);

    if (*length >= *capacity) {
        size_t new_capacity = (*capacity == 0) ? 1024 : *capacity * 2;
        char *new_buf = arena_alloc(arena, new_capacity, 1);
        if (new_buf == NULL) {
            return CRM_ERR_ALLOC_FAILED;
        }

        if (*length > 0 && *out_buf != NULL) {
            memcpy(new_buf, *out_buf, *length);
        }

        *out_buf = new_buf;
        *capacity = new_capacity;
    }

    (*out_buf)[*length] = ch;
    (*length)++;
    return CRM_OK;
}

static CrmError append_string(Arena *arena, char **out_buf,
                             size_t *capacity, size_t *length,
                             const char *str, size_t str_len)
{
    CRM_CHECK_NULL(str);

    for (size_t i = 0; i < str_len; i++) {
        CrmError err = append_char(arena, out_buf, capacity, length, str[i]);
        if (err != CRM_OK) {
            return err;
        }
    }
    return CRM_OK;
}

static CrmError append_escaped_text(Arena *arena, char **out_buf,
                                   size_t *capacity, size_t *length, char ch)
{
    switch (ch) {
        case '<':
            return append_string(arena, out_buf, capacity, length, "&lt;", 4);
        case '>':
            return append_string(arena, out_buf, capacity, length, "&gt;", 4);
        case '&':
            return append_string(arena, out_buf, capacity, length, "&amp;", 5);
        case '"':
            return append_string(arena, out_buf, capacity, length, "&quot;", 6);
        case '\'':
            return append_string(arena, out_buf, capacity, length, "&#39;", 5);
        default:
            return append_char(arena, out_buf, capacity, length, ch);
    }
}

static CrmError sanitize_state_text(SanitizerState *ctx, char ch)
{
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->arena != NULL);

    if (ch == '<') {
        ctx->state = STATE_TAG_OPEN;
        ctx->tag_name_len = 0;
        ctx->is_closing_tag = false;
        return CRM_OK;
    }

    return append_char(ctx->arena, &ctx->output, &ctx->output_capacity,
                      &ctx->output_len, ch);
}

static CrmError sanitize_state_tag_open(SanitizerState *ctx, char ch,
                                       const char *input, size_t *idx)
{
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(input != NULL);
    CRM_ASSERT(idx != NULL);

    if (ch == '/') {
        ctx->is_closing_tag = true;
        return CRM_OK;
    }

    if (ch == '!') {
        if (input[*idx + 1] == '-' && input[*idx + 2] == '-') {
            ctx->state = STATE_COMMENT;
            *idx += 2;
        } else {
            ctx->state = STATE_TAG_CLOSE;
        }
        return CRM_OK;
    }

    if (isalpha(ch)) {
        ctx->state = STATE_TAG_NAME;
        ctx->tag_name[0] = ch;
        ctx->tag_name_len = 1;
        return CRM_OK;
    }

    ctx->state = STATE_TEXT;
    CrmError err = append_escaped_text(ctx->arena, &ctx->output,
                                      &ctx->output_capacity,
                                      &ctx->output_len, '<');
    if (err != CRM_OK) {
        return err;
    }
    return append_escaped_text(ctx->arena, &ctx->output,
                              &ctx->output_capacity,
                              &ctx->output_len, ch);
}

static CrmError sanitize_state_tag_name(SanitizerState *ctx, char ch)
{
    CRM_ASSERT(ctx != NULL);

    if (isalnum(ch) && ctx->tag_name_len < MAX_TAG_NAME_LEN - 1) {
        ctx->tag_name[ctx->tag_name_len++] = ch;
        return CRM_OK;
    }

    if (!isspace(ch) && ch != '>' && ch != '/') {
        ctx->state = STATE_TAG_CLOSE;
        return CRM_OK;
    }

    ctx->tag_name[ctx->tag_name_len] = '\0';
    ctx->in_safe_tag = is_safe_tag(ctx->tag_name, ctx->tag_name_len);

    CrmError err = CRM_OK;
    if (ctx->in_safe_tag) {
        err = append_char(ctx->arena, &ctx->output, &ctx->output_capacity,
                         &ctx->output_len, '<');
        if (err == CRM_OK && ctx->is_closing_tag) {
            err = append_char(ctx->arena, &ctx->output, &ctx->output_capacity,
                            &ctx->output_len, '/');
        }
        if (err == CRM_OK) {
            err = append_string(ctx->arena, &ctx->output, &ctx->output_capacity,
                               &ctx->output_len, ctx->tag_name, ctx->tag_name_len);
        }
    }

    if (err != CRM_OK) {
        return err;
    }

    if (ch == '>') {
        if (ctx->in_safe_tag) {
            err = append_char(ctx->arena, &ctx->output, &ctx->output_capacity,
                            &ctx->output_len, '>');
        }
        ctx->state = STATE_TEXT;
    } else if (ch == '/') {
        ctx->state = STATE_TAG_CLOSE;
    } else {
        ctx->state = ctx->in_safe_tag ? STATE_ATTR_NAME : STATE_TAG_CLOSE;
        ctx->attr_name_len = 0;
    }

    return err;
}

static CrmError sanitize_state_attr_name(SanitizerState *ctx, char ch)
{
    CRM_ASSERT(ctx != NULL);

    if (isalnum(ch) || ch == '-' || ch == '_') {
        if (ctx->attr_name_len < MAX_ATTR_NAME_LEN - 1) {
            ctx->attr_name[ctx->attr_name_len++] = ch;
        }
        return CRM_OK;
    }

    if (ch == '=') {
        ctx->attr_name[ctx->attr_name_len] = '\0';
        ctx->attr_is_safe = is_safe_attr(ctx->attr_name, ctx->attr_name_len) &&
                           !is_event_handler(ctx->attr_name, ctx->attr_name_len);
        ctx->attr_value_len = 0;
        ctx->state = STATE_ATTR_EQUALS;
        return CRM_OK;
    }

    if (isspace(ch)) {
        ctx->attr_name_len = 0;
        return CRM_OK;
    }

    CrmError err = CRM_OK;
    if (ch == '>') {
        err = append_char(ctx->arena, &ctx->output, &ctx->output_capacity,
                         &ctx->output_len, '>');
        ctx->state = STATE_TEXT;
    } else if (ch == '/') {
        ctx->state = STATE_TAG_CLOSE;
    } else {
        ctx->state = STATE_TAG_CLOSE;
    }

    return err;
}

static CrmError sanitize_state_attr_equals(SanitizerState *ctx, char ch)
{
    CRM_ASSERT(ctx != NULL);

    if (isspace(ch)) {
        return CRM_OK;
    }

    if (ch == '"' || ch == '\'') {
        ctx->quote_char = ch;
        ctx->state = STATE_ATTR_VALUE_QUOTED;
        return CRM_OK;
    }

    if (ch == '>') {
        ctx->state = STATE_TEXT;
        return append_char(ctx->arena, &ctx->output, &ctx->output_capacity,
                          &ctx->output_len, '>');
    }

    ctx->state = STATE_ATTR_VALUE_UNQUOTED;
    if (ctx->attr_value_len < MAX_ATTR_VALUE_LEN - 1) {
        ctx->attr_value[ctx->attr_value_len++] = ch;
    }
    return CRM_OK;
}

static CrmError output_safe_attribute(SanitizerState *ctx)
{
    CRM_ASSERT(ctx != NULL);

    if (!ctx->attr_is_safe) {
        return CRM_OK;
    }

    if (strncasecmp(ctx->attr_name, "href", 4) == 0) {
        if (has_dangerous_scheme(ctx->attr_value, ctx->attr_value_len)) {
            return CRM_OK;
        }
    }

    CrmError err = append_char(ctx->arena, &ctx->output,
                              &ctx->output_capacity, &ctx->output_len, ' ');
    if (err != CRM_OK) {
        return err;
    }

    err = append_string(ctx->arena, &ctx->output, &ctx->output_capacity,
                       &ctx->output_len, ctx->attr_name, ctx->attr_name_len);
    if (err != CRM_OK) {
        return err;
    }

    err = append_string(ctx->arena, &ctx->output, &ctx->output_capacity,
                       &ctx->output_len, "=\"", 2);
    if (err != CRM_OK) {
        return err;
    }

    err = append_string(ctx->arena, &ctx->output, &ctx->output_capacity,
                       &ctx->output_len, ctx->attr_value, ctx->attr_value_len);
    if (err != CRM_OK) {
        return err;
    }

    return append_char(ctx->arena, &ctx->output, &ctx->output_capacity,
                      &ctx->output_len, '"');
}

static CrmError sanitize_state_attr_value_quoted(SanitizerState *ctx, char ch)
{
    CRM_ASSERT(ctx != NULL);

    if (ch == ctx->quote_char) {
        ctx->attr_value[ctx->attr_value_len] = '\0';

        CrmError err = output_safe_attribute(ctx);
        if (err != CRM_OK) {
            return err;
        }

        ctx->state = STATE_ATTR_NAME;
        ctx->attr_name_len = 0;
        return CRM_OK;
    }

    if (ctx->attr_value_len < MAX_ATTR_VALUE_LEN - 1) {
        ctx->attr_value[ctx->attr_value_len++] = ch;
    }
    return CRM_OK;
}

static CrmError sanitize_state_attr_value_unquoted(SanitizerState *ctx, char ch)
{
    CRM_ASSERT(ctx != NULL);

    if (isspace(ch) || ch == '>') {
        ctx->attr_value[ctx->attr_value_len] = '\0';

        if (ctx->attr_is_safe &&
            !has_dangerous_scheme(ctx->attr_value, ctx->attr_value_len)) {
            CrmError err = output_safe_attribute(ctx);
            if (err != CRM_OK) {
                return err;
            }
        }

        if (ch == '>') {
            CrmError err = append_char(ctx->arena, &ctx->output,
                                      &ctx->output_capacity,
                                      &ctx->output_len, '>');
            if (err != CRM_OK) {
                return err;
            }
            ctx->state = STATE_TEXT;
        } else {
            ctx->state = STATE_ATTR_NAME;
            ctx->attr_name_len = 0;
        }
        return CRM_OK;
    }

    if (ctx->attr_value_len < MAX_ATTR_VALUE_LEN - 1) {
        ctx->attr_value[ctx->attr_value_len++] = ch;
    }
    return CRM_OK;
}

static CrmError sanitize_state_tag_close(SanitizerState *ctx, char ch)
{
    CRM_ASSERT(ctx != NULL);

    if (ch == '>') {
        ctx->state = STATE_TEXT;
    }
    return CRM_OK;
}

static CrmError sanitize_state_comment(SanitizerState *ctx, char ch,
                                      const char *input, size_t *idx)
{
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(input != NULL);
    CRM_ASSERT(idx != NULL);

    if (ch == '-' && input[*idx + 1] == '-' && input[*idx + 2] == '>') {
        ctx->state = STATE_TEXT;
        *idx += 2;
    }
    return CRM_OK;
}

static CrmError sanitize_process_char(SanitizerState *ctx, char ch,
                                     const char *input, size_t *idx)
{
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(input != NULL);
    CRM_ASSERT(idx != NULL);

    switch (ctx->state) {
        case STATE_TEXT:
            return sanitize_state_text(ctx, ch);

        case STATE_TAG_OPEN:
            return sanitize_state_tag_open(ctx, ch, input, idx);

        case STATE_TAG_NAME:
            return sanitize_state_tag_name(ctx, ch);

        case STATE_ATTR_NAME:
            return sanitize_state_attr_name(ctx, ch);

        case STATE_ATTR_EQUALS:
            return sanitize_state_attr_equals(ctx, ch);

        case STATE_ATTR_VALUE_QUOTED:
            return sanitize_state_attr_value_quoted(ctx, ch);

        case STATE_ATTR_VALUE_UNQUOTED:
            return sanitize_state_attr_value_unquoted(ctx, ch);

        case STATE_TAG_CLOSE:
            return sanitize_state_tag_close(ctx, ch);

        case STATE_COMMENT:
            return sanitize_state_comment(ctx, ch, input, idx);

        default:
            ctx->state = STATE_TEXT;
            return CRM_OK;
    }
}

CrmError html_sanitize(Arena *arena, const char *input, const char **out_sanitized)
{
    CRM_CHECK_NULL(arena);
    CRM_CHECK_NULL(input);
    CRM_CHECK_NULL(out_sanitized);

    size_t input_len = strlen(input);

    SanitizerState ctx = {0};
    ctx.arena = arena;
    ctx.state = STATE_TEXT;

    for (size_t i = 0; i < input_len; i++) {
        char ch = input[i];
        CrmError err = sanitize_process_char(&ctx, ch, input, &i);
        if (err != CRM_OK) {
            return err;
        }
    }

    CrmError err = append_char(ctx.arena, &ctx.output, &ctx.output_capacity,
                              &ctx.output_len, '\0');
    if (err != CRM_OK) {
        return err;
    }

    *out_sanitized = ctx.output;
    CRM_ASSERT(*out_sanitized != NULL);
    return CRM_OK;
}

CrmError html_strip_tags(Arena *arena, const char *input, const char **out_plain)
{
    CRM_CHECK_NULL(arena);
    CRM_CHECK_NULL(input);
    CRM_CHECK_NULL(out_plain);

    size_t input_len = strlen(input);

    char *output = NULL;
    size_t output_capacity = 0;
    size_t output_len = 0;

    bool in_tag = false;

    for (size_t i = 0; i < input_len; i++) {
        char ch = input[i];

        if (ch == '<') {
            in_tag = true;
        } else if (ch == '>') {
            in_tag = false;
        } else if (!in_tag) {
            CrmError err = append_char(arena, &output, &output_capacity,
                                      &output_len, ch);
            if (err != CRM_OK) {
                return err;
            }
        }
    }

    CrmError err = append_char(arena, &output, &output_capacity,
                              &output_len, '\0');
    if (err != CRM_OK) {
        return err;
    }

    *out_plain = output;
    CRM_ASSERT(*out_plain != NULL);
    return CRM_OK;
}
