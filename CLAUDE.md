# LifeCRM - Personal Life Management System

## Project Overview
High-performance personal CRM written in C. Unifies contacts, work tracking, hobbies, and RSS feeds in one place. Server-side rendered with HTMX for minimal client complexity.

**Core Domains:**
- **Contacts**: People in your life, interaction history, relationship context
- **Work**: Projects, tasks, deadlines, notes
- **Hobbies**: Activities, progress tracking, resources
- **Feeds**: RSS/Atom reader, saved articles, reading queue

## NASA Power of Ten Rules (MANDATORY)

All code MUST comply with JPL/NASA's rules for safety-critical software:

1. **Simple Control Flow**: No goto, setjmp, longjmp, or recursion. Straightforward loops and conditionals only.

2. **Fixed Loop Bounds**: All loops MUST have a statically verifiable upper bound. Use `for (i = 0; i < MAX_ITEMS; i++)` not `while (condition)` where possible. Document bound reasoning.

3. **No Dynamic Allocation After Init**: Allocate all memory pools, arenas, and buffers at startup. Request handlers use pre-allocated arenas that reset per-request. Zero malloc/free in hot paths.

4. **Short Functions**: Maximum 60 lines per function (fits on one page). Extract helpers aggressively. Single responsibility.

5. **High Assertion Density**: Minimum 2 assertions per function. Assert preconditions, postconditions, and invariants. Use `CRM_ASSERT()` macro.

6. **Minimal Scope**: Declare variables at the smallest scope possible. Prefer local to static, static to global. No global mutable state except explicitly documented singletons.

7. **Check All Returns**: Every non-void function return MUST be checked or explicitly cast to `(void)` with comment explaining why. Use `CRM_CHECK()` macro for propagation.

8. **Minimal Preprocessor**: Only `#include`, `#define` for constants, `#ifdef` for platform/debug conditionals. No macro functions except for logging/assertions. No token pasting.

9. **Restrict Pointers**: Maximum one level of dereference (`p->field` OK, `p->q->field` avoid). No function pointers except for explicit dispatch tables with static analysis coverage.

10. **Compiler Warnings as Errors**: `-Wall -Wextra -Werror -pedantic`. Run static analysis (cppcheck, scan-build) on every commit. Zero warnings policy.

## Performance Architecture

### Memory Hierarchy (Fastest to Slowest)
```
Registers → L1 Cache → L2 Cache → L3 Cache → RAM → SSD → Network
    1ns        4ns        12ns       40ns     100ns   10μs    10ms
```

**Optimize in this order:**
1. **CPU**: Branchless code, SIMD where applicable, cache-friendly access patterns
2. **Memory**: Arena allocators, pool allocators, zero-copy where possible
3. **Disk**: Batch writes, memory-mapped files for reads, WAL for durability
4. **Network**: HTTP keep-alive, response streaming, minimal round trips

### Memory Strategy
```c
// Global arena - allocated once at startup
static Arena g_arena;

// Per-request arena - reset after each request (no free calls)
typedef struct {
    Arena arena;
    // ... request context
} RequestCtx;

// Pool allocator for fixed-size objects
typedef struct {
    void *free_list;
    size_t obj_size;
    size_t capacity;
    uint8_t *storage;
} Pool;
```

### Data Layout
- **Array of Structs (AoS)**: When accessing all fields together
- **Struct of Arrays (SoA)**: When iterating over single field across many objects
- **Interned Strings**: Single copy of repeated strings, reference by ID
- **Packed Structs**: Use `__attribute__((packed))` only when needed for protocol/disk format

## Error Handling

```c
typedef enum {
    CRM_OK = 0,
    CRM_ERR_INVALID_ARG,
    CRM_ERR_NOT_FOUND,
    CRM_ERR_ALREADY_EXISTS,
    CRM_ERR_DB_FAILED,
    CRM_ERR_ALLOC_FAILED,
    CRM_ERR_IO_FAILED,
    CRM_ERR_PARSE_FAILED,
    CRM_ERR_NETWORK,
    CRM_ERR_TIMEOUT,
    CRM_ERR_OVERFLOW,
    CRM_ERR_BUFFER_TOO_SMALL,
    CRM_ERR_INTERNAL,
    CRM_ERR_SHUTDOWN,       // Thread/queue shutdown in progress
    CRM_ERR_POOL_EXHAUSTED, // Connection/resource pool exhausted
    CRM_ERR_CRYPTO,         // Cryptographic operation failed
    CRM_ERR_AUTH_FAILED,    // Authentication failed
} CrmError;

// Propagate errors up the call stack
#define CRM_CHECK(expr) do { \
    CrmError _crm_err = (expr); \
    if (_crm_err != CRM_OK) { \
        fprintf(stderr, "[ERROR] %s:%d: %s returned %s\n", \
                __FILE__, __LINE__, #expr, crm_error_str(_crm_err)); \
        return _crm_err; \
    } \
} while(0)

// Assert invariants (disabled in release with NDEBUG)
#ifdef NDEBUG
#define CRM_ASSERT(cond) ((void)0)
#else
#define CRM_ASSERT(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FATAL] %s:%d: assertion failed: %s\n", \
                __FILE__, __LINE__, #cond); \
        abort(); \
    } \
} while(0)
#endif
```

