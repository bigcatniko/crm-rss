#ifndef CRM_UTIL_HASH_H
#define CRM_UTIL_HASH_H

/*
 * LifeCRM - Hash Functions
 *
 * Fast, high-quality hash functions for hash tables and checksums.
 * FNV-1a for strings, xxHash-style for binary data.
 */

#include <stddef.h>
#include <stdint.h>

/*
 * FNV-1a hash for null-terminated strings.
 * Good distribution, simple implementation.
 *
 * @param str String to hash (null-terminated)
 * @return 64-bit hash value
 */
uint64_t hash_fnv1a(const char *str);

/*
 * FNV-1a hash for binary data.
 *
 * @param data Data to hash
 * @param len Length in bytes
 * @return 64-bit hash value
 */
uint64_t hash_fnv1a_bytes(const void *data, size_t len);

/*
 * Case-insensitive string hash.
 *
 * @param str String to hash
 * @return 64-bit hash value
 */
uint64_t hash_fnv1a_nocase(const char *str);

/*
 * Combine two hash values.
 * Use for hashing composite keys.
 *
 * @param h1 First hash
 * @param h2 Second hash
 * @return Combined hash
 */
uint64_t hash_combine(uint64_t h1, uint64_t h2);

/*
 * Hash integer value.
 * Uses splitmix64 for good distribution.
 *
 * @param value Integer to hash
 * @return 64-bit hash value
 */
uint64_t hash_int64(int64_t value);

/*
 * Reduce hash to table index.
 * Uses fast modulo alternative for power-of-2 sizes.
 *
 * @param hash Full hash value
 * @param table_size Size of hash table (should be power of 2)
 * @return Index in range [0, table_size)
 */
static inline size_t hash_to_index(uint64_t hash, size_t table_size)
{
    /* Fast modulo for power-of-2 sizes */
    return (size_t)(hash & (table_size - 1));
}

/*
 * Check if value is power of 2.
 */
static inline int is_power_of_2(size_t n)
{
    return n > 0 && (n & (n - 1)) == 0;
}

/*
 * Round up to next power of 2.
 */
size_t next_power_of_2(size_t n);

#endif /* CRM_UTIL_HASH_H */
