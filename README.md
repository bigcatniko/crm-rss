# LifeCRM

Personal Life Management System in C with HTMX. Unifies contacts, work tracking, hobbies, and RSS feeds in one fast, server-rendered application.

## Features

- **Contacts**: People in your life with interaction history, email, phone, notes
- **Work**: Projects and tasks with due dates, status tracking
- **Hobbies**: Activity tracking with time logging and progress notes
- **Feeds**: RSS/Atom reader with read/starred items, automatic fetching

## Build Requirements

- GCC with C11 support
- SQLite3 development libraries
- OpenSSL development libraries
- libsodium development libraries
- pthreads (standard on Unix systems)

```bash
# Ubuntu/Debian
sudo apt-get install build-essential libsqlite3-dev libssl-dev libsodium-dev

# macOS
brew install gcc sqlite openssl libsodium
```

## Build Commands

```bash
make          # Debug build with sanitizers (default)
make release  # Optimized production build
make test     # Build and run test suite
make bench    # Run benchmarks (requires release build)
make clean    # Remove build artifacts
```

## Running

```bash
./lifecrm --port 8080
```

Then visit http://localhost:8080 in your browser.

### Command Line Options

```
-p, --port PORT          Listen port (default: 8080)
-d, --db PATH            Database path (default: lifecrm.db)
-t, --threads N          Worker threads (default: 4)
    --single-threaded    Disable threading (run in single-thread mode)
-h, --help               Show help message
-v, --version            Show version
```

## Configuration

### Environment Variables

```bash
# Optional: Enable database encryption
export LIFECRM_DB_KEY="your-secret-key"
```

### Important: Change Crypto Salt

Before deploying, edit `include/config.h` and change `CRM_CRYPTO_SALT`:

```c
#define CRM_CRYPTO_SALT "your-random-16-byte-string"
```

Generate one with: `openssl rand -base64 32`

## Architecture

### Performance Design

- **NASA Power of Ten Rules Compliance**: Safety-critical software standards for reliability
- **Multi-threaded with Connection Pooling**: Configurable worker threads (default 4) with database connection pooling
- **Arena Allocators**: Zero-allocation request handling with per-request arenas that reset after each request
- **Fixed Upper Bounds**: All loops and allocations have statically verifiable bounds
- **Zero-Copy Parsing**: HTTP parser minimizes memory copies

### Technical Details

- Server-side rendered HTML with HTMX (no JavaScript logic)
- SQLite with WAL mode for concurrent access
- Multi-threaded by default (configurable via --threads or --single-threaded flags)
- Session persistence to database (survives restarts)
- Argon2id password hashing via libsodium
- Database encryption via Argon2id key derivation (when LIFECRM_DB_KEY set)
- CSRF protection on all mutating requests
- Rate limiting for DoS protection

## Security Notes

1. **HTTPS not built-in** - Use nginx/caddy as reverse proxy for TLS in production
2. **Single user focus** - Designed for personal use, not multi-tenant
3. **Change crypto salt** - Edit `CRM_CRYPTO_SALT` in `include/config.h` before deploying
4. **CSRF tokens required** - All POST/PUT/DELETE requests need `_csrf` token from forms

## Development

```bash
make           # Debug build with sanitizers
make test      # Run test suite
make analyze   # Static analysis (cppcheck, scan-build)
make memcheck  # Run with valgrind
make bench     # Run benchmarks
make clean     # Clean build artifacts
```

## License

MIT License - see LICENSE file