## Code Style

### Naming Conventions
- Functions: `module_verb_noun()` → `contact_create()`, `feed_fetch_items()`
- Types: `PascalCase` → `Contact`, `FeedItem`, `RequestCtx`
- Constants: `CRM_UPPER_SNAKE` → `CRM_MAX_CONTACTS`, `CRM_DEFAULT_PORT`
- Variables: `snake_case` → `item_count`, `next_ptr`
- Files: `snake_case.c/h` → `contact.c`, `feed_parser.c`

### Function Signatures
```c
// Output via pointer parameters, error returned
CrmError contact_find_by_id(
    const Database *db,      // [in] non-null
    uint64_t contact_id,     // [in] must be valid ID
    Contact *out_contact     // [out] populated on success
);
```

### Documentation
```c
/**
 * Brief one-line description.
 *
 * Longer description if needed.
 *
 * @param db Database handle (non-null, caller-owned)
 * @param id Contact ID to look up
 * @param out Result contact (populated on CRM_OK)
 * @return CRM_OK on success, CRM_ERR_NOT_FOUND if no match
 *
 * @pre db != NULL && out != NULL
 * @post on CRM_OK: out contains valid contact data
 */
```

## File Structure

```
src/
├── main.c                  # Entry point, server lifecycle
├── core/
│   ├── arena.c/h           # Arena allocator
│   ├── pool.c/h            # Pool allocator
│   ├── error.c/h           # Error handling utilities
│   ├── scheduler.c         # Background task scheduler
│   ├── session.c           # Session management
│   ├── thread.c/h          # Thread pool implementation
│   └── timeout_heap.c/h    # Timeout heap for connections
├── http/
│   ├── server.c/h          # TCP server, connection handling
│   ├── parser.c/h          # HTTP request parser (zero-copy)
│   ├── router.c/h          # URL routing to handlers
│   ├── response.c/h        # Response builder, streaming
│   ├── ratelimit.c/h       # Rate limiting for DoS protection
│   ├── ssl.c/h             # SSL/TLS support
│   └── http_client.c       # HTTP client for feed fetching
├── db/
│   ├── sqlite.c/h          # SQLite wrapper, prepared statements
│   ├── migrations.c/h      # Schema versioning
│   ├── pool.c/h            # Database connection pool
│   └── crypto.c/h          # Field-level encryption
├── domain/
│   └── feed.h              # Feed domain types
├── feeds/
│   ├── feed_scheduler.c    # Feed refresh scheduler
│   └── rss_parser.c        # RSS/Atom parser
├── auth/
│   ├── middleware.c/h      # Authentication middleware
│   └── password.c/h        # Password hashing (Argon2id)
├── handlers/
│   ├── dashboard.c/h       # Main dashboard handler
│   ├── contacts.c/h        # Contact pages/fragments
│   ├── work.c/h            # Work pages/fragments
│   ├── hobbies.c/h         # Hobby pages/fragments
│   ├── feeds.c/h           # Feed pages/fragments
│   ├── auth.c/h            # Authentication handlers
│   ├── static.c/h          # Static file serving
│   └── health.c/h          # Health check endpoint
├── render/
│   ├── html.c/h            # HTML generation utilities
│   ├── escape.c/h          # HTML/URL escaping
│   └── sanitize.c          # HTML sanitization
└── util/
    ├── log.c/h             # Structured logging
    ├── string.c/h          # String utilities
    └── hash.c/h            # Hash functions (FNV-1a, etc.)

static/
├── htmx.min.js             # HTMX (only JS dependency)
├── app.js                  # Minimal client-side JS
├── style.css               # Minimal CSS
└── favicon.ico

sql/
├── schema.sql              # Initial schema
└── migrations/             # Numbered migration files

include/
├── config.h                # Compile-time configuration
├── core/                   # Core module headers
├── feeds/                  # Feed module headers
├── http/                   # HTTP module headers
└── render/                 # Render module headers

tests/
├── test_main.c             # Test runner
├── test_feed_scheduler.c   # Feed scheduler tests
└── test_ratelimit.c        # Rate limiting tests
```

