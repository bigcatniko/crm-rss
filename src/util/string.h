#ifndef CRM_UTIL_STRING_H
#define CRM_UTIL_STRING_H

/*
 * LifeCRM - String Utilities
 *
 * Safe string operations with bounds checking.
 * All functions return error codes, no silent truncation.
 */

#include <stddef.h>
#include <stdbool.h>
#include "core/error.h"
#include "core/arena.h"

/*
 * Safe string copy with bounds checking.
 *
 * @param dest Destination buffer
 * @param dest_size Size of destination buffer
 * @param src Source string (null-terminated)
 * @return CRM_OK on success, CRM_ERR_BUFFER_TOO_SMALL if truncated
 *
 * @pre dest != NULL && src != NULL && dest_size > 0
 * @post dest is null-terminated
 */
CrmError str_copy(char *dest, size_t dest_size, const char *src);

/*
 * Safe string concatenation.
 *
 * @param dest Destination buffer (existing string)
 * @param dest_size Total size of destination buffer
 * @param src String to append
 * @return CRM_OK on success, CRM_ERR_BUFFER_TOO_SMALL if truncated
 */
CrmError str_concat(char *dest, size_t dest_size, const char *src);

/*
 * String equality check.
 */
bool str_eq(const char *a, const char *b);

/*
 * Case-insensitive string equality.
 */
bool str_eq_nocase(const char *a, const char *b);

/*
 * Check if string starts with prefix.
 */
bool str_starts_with(const char *str, const char *prefix);

/*
 * Check if string ends with suffix.
 */
bool str_ends_with(const char *str, const char *suffix);

/*
 * Find first occurrence of character.
 *
 * @param str String to search
 * @param c Character to find
 * @param out_index Output index of character (-1 if not found)
 * @return CRM_OK always
 */
CrmError str_find_char(const char *str, char c, int *out_index);

/*
 * Duplicate string into arena.
 *
 * @param arena Arena for allocation
 * @param str String to duplicate
 * @param out_dup Output duplicated string
 * @return CRM_OK on success, CRM_ERR_ALLOC_FAILED if arena exhausted
 */
CrmError str_dup(Arena *arena, const char *str, const char **out_dup);

/*
 * Duplicate string with length into arena.
 */
CrmError str_dup_n(Arena *arena, const char *str, size_t len, const char **out_dup);

/*
 * Parse integer from string.
 *
 * @param str String to parse
 * @param out_value Output integer value
 * @return CRM_OK on success, CRM_ERR_PARSE_FAILED on invalid input
 */
CrmError str_parse_int(const char *str, int *out_value);

/*
 * Parse int64 from string.
 */
CrmError str_parse_int64(const char *str, int64_t *out_value);

/*
 * Trim whitespace from both ends (modifies string in place).
 * Returns pointer to start of trimmed content.
 */
char *str_trim(char *str);

/*
 * Split string by delimiter.
 *
 * @param arena Arena for part allocations
 * @param str String to split
 * @param delim Delimiter character
 * @param out_parts Output array of parts
 * @param max_parts Maximum number of parts
 * @param out_count Actual number of parts
 * @return CRM_OK on success
 */
CrmError str_split(Arena *arena, const char *str, char delim,
                   const char **out_parts, size_t max_parts, size_t *out_count);

#endif /* CRM_UTIL_STRING_H */
