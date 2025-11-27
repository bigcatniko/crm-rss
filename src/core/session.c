#define _DEFAULT_SOURCE
#include "core/session.h"
#include "db/sqlite.h"
#include "util/hash.h"
#include "util/log.h"
#include <string.h>
#include <time.h>
#include <pthread.h>
#include <sys/random.h>
#include <stdlib.h>

typedef struct {
    int slot_index;
} HashEntry;

#define HASH_TABLE_SIZE 512
CRM_STATIC_ASSERT(HASH_TABLE_SIZE >= SESSION_MAX_SLOTS * 2, hash_table_sufficient_size);
CRM_STATIC_ASSERT((HASH_TABLE_SIZE & (HASH_TABLE_SIZE - 1)) == 0, hash_table_power_of_2);

#define BLOOM_FILTER_BITS 128
#define BLOOM_NUM_HASHES 3
typedef struct {
    uint64_t bits[2];
} BloomFilter;

#define BLOOM_SEED_1 0xcbf29ce484222325ULL
#define BLOOM_SEED_2 0x9e3779b97f4a7c15ULL
#define BLOOM_SEED_3 0x517cc1b727220a95ULL

struct SessionStore {
    Session sessions[SESSION_MAX_SLOTS];
    HashEntry hash_table[HASH_TABLE_SIZE];
    BloomFilter bloom;
    size_t count;
    pthread_mutex_t mutex;
    Database *db;
};

static uint64_t get_monotonic_ms(void) {
    struct timespec ts;
    int ret = clock_gettime(CLOCK_MONOTONIC, &ts);
    CRM_ASSERT(ret == 0);
    (void)ret;

    uint64_t ms = (uint64_t)ts.tv_sec * 1000ULL;
    ms += (uint64_t)ts.tv_nsec / 1000000ULL;
    return ms;
}

static void save_session_to_db(Database *db, const Session *s) {
    CRM_ASSERT(s != NULL);
    CRM_ASSERT(s->active);

    if (db == NULL) {
        return;
    }

    CrmError err = db_session_save(db, s->session_id, s->csrf_token,
                                   s->user_id, s->username,
                                   (int64_t)s->created_at,
                                   (int64_t)s->last_activity);
    if (err != CRM_OK) {
        log_warn("Failed to save session to database: %d", err);
    }
}

static CrmError generate_random_hex(char *buf, size_t hex_len) {
    CRM_ASSERT(buf != NULL);
    CRM_ASSERT(hex_len > 0);
    CRM_ASSERT(hex_len % 2 == 0);

    size_t byte_len = hex_len / 2;
    unsigned char random_bytes[32];

    CRM_ASSERT(byte_len <= sizeof(random_bytes));

    ssize_t ret = getrandom(random_bytes, byte_len, 0);
    if (ret != (ssize_t)byte_len) {
        return CRM_ERR_INTERNAL;
    }

    const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < byte_len; i++) {
        buf[i * 2] = hex[(random_bytes[i] >> 4) & 0x0F];
        buf[i * 2 + 1] = hex[random_bytes[i] & 0x0F];
    }
    buf[hex_len] = '\0';

    return CRM_OK;
}

static bool secure_compare_session(const char *a, const char *b) {
    CRM_ASSERT(a != NULL);
    CRM_ASSERT(b != NULL);

    volatile unsigned char result = 0;

    for (size_t i = 0; i < SESSION_ID_LEN; i++) {
        result |= (unsigned char)(a[i] ^ b[i]);
    }

    return result == 0;
}

static inline uint64_t bloom_hash_with_seed(const char *session_id, uint64_t seed) {
    CRM_ASSERT(session_id != NULL);

    uint64_t hash = seed;
    const uint64_t fnv_prime = 0x100000001b3ULL;

    for (size_t i = 0; i < SESSION_ID_LEN; i++) {
        hash ^= (uint64_t)(unsigned char)session_id[i];
        hash *= fnv_prime;
    }

    return hash;
}

