#ifndef CRM_CONFIG_H
#define CRM_CONFIG_H

/*
 * LifeCRM - Compile-time Configuration
 *
 * All tunable parameters defined here. Override at compile time with -D flags.
 * Example: gcc -DCRM_MAX_CONNECTIONS=64 -DCRM_MAX_BODY_SIZE=262144 ...
 *
 * NASA Rule 8: Only simple #define constants, no macro functions.
 *
 * ============================================================================
 * DEPLOYMENT PROFILES - Choose settings based on your use case:
 * ============================================================================
 *
 * PERSONAL (Default) - Single user, local machine
 *   Connections: 32      Body: 64KB    Response: 128KB   Arena: 32MB
 *   Memory per connection: ~200KB, Total server: ~12MB
 *
 * SMALL SERVER - Few users, LAN deployment
 *   Connections: 64      Body: 256KB   Response: 256KB   Arena: 64MB
 *   Memory per connection: ~520KB, Total server: ~38MB
 *
 * PRODUCTION - Many users, internet-facing
 *   Connections: 128     Body: 1MB     Response: 512KB   Arena: 256MB
 *   Memory per connection: ~1.5MB, Total server: ~200MB
 *
 * ============================================================================
 * MEMORY CALCULATION FORMULA:
 * ============================================================================
 *
 * Total Server Memory = (MAX_CONNECTIONS × Connection Size) + REQUEST_ARENA + 5MB overhead
 *
 * Connection Size = HEADER_SIZE + BODY_SIZE + RESPONSE_BUF_SIZE + 200 bytes
 *
 * Example (Personal profile):
 *   Connection = 8KB + 64KB + 128KB + 200 = ~200KB
 *   32 connections × 200KB = 6.4MB
 *   + 512KB request arena + 5MB overhead = ~12MB
 *   Arena size 32MB provides 20MB headroom
 *
 * IMPORTANT: CRM_GLOBAL_ARENA_SIZE must be larger than Total Server Memory!
 * ============================================================================
 */

/*===========================================================================
 * SERVER CONFIGURATION
 *===========================================================================*/

/* Default HTTP port
 * Range: 1-65535 (ports < 1024 require root on Unix)
 * Common: 8080 (dev), 80 (HTTP), 443 (HTTPS)
 */
#ifndef CRM_DEFAULT_PORT
#define CRM_DEFAULT_PORT 8080
#endif

/* Maximum simultaneous connections
 * CRITICAL: This directly affects memory usage!
 *
 * Range: 8-256 depending on deployment
 *   Personal: 16-32  (browser opens 6-8 connections per domain)
 *   Server:   64-128 (multiple users)
 *   Large:    256    (high traffic, needs more arena memory)
 *
 * Memory impact: ~200KB per connection with default buffer sizes
 */
#ifndef CRM_MAX_CONNECTIONS
#define CRM_MAX_CONNECTIONS 32
#endif

/* TCP listen backlog - pending connections queue
 * Range: 16-128
 * Higher values help with burst traffic but use kernel memory
 */
#ifndef CRM_LISTEN_BACKLOG
#define CRM_LISTEN_BACKLOG 64
#endif

/* Connection timeouts (milliseconds)
 * Range: 5000-60000 (5-60 seconds)
 * Lower = faster cleanup of dead connections
 * Higher = more tolerance for slow clients
 */
#ifndef CRM_READ_TIMEOUT_MS
#define CRM_READ_TIMEOUT_MS 30000
#endif

#ifndef CRM_WRITE_TIMEOUT_MS
#define CRM_WRITE_TIMEOUT_MS 30000
#endif

/* HTTP Keep-Alive settings
 * Timeout: seconds to keep idle connection open (Range: 5-120)
 * Max requests: close connection after N requests (Range: 10-1000)
 */
#ifndef CRM_KEEPALIVE_TIMEOUT
#define CRM_KEEPALIVE_TIMEOUT 30
#endif

#ifndef CRM_KEEPALIVE_MAX_REQUESTS
#define CRM_KEEPALIVE_MAX_REQUESTS 100
#endif

