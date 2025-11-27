
#include "util/hash.h"
#include "core/error.h"
#include <ctype.h>


#define FNV_OFFSET_BASIS 0xcbf29ce484222325ULL
#define FNV_PRIME        0x100000001b3ULL

uint64_t hash_fnv1a(const char *str)
{
    CRM_ASSERT(str != NULL);

    uint64_t hash = FNV_OFFSET_BASIS;


    while (*str) {
        hash ^= (uint64_t)(unsigned char)*str;
        hash *= FNV_PRIME;
        str++;
    }

    CRM_ASSERT(hash != 0 || str[0] == '\0');
    return hash;
}

uint64_t hash_fnv1a_bytes(const void *data, size_t len)
{
    CRM_ASSERT(data != NULL || len == 0);

    const uint8_t *bytes = (const uint8_t *)data;
    uint64_t hash = FNV_OFFSET_BASIS;


    for (size_t i = 0; i < len; i++) {
        hash ^= (uint64_t)bytes[i];
        hash *= FNV_PRIME;
    }

    return hash;
}

uint64_t hash_fnv1a_nocase(const char *str)
{
    CRM_ASSERT(str != NULL);

    uint64_t hash = FNV_OFFSET_BASIS;

    while (*str) {
        unsigned char c = (unsigned char)tolower((unsigned char)*str);
        hash ^= (uint64_t)c;
        hash *= FNV_PRIME;
        str++;
    }

    return hash;
}

uint64_t hash_combine(uint64_t h1, uint64_t h2)
{

    h1 ^= h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2);

    CRM_ASSERT(h1 != 0 || (h1 == 0 && h2 == 0));
    return h1;
}

uint64_t hash_int64(int64_t value)
{

    uint64_t x = (uint64_t)value;

    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    x = x ^ (x >> 31);

    return x;
}

size_t next_power_of_2(size_t n)
{
    CRM_ASSERT(n > 0);
    CRM_ASSERT(n <= ((size_t)1 << 62));

    if (is_power_of_2(n)) {
        return n;
    }

    n--;
    n |= n >> 1;
    n |= n >> 2;
    n |= n >> 4;
    n |= n >> 8;
    n |= n >> 16;
    n |= n >> 32;
    n++;

    CRM_ASSERT(is_power_of_2(n));
    return n;
}