static inline void bloom_add(BloomFilter *bloom, const char *session_id) {
    CRM_ASSERT(bloom != NULL);
    CRM_ASSERT(session_id != NULL);

    /* Compute 3 hash values with different seeds - NASA Rule 2: bounded loop */
    uint64_t h1 = bloom_hash_with_seed(session_id, BLOOM_SEED_1);
    uint64_t h2 = bloom_hash_with_seed(session_id, BLOOM_SEED_2);
    uint64_t h3 = bloom_hash_with_seed(session_id, BLOOM_SEED_3);

    size_t bit1 = h1 % BLOOM_FILTER_BITS;
    size_t bit2 = h2 % BLOOM_FILTER_BITS;
    size_t bit3 = h3 % BLOOM_FILTER_BITS;

    bloom->bits[bit1 / 64] |= (1ULL << (bit1 % 64));
    bloom->bits[bit2 / 64] |= (1ULL << (bit2 % 64));
    bloom->bits[bit3 / 64] |= (1ULL << (bit3 % 64));
}

static inline bool bloom_might_contain(const BloomFilter *bloom, const char *session_id) {
    CRM_ASSERT(bloom != NULL);
    CRM_ASSERT(session_id != NULL);

    uint64_t h1 = bloom_hash_with_seed(session_id, BLOOM_SEED_1);
    uint64_t h2 = bloom_hash_with_seed(session_id, BLOOM_SEED_2);
    uint64_t h3 = bloom_hash_with_seed(session_id, BLOOM_SEED_3);

    size_t bit1 = h1 % BLOOM_FILTER_BITS;
    size_t bit2 = h2 % BLOOM_FILTER_BITS;
    size_t bit3 = h3 % BLOOM_FILTER_BITS;

    bool has_bit1 = (bloom->bits[bit1 / 64] & (1ULL << (bit1 % 64))) != 0;
    bool has_bit2 = (bloom->bits[bit2 / 64] & (1ULL << (bit2 % 64))) != 0;
    bool has_bit3 = (bloom->bits[bit3 / 64] & (1ULL << (bit3 % 64))) != 0;

    return has_bit1 && has_bit2 && has_bit3;
}

static inline size_t hash_session_id(const char *session_id) {
    CRM_ASSERT(session_id != NULL);

    uint64_t hash = hash_fnv1a_bytes(session_id, SESSION_ID_LEN);

    return hash_to_index(hash, HASH_TABLE_SIZE);
}

static void hash_table_insert(SessionStore *store, const char *session_id, int slot) {
    CRM_ASSERT(store != NULL);
    CRM_ASSERT(session_id != NULL);
    CRM_ASSERT(slot >= 0 && slot < SESSION_MAX_SLOTS);

    size_t index = hash_session_id(session_id);

    for (size_t i = 0; i < HASH_TABLE_SIZE; i++) {
        size_t probe = (index + i * i) & (HASH_TABLE_SIZE - 1);

        if (store->hash_table[probe].slot_index == -1) {
            store->hash_table[probe].slot_index = slot;
            return;
        }
    }

    CRM_ASSERT(0 && "Hash table full - should be impossible");
}

static void hash_table_remove(SessionStore *store, const char *session_id) {
    CRM_ASSERT(store != NULL);
    CRM_ASSERT(session_id != NULL);

    size_t index = hash_session_id(session_id);

    for (size_t i = 0; i < HASH_TABLE_SIZE; i++) {
        size_t probe = (index + i * i) & (HASH_TABLE_SIZE - 1);
        int slot = store->hash_table[probe].slot_index;

        if (slot == -1) {
            return;
        }

        if (secure_compare_session(store->sessions[slot].session_id, session_id)) {
            store->hash_table[probe].slot_index = -1;

            size_t j = 1;
            while (j < HASH_TABLE_SIZE) {
                size_t next_probe = (probe + j * j) & (HASH_TABLE_SIZE - 1);
                int next_slot = store->hash_table[next_probe].slot_index;

                if (next_slot == -1) {
                    break;
                }

                Session *s = &store->sessions[next_slot];
                size_t ideal_idx = hash_session_id(s->session_id);
                size_t dist_from_ideal = (next_probe - ideal_idx) & (HASH_TABLE_SIZE - 1);

                if (dist_from_ideal > 0) {
                    store->hash_table[probe].slot_index = next_slot;
                    store->hash_table[next_probe].slot_index = -1;
                    probe = next_probe;
                }

                j++;
            }

            return;
        }
    }
}

static int find_session_slot(SessionStore *store, const char *session_id) {
    CRM_ASSERT(store != NULL);
    CRM_ASSERT(session_id != NULL);

    if (!bloom_might_contain(&store->bloom, session_id)) {
        return -1;
    }

    size_t index = hash_session_id(session_id);

    for (size_t i = 0; i < HASH_TABLE_SIZE; i++) {
        size_t probe = (index + i * i) & (HASH_TABLE_SIZE - 1);
        int slot = store->hash_table[probe].slot_index;

        if (slot == -1) {
            return -1;
        }

        Session *s = &store->sessions[slot];
        CRM_ASSERT(s->active);

        if (secure_compare_session(s->session_id, session_id)) {
            return slot;
        }
    }

    return -1;
}