/*===========================================================================
 * MEMORY CONFIGURATION - CRITICAL FOR SERVER SIZING
 *===========================================================================*/

/* Global arena size - main memory pool for server
 * MUST be larger than: (MAX_CONNECTIONS × ~200KB) + REQUEST_ARENA + 5MB
 *
 * Range by profile:
 *   Personal: 16-32MB   (16-32 connections)
 *   Server:   64-128MB  (64-128 connections)
 *   Large:    256-512MB (256 connections with large buffers)
 *
 * If server fails to start with ALLOC_FAILED, increase this value.
 */
#ifndef CRM_GLOBAL_ARENA_SIZE
#define CRM_GLOBAL_ARENA_SIZE (32 * 1024 * 1024)  /* 32 MB */
#endif

/* Per-request arena - temporary allocations during request handling
 * Reset after each request (no free() calls needed)
 *
 * Range: 256KB-2MB
 *   256KB: Minimal, simple pages
 *   512KB: Typical HTML pages with moderate data
 *   1MB:   Complex pages, large query results
 *   2MB:   Very complex pages, lots of data
 */
#ifndef CRM_REQUEST_ARENA_SIZE
#define CRM_REQUEST_ARENA_SIZE (512 * 1024)  /* 512 KB */
#endif

/* String interning table buckets
 * Range: 1024-16384
 * More buckets = faster lookup, more memory
 * Rule of thumb: 2-4x expected unique strings
 */
#ifndef CRM_STRING_INTERN_BUCKETS
#define CRM_STRING_INTERN_BUCKETS 4096
#endif

/*===========================================================================
 * HTTP BUFFER SIZES - CRITICAL FOR MEMORY USAGE
 *===========================================================================*/

/* Maximum HTTP header size
 * Range: 4KB-16KB
 * 8KB handles large cookies and many headers
 * Increase if you have very large cookies or custom headers
 */
#ifndef CRM_MAX_HEADER_SIZE
#define CRM_MAX_HEADER_SIZE 8192  /* 8 KB */
#endif

/* Maximum number of HTTP headers
 * Range: 32-128
 * Typical requests have 10-20 headers
 */
#ifndef CRM_MAX_HEADERS
#define CRM_MAX_HEADERS 64
#endif

/* Maximum URI length (path + query string)
 * Range: 1KB-8KB
 * 2KB handles most URLs; increase for very long query strings
 */
#ifndef CRM_MAX_URI_LENGTH
#define CRM_MAX_URI_LENGTH 2048
#endif

/* Maximum request body size (POST data, form submissions)
 * CRITICAL: Directly multiplied by MAX_CONNECTIONS for memory!
 *
 * Range by use case:
 *   64KB:  Forms, HTMX fragments, JSON APIs (recommended for personal)
 *   256KB: Small file uploads, larger forms
 *   1MB:   Medium file uploads
 *   10MB:  Large file uploads (requires large arena!)
 *
 * For large file uploads, consider:
 *   - Streaming to disk instead of buffering
 *   - External storage service
 *   - Separate upload endpoint with different limits
 */
#ifndef CRM_MAX_BODY_SIZE
#define CRM_MAX_BODY_SIZE (64 * 1024)  /* 64 KB */
#endif

/* Response buffer size per connection
 * Used for server-rendered HTML responses
 *
 * Range by content:
 *   64KB:  HTMX fragments, simple pages
 *   128KB: Full pages with moderate content (recommended)
 *   256KB: Complex dashboards with lots of data
 *   512KB: Very large pages, reports
 *
 * Memory impact: Multiplied by MAX_CONNECTIONS
 */
#ifndef CRM_RESPONSE_BUF_SIZE
#define CRM_RESPONSE_BUF_SIZE (128 * 1024)  /* 128 KB */
#endif

/* Max file descriptor for O(1) connection lookup
 * Range: 256-4096
 * Should match or exceed system ulimit -n
 * Check with: ulimit -n
 */
#ifndef CRM_MAX_FD
#define CRM_MAX_FD 1024
#endif

/*===========================================================================
 * DATABASE CONFIGURATION
 *===========================================================================*/

