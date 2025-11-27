#ifndef CRM_SANITIZE_H
#define CRM_SANITIZE_H

#include "core/arena.h"
#include "core/error.h"

// Sanitize HTML content - removes dangerous tags and attributes
// Safe tags: p, br, div, span, a, strong, b, em, i, u, ul, ol, li, h1-h6, blockquote, pre, code
// Safe attributes: href (on a only, validated), class
// Removes: script, style, iframe, object, embed, form, input, on* attributes, javascript: URLs
//
// Ownership: Output string allocated in arena, caller owns arena lifecycle
// Thread-safe: No global state, reentrant
CrmError html_sanitize(Arena *arena, const char *input, const char **out_sanitized);

// Strip ALL HTML tags - returns plain text only
// Decodes HTML entities and removes all markup
//
// Ownership: Output string allocated in arena, caller owns arena lifecycle
// Thread-safe: No global state, reentrant
CrmError html_strip_tags(Arena *arena, const char *input, const char **out_plain);

#endif // CRM_SANITIZE_H
