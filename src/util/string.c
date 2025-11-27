
#include "util/string.h"
#include <string.h>
#include <ctype.h>
#include <stdlib.h>
#include <limits.h>
#include <errno.h>

CrmError str_copy(char *dest, size_t dest_size, const char *src)
{
    CRM_ASSERT(dest != NULL);
    CRM_ASSERT(src != NULL);
    CRM_ASSERT(dest_size > 0);

    size_t src_len = strlen(src);

    if (src_len >= dest_size) {

        memcpy(dest, src, dest_size - 1);
        dest[dest_size - 1] = '\0';
        return CRM_ERR_BUFFER_TOO_SMALL;
    }

    memcpy(dest, src, src_len + 1);
    return CRM_OK;
}

CrmError str_concat(char *dest, size_t dest_size, const char *src)
{
    CRM_ASSERT(dest != NULL);
    CRM_ASSERT(src != NULL);
    CRM_ASSERT(dest_size > 0);

    size_t dest_len = strlen(dest);
    size_t src_len = strlen(src);

    if (dest_len + src_len >= dest_size) {

        size_t remaining = dest_size - dest_len - 1;
        if (remaining > 0) {
            memcpy(dest + dest_len, src, remaining);
        }
        dest[dest_size - 1] = '\0';
        return CRM_ERR_BUFFER_TOO_SMALL;
    }

    memcpy(dest + dest_len, src, src_len + 1);
    return CRM_OK;
}

inline bool str_eq(const char *a, const char *b)
{
    CRM_ASSERT(a != NULL);
    CRM_ASSERT(b != NULL);

    return strcmp(a, b) == 0;
}

bool str_eq_nocase(const char *a, const char *b)
{
    CRM_ASSERT(a != NULL);
    CRM_ASSERT(b != NULL);


    for (size_t i = 0; i < SIZE_MAX && *a && *b; i++) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }

    return *a == *b;
}

bool str_starts_with(const char *str, const char *prefix)
{
    CRM_ASSERT(str != NULL);
    CRM_ASSERT(prefix != NULL);

    size_t prefix_len = strlen(prefix);
    return strncmp(str, prefix, prefix_len) == 0;
}

bool str_ends_with(const char *str, const char *suffix)
{
    CRM_ASSERT(str != NULL);
    CRM_ASSERT(suffix != NULL);

    size_t str_len = strlen(str);
    size_t suffix_len = strlen(suffix);

    if (suffix_len > str_len) {
        return false;
    }

    return strcmp(str + str_len - suffix_len, suffix) == 0;
}

CrmError str_find_char(const char *str, char c, int *out_index)
{
    CRM_ASSERT(str != NULL);
    CRM_ASSERT(out_index != NULL);

    const char *found = strchr(str, c);
    if (found == NULL) {
        *out_index = -1;
    } else {
        *out_index = (int)(found - str);
    }

    return CRM_OK;
}

CrmError str_dup(Arena *arena, const char *str, const char **out_dup)
{
    CRM_ASSERT(arena != NULL);
    CRM_ASSERT(str != NULL);
    CRM_ASSERT(out_dup != NULL);

    size_t len = strlen(str);
    return str_dup_n(arena, str, len, out_dup);
}

CrmError str_dup_n(Arena *arena, const char *str, size_t len, const char **out_dup)
{
    CRM_ASSERT(arena != NULL);
    CRM_ASSERT(str != NULL);
    CRM_ASSERT(out_dup != NULL);

    char *dup = arena_alloc(arena, len + 1, 1);
    if (dup == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    memcpy(dup, str, len);
    dup[len] = '\0';
    *out_dup = dup;

    return CRM_OK;
}

CrmError str_parse_int(const char *str, int *out_value)
{
    CRM_ASSERT(str != NULL);
    CRM_ASSERT(out_value != NULL);


    for (size_t i = 0; i < 32 && isspace((unsigned char)*str); i++) {
        str++;
    }

    if (*str == '\0') {
        return CRM_ERR_PARSE_FAILED;
    }

    char *end;
    errno = 0;
    long val = strtol(str, &end, 10);

    if (errno == ERANGE || val > INT_MAX || val < INT_MIN) {
        return CRM_ERR_OVERFLOW;
    }

    if (end == str || *end != '\0') {


        for (size_t i = 0; i < 32 && isspace((unsigned char)*end); i++) {
            end++;
        }
        if (*end != '\0') {
            return CRM_ERR_PARSE_FAILED;
        }
    }

    *out_value = (int)val;
    return CRM_OK;
}

CrmError str_parse_int64(const char *str, int64_t *out_value)
{
    CRM_ASSERT(str != NULL);
    CRM_ASSERT(out_value != NULL);


    for (size_t i = 0; i < 32 && isspace((unsigned char)*str); i++) {
        str++;
    }

    if (*str == '\0') {
        return CRM_ERR_PARSE_FAILED;
    }

    char *end;
    errno = 0;
    long long val = strtoll(str, &end, 10);

    if (errno == ERANGE) {
        return CRM_ERR_OVERFLOW;
    }


    for (size_t i = 0; i < 32 && isspace((unsigned char)*end); i++) {
        end++;
    }

    if (end == str || *end != '\0') {
        return CRM_ERR_PARSE_FAILED;
    }

    *out_value = (int64_t)val;
    return CRM_OK;
}

char *str_trim(char *str)
{
    CRM_ASSERT(str != NULL);

    size_t len = strlen(str);


    for (size_t i = 0; i < len && isspace((unsigned char)*str); i++) {
        str++;
    }

    if (*str == '\0') {
        return str;
    }


    char *end = str + strlen(str) - 1;
    for (size_t i = 0; i < len && end > str && isspace((unsigned char)*end); i++) {
        end--;
    }
    end[1] = '\0';

    CRM_ASSERT(str != NULL);
    return str;
}

CrmError str_split(Arena *arena, const char *str, char delim,
                   const char **out_parts, size_t max_parts, size_t *out_count)
{
    CRM_ASSERT(arena != NULL);
    CRM_ASSERT(str != NULL);
    CRM_ASSERT(out_parts != NULL);
    CRM_ASSERT(out_count != NULL);
    CRM_ASSERT(max_parts > 0);

    size_t count = 0;
    const char *start = str;
    const char *p = str;


    size_t max_iterations = strlen(str) + 1;
    for (size_t i = 0; i < max_iterations && count < max_parts; i++) {
        if (*p == delim || *p == '\0') {
            size_t part_len = (size_t)(p - start);
            const char *part;
            CRM_CHECK(str_dup_n(arena, start, part_len, &part));
            out_parts[count++] = part;
            start = p + 1;
        }

        if (*p == '\0') {
            break;
        }
        p++;
    }

    *out_count = count;
    CRM_ASSERT(*out_count <= max_parts);
    return CRM_OK;
}