/* Default database file path
 * Can be overridden with --db command line flag
 */
#ifndef CRM_DB_PATH
#define CRM_DB_PATH "lifecrm.db"
#endif

/* SQLite busy timeout - wait for locked database
 * Range: 1000-30000 (1-30 seconds)
 * Higher values help with concurrent access
 */
#ifndef CRM_DB_BUSY_TIMEOUT_MS
#define CRM_DB_BUSY_TIMEOUT_MS 5000
#endif

/*===========================================================================
 * DOMAIN LIMITS (NASA Rule 2: Fixed bounds)
 *===========================================================================*/

/* Maximum records per domain
 * These prevent unbounded growth and ensure predictable performance
 */
#ifndef CRM_MAX_CONTACTS
#define CRM_MAX_CONTACTS 100000
#endif

#ifndef CRM_MAX_FEEDS
#define CRM_MAX_FEEDS 1000
#endif

#ifndef CRM_MAX_FEED_ITEMS_PER_FETCH
#define CRM_MAX_FEED_ITEMS_PER_FETCH 100
#endif

#ifndef CRM_MAX_PROJECTS
#define CRM_MAX_PROJECTS 10000
#endif

#ifndef CRM_MAX_TASKS_PER_PROJECT
#define CRM_MAX_TASKS_PER_PROJECT 1000
#endif

/*===========================================================================
 * RSS FETCHER CONFIGURATION
 *===========================================================================*/

/* Timeout for fetching RSS feeds (milliseconds)
 * Range: 5000-30000
 */
#ifndef CRM_FEED_FETCH_TIMEOUT_MS
#define CRM_FEED_FETCH_TIMEOUT_MS 10000
#endif

/* Maximum RSS response size to accept
 * Range: 1MB-10MB
 * Most feeds are < 1MB
 */
#ifndef CRM_FEED_MAX_RESPONSE_SIZE
#define CRM_FEED_MAX_RESPONSE_SIZE (2 * 1024 * 1024)
#endif

/* Default interval between feed fetches (seconds)
 * Range: 300-86400 (5 minutes to 1 day)
 */
#ifndef CRM_FEED_DEFAULT_INTERVAL_SEC
#define CRM_FEED_DEFAULT_INTERVAL_SEC 3600  /* 1 hour */
#endif

#ifndef CRM_FEED_CHECK_INTERVAL_MS
#define CRM_FEED_CHECK_INTERVAL_MS 60000  /* 1 minute */
#endif

#ifndef CRM_FEED_MAX_ITEMS_PER_FEED
#define CRM_FEED_MAX_ITEMS_PER_FEED 500
#endif

#ifndef CRM_FEED_ITEM_MAX_AGE_DAYS
#define CRM_FEED_ITEM_MAX_AGE_DAYS 30
#endif

/*===========================================================================
 * LOGGING CONFIGURATION
 *===========================================================================*/

/* Log verbosity level
 * 0 = ERROR only (production)
 * 1 = WARN and above
 * 2 = INFO and above (default, recommended for development)
 * 3 = DEBUG (verbose, for troubleshooting)
 */
#ifndef CRM_LOG_LEVEL
#define CRM_LOG_LEVEL 2
#endif

/*===========================================================================
 * STATIC FILES
 *===========================================================================*/

/* Directory containing static files (CSS, JS, images)
 * Relative to working directory
 */
#ifndef CRM_STATIC_DIR
#define CRM_STATIC_DIR "static"
#endif

/*===========================================================================
 * RATE LIMITING - DoS PROTECTION
 *===========================================================================*/

/* General rate limit (all endpoints)
 * Tokens refill at this rate per second per client
 * Range: 5-50
 */
#ifndef CRM_RATELIMIT_REQUESTS_PER_SEC
#define CRM_RATELIMIT_REQUESTS_PER_SEC 10
#endif

/* Burst size - maximum requests in quick succession
 * Range: 10-100
 */
#ifndef CRM_RATELIMIT_BURST_SIZE
#define CRM_RATELIMIT_BURST_SIZE 20
#endif