## Frontend Architecture (HTMX)

### Principles
- **Zero JavaScript Logic**: All state and logic on server
- **HTML Fragments**: Endpoints return partial HTML, not JSON
- **Progressive Enhancement**: Works without JS (form fallbacks)
- **Minimal CSS**: System fonts, native form elements, CSS grid/flexbox only

### HTMX Patterns
```html
<!-- List with inline edit -->
<div id="contact-list">
  <div class="contact" hx-get="/contacts/1/edit" hx-swap="outerHTML">
    John Doe
  </div>
</div>

<!-- Form submission -->
<form hx-post="/contacts" hx-target="#contact-list" hx-swap="beforeend">
  <input name="name" required>
  <button type="submit">Add</button>
</form>

<!-- Infinite scroll -->
<div hx-get="/feeds?page=2" hx-trigger="revealed" hx-swap="afterend">
  Loading more...
</div>
```

### Response Patterns
- `GET /contacts` → Full page with layout
- `GET /contacts` (HX-Request header) → Just the contact list fragment
- `POST /contacts` → Returns new contact HTML fragment
- `DELETE /contacts/1` → Returns empty (HTMX removes element)

## Database Schema (SQLite)

```sql
-- Core tables
CREATE TABLE contacts (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL,
    email TEXT,
    phone TEXT,
    company TEXT,
    role TEXT,
    notes TEXT,
    created_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now')),
    updated_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now'))
);

CREATE TABLE interactions (
    id INTEGER PRIMARY KEY,
    contact_id INTEGER NOT NULL REFERENCES contacts(id) ON DELETE CASCADE,
    type TEXT NOT NULL CHECK (type IN ('call', 'email', 'meeting', 'message', 'note')),
    subject TEXT,
    content TEXT,
    occurred_at INTEGER NOT NULL,
    created_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now'))
);

CREATE TABLE contact_tags (
    contact_id INTEGER NOT NULL REFERENCES contacts(id) ON DELETE CASCADE,
    tag TEXT NOT NULL,
    PRIMARY KEY (contact_id, tag)
);

CREATE TABLE projects (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL,
    description TEXT,
    status TEXT NOT NULL DEFAULT 'active' CHECK (status IN ('active', 'paused', 'completed', 'archived')),
    priority INTEGER NOT NULL DEFAULT 0,
    due_at INTEGER,
    created_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now')),
    updated_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now'))
);

CREATE TABLE tasks (
    id INTEGER PRIMARY KEY,
    project_id INTEGER REFERENCES projects(id) ON DELETE CASCADE,
    title TEXT NOT NULL,
    description TEXT,
    done INTEGER NOT NULL DEFAULT 0,
    priority INTEGER NOT NULL DEFAULT 0,
    due_at INTEGER,
    completed_at INTEGER,
    created_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now'))
);

CREATE TABLE hobbies (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL,
    category TEXT,
    description TEXT,
    goal_minutes_weekly INTEGER,
    created_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now'))
);

CREATE TABLE hobby_logs (
    id INTEGER PRIMARY KEY,
    hobby_id INTEGER NOT NULL REFERENCES hobbies(id) ON DELETE CASCADE,
    duration_minutes INTEGER NOT NULL,
    notes TEXT,
    logged_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now'))
);

CREATE TABLE feeds (
    id INTEGER PRIMARY KEY,
    url TEXT NOT NULL UNIQUE,
    title TEXT,
    site_url TEXT,
    description TEXT,
    last_fetched_at INTEGER,
    last_error TEXT,
    fetch_interval_seconds INTEGER NOT NULL DEFAULT 3600,
    created_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now'))
);

CREATE TABLE feed_items (
    id INTEGER PRIMARY KEY,
    feed_id INTEGER NOT NULL REFERENCES feeds(id) ON DELETE CASCADE,
    guid TEXT NOT NULL,
    title TEXT,
    link TEXT,
    author TEXT,
    content TEXT,
    summary TEXT,
    published_at INTEGER,
    read INTEGER NOT NULL DEFAULT 0,
    starred INTEGER NOT NULL DEFAULT 0,
    fetched_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now')),
    UNIQUE(feed_id, guid)
);

CREATE TABLE feed_categories (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL UNIQUE
);

CREATE TABLE feed_category_members (
    feed_id INTEGER NOT NULL REFERENCES feeds(id) ON DELETE CASCADE,
    category_id INTEGER NOT NULL REFERENCES feed_categories(id) ON DELETE CASCADE,
    PRIMARY KEY (feed_id, category_id)
);

CREATE TABLE reading_list (
    id INTEGER PRIMARY KEY,
    feed_item_id INTEGER REFERENCES feed_items(id) ON DELETE SET NULL,
    url TEXT NOT NULL,
    title TEXT,
    notes TEXT,
    read INTEGER NOT NULL DEFAULT 0,
    added_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now')),
    read_at INTEGER
);

-- Indexes for common queries
CREATE INDEX idx_contacts_name ON contacts(name);
CREATE INDEX idx_contacts_email ON contacts(email) WHERE email IS NOT NULL;
CREATE INDEX idx_interactions_contact ON interactions(contact_id);
CREATE INDEX idx_interactions_date ON interactions(occurred_at DESC);
CREATE INDEX idx_contact_tags_tag ON contact_tags(tag);
CREATE INDEX idx_projects_status ON projects(status);
CREATE INDEX idx_projects_due ON projects(due_at) WHERE status = 'active';
CREATE INDEX idx_tasks_project ON tasks(project_id);
CREATE INDEX idx_tasks_pending ON tasks(due_at) WHERE done = 0;
CREATE INDEX idx_hobbies_category ON hobbies(category);
CREATE INDEX idx_hobby_logs_hobby ON hobby_logs(hobby_id);
CREATE INDEX idx_hobby_logs_date ON hobby_logs(logged_at DESC);
CREATE INDEX idx_feeds_next_fetch ON feeds(last_fetched_at);
CREATE INDEX idx_feed_items_feed ON feed_items(feed_id, published_at DESC);
CREATE INDEX idx_feed_items_unread ON feed_items(read, published_at DESC) WHERE read = 0;
CREATE INDEX idx_feed_items_starred ON feed_items(starred, published_at DESC) WHERE starred = 1;
CREATE INDEX idx_feed_items_cleanup ON feed_items(starred, fetched_at) WHERE starred = 0;
CREATE INDEX idx_reading_list_unread ON reading_list(read, added_at DESC) WHERE read = 0;
```