static int find_free_slot(SessionStore *store) {
    CRM_ASSERT(store != NULL);

    for (size_t i = 0; i < SESSION_MAX_SLOTS; i++) {
        if (!store->sessions[i].active) {
            return (int)i;
        }
    }

    return -1;
}

CrmError session_store_create(Database *db, SessionStore **out) {
    CRM_CHECK_NULL(out);

    SessionStore *store = (SessionStore *)malloc(sizeof(SessionStore));
    if (store == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    memset(store, 0, sizeof(SessionStore));

    store->db = db;

    for (size_t i = 0; i < HASH_TABLE_SIZE; i++) {
        store->hash_table[i].slot_index = -1;
    }

    CRM_ASSERT(store->bloom.bits[0] == 0);
    CRM_ASSERT(store->bloom.bits[1] == 0);

    int ret = pthread_mutex_init(&store->mutex, NULL);
    if (ret != 0) {
        free(store);
        return CRM_ERR_IO_FAILED;
    }

    *out = store;
    return CRM_OK;
}

void session_store_destroy(SessionStore *store) {
    if (store == NULL) {
        return;
    }

    pthread_mutex_destroy(&store->mutex);
    free(store);
}

CrmError session_get_or_create(SessionStore *store, const char *session_id,
                                Session **out) {
    CRM_CHECK_NULL(store);
    CRM_CHECK_NULL(out);

    pthread_mutex_lock(&store->mutex);

    if (session_id != NULL && session_id[0] != '\0') {
        int slot = find_session_slot(store, session_id);
        if (slot >= 0) {
            Session *s = &store->sessions[slot];
            s->last_activity = get_monotonic_ms();
            *out = s;
            pthread_mutex_unlock(&store->mutex);
            return CRM_OK;
        }
    }

    if (store->count >= SESSION_MAX_SLOTS) {
        pthread_mutex_unlock(&store->mutex);
        return CRM_ERR_OVERFLOW;
    }

    int slot = find_free_slot(store);
    CRM_ASSERT(slot >= 0);

    Session *s = &store->sessions[slot];
    s->active = true;
    s->user_id = 0;
    s->username[0] = '\0';

    CrmError err = generate_random_hex(s->session_id, SESSION_ID_LEN);
    if (err != CRM_OK) {
        pthread_mutex_unlock(&store->mutex);
        return err;
    }

    err = generate_random_hex(s->csrf_token, SESSION_CSRF_LEN);
    if (err != CRM_OK) {
        s->active = false;
        pthread_mutex_unlock(&store->mutex);
        return err;
    }

    uint64_t now = get_monotonic_ms();
    s->created_at = now;
    s->last_activity = now;
    store->count++;

    bloom_add(&store->bloom, s->session_id);

    hash_table_insert(store, s->session_id, slot);

    save_session_to_db(store->db, s);

    *out = s;
    pthread_mutex_unlock(&store->mutex);
    return CRM_OK;
}

CrmError session_get_csrf_token(SessionStore *store, const char *session_id,
                                 const char **out_token) {
    CRM_CHECK_NULL(store);
    CRM_CHECK_NULL(session_id);
    CRM_CHECK_NULL(out_token);

    pthread_mutex_lock(&store->mutex);

    int slot = find_session_slot(store, session_id);
    if (slot < 0) {
        pthread_mutex_unlock(&store->mutex);
        return CRM_ERR_NOT_FOUND;
    }

    Session *s = &store->sessions[slot];
    CRM_ASSERT(s->active);

    s->last_activity = get_monotonic_ms();
    *out_token = s->csrf_token;

    pthread_mutex_unlock(&store->mutex);
    return CRM_OK;
}

CrmError session_rotate_csrf(SessionStore *store, const char *session_id) {
    CRM_CHECK_NULL(store);
    CRM_CHECK_NULL(session_id);

    pthread_mutex_lock(&store->mutex);

    int slot = find_session_slot(store, session_id);
    if (slot < 0) {
        pthread_mutex_unlock(&store->mutex);
        return CRM_ERR_NOT_FOUND;
    }

    Session *s = &store->sessions[slot];
    CRM_ASSERT(s->active);

    CrmError err = generate_random_hex(s->csrf_token, SESSION_CSRF_LEN);
    if (err != CRM_OK) {
        pthread_mutex_unlock(&store->mutex);
        return err;
    }

    s->last_activity = get_monotonic_ms();

    pthread_mutex_unlock(&store->mutex);
    return CRM_OK;
}

CrmError session_destroy(SessionStore *store, const char *session_id) {
    CRM_CHECK_NULL(store);
    CRM_CHECK_NULL(session_id);

    pthread_mutex_lock(&store->mutex);

    int slot = find_session_slot(store, session_id);
    if (slot < 0) {
        pthread_mutex_unlock(&store->mutex);
        return CRM_ERR_NOT_FOUND;
    }

    Session *s = &store->sessions[slot];
    CRM_ASSERT(s->active);

    if (store->db != NULL) {
        CrmError err = db_session_delete(store->db, session_id);
        if (err != CRM_OK) {
            log_warn("Failed to delete session from database: %d", err);
        }
    }

    hash_table_remove(store, session_id);

    memset(s, 0, sizeof(Session));
    s->active = false;

    CRM_ASSERT(store->count > 0);
    store->count--;

    pthread_mutex_unlock(&store->mutex);
    return CRM_OK;
}

int session_cleanup_expired(SessionStore *store, uint64_t max_age_ms) {
    if (store == NULL) {
        return 0;
    }

    pthread_mutex_lock(&store->mutex);

    uint64_t now = get_monotonic_ms();
    int removed = 0;

    for (size_t i = 0; i < SESSION_MAX_SLOTS; i++) {
        Session *s = &store->sessions[i];

        if (!s->active) {
            continue;
        }

        uint64_t age = now - s->last_activity;
        if (age > max_age_ms) {
            if (store->db != NULL) {
                CrmError err = db_session_delete(store->db, s->session_id);
                if (err != CRM_OK) {
                    log_warn("Failed to delete expired session from database: %d", err);
                }
            }

            hash_table_remove(store, s->session_id);

            memset(s, 0, sizeof(Session));
            s->active = false;
            removed++;

            CRM_ASSERT(store->count > 0);
            store->count--;
        }
    }

    if (store->db != NULL) {
        CrmError err = db_sessions_cleanup(store->db, max_age_ms);
        if (err != CRM_OK) {
            log_warn("Failed to cleanup database sessions: %d", err);
        }
    }

    pthread_mutex_unlock(&store->mutex);
    return removed;
}

CrmError session_set_user(SessionStore *store, const char *session_id,
                          int64_t user_id, const char *username) {
    CRM_CHECK_NULL(store);
    CRM_CHECK_NULL(session_id);
    CRM_CHECK_NULL(username);
    CRM_ASSERT(user_id > 0);

    pthread_mutex_lock(&store->mutex);

    int slot = find_session_slot(store, session_id);
    if (slot < 0) {
        pthread_mutex_unlock(&store->mutex);
        return CRM_ERR_NOT_FOUND;
    }

    Session *s = &store->sessions[slot];
    CRM_ASSERT(s->active);

    s->user_id = user_id;

    size_t username_len = strlen(username);
    size_t copy_len = username_len < 63 ? username_len : 63;
    memcpy(s->username, username, copy_len);
    s->username[copy_len] = '\0';

    s->last_activity = get_monotonic_ms();

    save_session_to_db(store->db, s);

    pthread_mutex_unlock(&store->mutex);
    return CRM_OK;
}

CrmError session_clear_user(SessionStore *store, const char *session_id) {
    CRM_CHECK_NULL(store);
    CRM_CHECK_NULL(session_id);

    pthread_mutex_lock(&store->mutex);

    int slot = find_session_slot(store, session_id);
    if (slot < 0) {
        pthread_mutex_unlock(&store->mutex);
        return CRM_ERR_NOT_FOUND;
    }

    Session *s = &store->sessions[slot];
    CRM_ASSERT(s->active);

    s->user_id = 0;
    s->username[0] = '\0';
    s->last_activity = get_monotonic_ms();

    save_session_to_db(store->db, s);

    pthread_mutex_unlock(&store->mutex);
    return CRM_OK;
}

CrmError session_get_user_id(SessionStore *store, const char *session_id, int64_t *out_user_id) {
    CRM_CHECK_NULL(store);
    CRM_CHECK_NULL(session_id);
    CRM_CHECK_NULL(out_user_id);

    pthread_mutex_lock(&store->mutex);

    int slot = find_session_slot(store, session_id);
    if (slot < 0) {
        pthread_mutex_unlock(&store->mutex);
        *out_user_id = 0;
        return CRM_ERR_NOT_FOUND;
    }

    Session *s = &store->sessions[slot];
    CRM_ASSERT(s->active);

    *out_user_id = s->user_id;
    s->last_activity = get_monotonic_ms();

    pthread_mutex_unlock(&store->mutex);
    return CRM_OK;
}

typedef struct {
    SessionStore *store;
    int loaded_count;
} LoadSessionCtx;

static CrmError load_session_row(void *user_data, int col_count,
                                  const char **col_names, const char **col_values) {
    CRM_ASSERT(user_data != NULL);
    CRM_ASSERT(col_names != NULL);
    CRM_ASSERT(col_values != NULL);

    LoadSessionCtx *ctx = (LoadSessionCtx *)user_data;
    SessionStore *store = ctx->store;

    if (store->count >= SESSION_MAX_SLOTS) {
        log_warn("Session store full, cannot load more sessions");
        return CRM_OK;
    }

    int session_id_idx = -1, csrf_token_idx = -1, user_id_idx = -1;
    int username_idx = -1, created_at_idx = -1, last_activity_idx = -1;

    for (int i = 0; i < col_count && i < 64; i++) {
        if (strcmp(col_names[i], "session_id") == 0) session_id_idx = i;
        else if (strcmp(col_names[i], "csrf_token") == 0) csrf_token_idx = i;
        else if (strcmp(col_names[i], "user_id") == 0) user_id_idx = i;
        else if (strcmp(col_names[i], "username") == 0) username_idx = i;
        else if (strcmp(col_names[i], "created_at") == 0) created_at_idx = i;
        else if (strcmp(col_names[i], "last_activity") == 0) last_activity_idx = i;
    }

    if (session_id_idx < 0 || csrf_token_idx < 0 || created_at_idx < 0 || last_activity_idx < 0) {
        log_warn("Missing required session fields in database row");
        return CRM_OK;
    }

    int slot = find_free_slot(store);
    if (slot < 0) {
        log_warn("No free slots for session");
        return CRM_OK;
    }

    Session *s = &store->sessions[slot];
    s->active = true;

    size_t session_id_len = strlen(col_values[session_id_idx]);
    size_t copy_len = session_id_len < SESSION_ID_LEN ? session_id_len : SESSION_ID_LEN;
    memcpy(s->session_id, col_values[session_id_idx], copy_len);
    s->session_id[copy_len] = '\0';

    size_t csrf_len = strlen(col_values[csrf_token_idx]);
    copy_len = csrf_len < SESSION_CSRF_LEN ? csrf_len : SESSION_CSRF_LEN;
    memcpy(s->csrf_token, col_values[csrf_token_idx], copy_len);
    s->csrf_token[copy_len] = '\0';

    s->user_id = 0;
    if (user_id_idx >= 0 && col_values[user_id_idx] != NULL) {
        s->user_id = (int64_t)atoll(col_values[user_id_idx]);
    }

    s->username[0] = '\0';
    if (username_idx >= 0 && col_values[username_idx] != NULL) {
        size_t username_len = strlen(col_values[username_idx]);
        copy_len = username_len < 63 ? username_len : 63;
        memcpy(s->username, col_values[username_idx], copy_len);
        s->username[copy_len] = '\0';
    }

    s->created_at = (uint64_t)atoll(col_values[created_at_idx]);
    s->last_activity = (uint64_t)atoll(col_values[last_activity_idx]);

    bloom_add(&store->bloom, s->session_id);
    hash_table_insert(store, s->session_id, slot);

    store->count++;
    ctx->loaded_count++;

    return CRM_OK;
}

CrmError session_store_load_all(SessionStore *store) {
    CRM_CHECK_NULL(store);

    if (store->db == NULL) {
        log_debug("No database configured, skipping session load");
        return CRM_OK;
    }

    pthread_mutex_lock(&store->mutex);

    LoadSessionCtx ctx = { .store = store, .loaded_count = 0 };

    CrmError err = db_sessions_load_all(store->db, load_session_row, &ctx);
    if (err != CRM_OK) {
        pthread_mutex_unlock(&store->mutex);
        log_error("Failed to load sessions from database: %d", err);
        return err;
    }

    pthread_mutex_unlock(&store->mutex);

    log_info("Loaded %d sessions from database", ctx.loaded_count);
    return CRM_OK;
}