/* Maximum tracked clients (IPs/sessions)
 * Range: 100-10000
 * Memory: ~88 bytes per client
 */
#ifndef CRM_RATELIMIT_MAX_CLIENTS
#define CRM_RATELIMIT_MAX_CLIENTS 1000
#endif

/* Auth-specific rate limiting (stricter to prevent brute force)
 * Max login/register attempts per window
 */
#ifndef CRM_AUTH_RATELIMIT_REQUESTS
#define CRM_AUTH_RATELIMIT_REQUESTS 5
#endif

#ifndef CRM_AUTH_RATELIMIT_WINDOW_S
#define CRM_AUTH_RATELIMIT_WINDOW_S 60  /* 1 minute */
#endif

/*===========================================================================
 * THREADING CONFIGURATION
 *===========================================================================*/

/* Enable multi-threaded request handling
 * 0 = Single-threaded (simpler, recommended for personal use)
 * 1 = Multi-threaded (better for multiple concurrent users)
 */
#ifndef CRM_THREADING_ENABLED
#define CRM_THREADING_ENABLED 1
#endif

/* Number of worker threads (when threading enabled)
 * Range: 2-16
 * Rule of thumb: CPU cores - 1
 */
#ifndef CRM_THREAD_COUNT
#define CRM_THREAD_COUNT 4
#endif

/* Work queue size - pending connections for workers
 * Range: 64-1024
 */
#ifndef CRM_WORK_QUEUE_SIZE
#define CRM_WORK_QUEUE_SIZE 256
#endif

/* Database connection pool size (when threading enabled)
 * Range: 2-16
 * Usually matches THREAD_COUNT
 */
#ifndef CRM_DB_POOL_SIZE
#define CRM_DB_POOL_SIZE 4
#endif

/* Per-worker thread arena size
 * Range: 512KB-4MB
 */
#ifndef CRM_THREAD_ARENA_SIZE
#define CRM_THREAD_ARENA_SIZE (2 * 1024 * 1024)  /* 2 MB */
#endif

/*===========================================================================
 * SSL/TLS CONFIGURATION
 *===========================================================================*/

/* TLS session cache size for session resumption
 * Range: 64-1024
 * Memory: ~256 bytes per session
 */
#ifndef CRM_SSL_SESSION_CACHE_SIZE
#define CRM_SSL_SESSION_CACHE_SIZE 256
#endif

/* Default certificate and key paths
 * Override at runtime or compile time
 */
#ifndef CRM_SSL_CERT_FILE
#define CRM_SSL_CERT_FILE "certs/server.crt"
#endif

#ifndef CRM_SSL_KEY_FILE
#define CRM_SSL_KEY_FILE "certs/server.key"
#endif

/*===========================================================================
 * AUTHENTICATION & SECURITY
 *===========================================================================*/

/* Password hashing buffer sizes (Argon2id via libsodium)
 * These are for the base64-encoded output
 */
#ifndef CRM_PASSWORD_SALT_LEN
#define CRM_PASSWORD_SALT_LEN 32
#endif

#ifndef CRM_PASSWORD_HASH_LEN
#define CRM_PASSWORD_HASH_LEN 64
#endif

/* Database field encryption salt
 * IMPORTANT: Change this in production!
 * Generate with: openssl rand -base64 32
 */
#ifndef CRM_CRYPTO_SALT
#define CRM_CRYPTO_SALT "CHANGE-THIS-IN-PRODUCTION-USE-RANDOM-32-BYTES"
#endif

/* Session timeout - logout after inactivity (milliseconds)
 * Range: 5min-24hr (300000-86400000)
 */
#ifndef CRM_SESSION_TIMEOUT_MS
#define CRM_SESSION_TIMEOUT_MS (30 * 60 * 1000)  /* 30 minutes */
#endif

/* How often to check for expired sessions (seconds)
 * Range: 10-300
 */
#ifndef CRM_SESSION_CLEANUP_INTERVAL_S
#define CRM_SESSION_CLEANUP_INTERVAL_S 60
#endif

#endif /* CRM_CONFIG_H */