## Build System

```makefile
CC = gcc
CFLAGS = -std=c11 -Wall -Wextra -Werror -pedantic -Wshadow -Wstrict-prototypes \
         -Wmissing-prototypes -Wconversion -Wno-sign-conversion \
         -I include -I src
LDFLAGS = -lsqlite3 -lpthread -lssl -lcrypto -lsodium

# Debug build (default)
DEBUG_FLAGS = -g -O0 -DDEBUG -fsanitize=address,undefined -fno-omit-frame-pointer

# Release build
RELEASE_FLAGS = -O3 -DNDEBUG -march=native -flto -ffunction-sections -fdata-sections
RELEASE_LDFLAGS = -Wl,--gc-sections

# Static analysis
analyze:
	cppcheck --enable=all --error-exitcode=1 \
		--suppress=missingIncludeSystem \
		--inline-suppr \
		-I include -I src \
		src/
	scan-build --status-bugs make clean all
```

## Build Commands
```bash
make              # Debug build with sanitizers (default)
make debug        # Explicit debug build
make release      # Optimized production build
make threaded     # Multi-threaded debug build
make threaded-release  # Multi-threaded optimized build
make test         # Build and run tests
make analyze      # Static analysis (cppcheck, scan-build)
make memcheck     # Run with valgrind
make clean        # Remove build artifacts
make install      # Install to /usr/local/bin (or PREFIX)
```

## Performance Checklist

### Pre-Commit
- [ ] No heap allocation in request hot path
- [ ] All loops have explicit bounds
- [ ] Assertions cover preconditions/postconditions
- [ ] No compiler warnings
- [ ] Static analysis passes

### Pre-Release
- [ ] Valgrind clean (no leaks, no errors)
- [ ] Benchmarks show no regression
- [ ] Load testing passes (wrk/ab)
- [ ] Fuzz testing on parsers (HTTP, RSS)
- [ ] All error paths tested

## Development Workflow

1. **Write tests first** for new functionality
2. **Implement** with assertions documenting assumptions
3. **Run sanitizers** (ASan, UBSan) on every test run
4. **Profile** before optimizing - measure, don't guess
5. **Document** ownership, lifetimes, and error conditions
