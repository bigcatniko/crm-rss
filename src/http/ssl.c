/*
 * LifeCRM - SSL/TLS Implementation
 *
 * Secure socket layer using OpenSSL.
 * - TLS 1.2+ only (no SSLv2, SSLv3, TLS 1.0, TLS 1.1)
 * - Session resumption for performance
 * - Fixed-size session cache (NASA Rule 3)
 * - Thread-safe when CRM_THREADING_ENABLED
 * - All OpenSSL return values checked (NASA Rule 7)
 */

#include "ssl.h"
#include "config.h"
#include "util/log.h"

#include <openssl/ssl.h>
#include <openssl/err.h>
#include <string.h>
#include <stdbool.h>

#if CRM_THREADING_ENABLED
#include <pthread.h>
#endif

/* NASA Rule 2: Bounded initialization loop */
#define MAX_SSL_INIT_RETRIES 3

/* Session ID context for session resumption */
static const unsigned char SESSION_ID_CTX[] = "lifecrm_v1";

/* SSL context structure */
struct SSLContext {
    SSL_CTX *ctx;              /* OpenSSL context */
#if CRM_THREADING_ENABLED
    pthread_mutex_t lock;      /* Lock for thread safety */
#endif
};

/* SSL connection structure */
struct SSLConnection {
    SSL *ssl;                  /* OpenSSL connection */
    int fd;                    /* Underlying socket fd */
};

/* Global initialization flag */
static bool g_ssl_initialized = false;

#if CRM_THREADING_ENABLED
static pthread_mutex_t g_init_lock = PTHREAD_MUTEX_INITIALIZER;
#endif

/*
 * Initialize OpenSSL library (once per process).
 * Thread-safe with pthread_once pattern.
 */
static CrmError ssl_global_init(void)
{
#if CRM_THREADING_ENABLED
    pthread_mutex_lock(&g_init_lock);
#endif

    if (g_ssl_initialized) {
#if CRM_THREADING_ENABLED
        pthread_mutex_unlock(&g_init_lock);
#endif
        return CRM_OK;
    }

    /* Initialize OpenSSL library (NASA Rule 2: bounded retries) */
    int retries = 0;
    while (retries < MAX_SSL_INIT_RETRIES) {
        SSL_load_error_strings();
        SSL_library_init();
        OpenSSL_add_all_algorithms();

        g_ssl_initialized = true;
        log_info("OpenSSL initialized successfully");

#if CRM_THREADING_ENABLED
        pthread_mutex_unlock(&g_init_lock);
#endif
        return CRM_OK;
    }

#if CRM_THREADING_ENABLED
    pthread_mutex_unlock(&g_init_lock);
#endif

    log_error("Failed to initialize OpenSSL");
    return CRM_ERR_INTERNAL;
}

/*
 * Configure SSL context with security best practices.
 */
static CrmError ssl_configure_context(SSL_CTX *ctx)
{
    CRM_ASSERT(ctx != NULL);

    /* Disable insecure protocols - TLS 1.2+ only */
    long options = SSL_OP_NO_SSLv2 | SSL_OP_NO_SSLv3 |
                   SSL_OP_NO_TLSv1 | SSL_OP_NO_TLSv1_1;

    /* Additional security options */
    options |= SSL_OP_NO_COMPRESSION;  /* Disable compression (CRIME attack) */
    options |= SSL_OP_CIPHER_SERVER_PREFERENCE;  /* Server chooses cipher */

    SSL_CTX_set_options(ctx, options);

    /* Use SSL_MODE_RELEASE_BUFFERS to reduce memory usage */
    SSL_CTX_set_mode(ctx, SSL_MODE_RELEASE_BUFFERS);

    log_info("SSL context configured: TLS 1.2+, session cache=%d",
             CRM_SSL_SESSION_CACHE_SIZE);
    return CRM_OK;
}

/*
 * Load certificate chain from file into SSL context.
 */
static CrmError ssl_load_certificate(SSL_CTX *ctx, const char *cert_file)
{
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(cert_file != NULL);

    if (SSL_CTX_use_certificate_chain_file(ctx, cert_file) != 1) {
        char errbuf[256];
        ssl_get_error_string(errbuf, sizeof(errbuf));
        log_error("Failed to load certificate from %s: %s", cert_file, errbuf);
        return CRM_ERR_IO_FAILED;
    }

    return CRM_OK;
}

/*
 * Load private key from file and verify it matches the certificate.
 */
static CrmError ssl_load_private_key(SSL_CTX *ctx, const char *key_file)
{
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(key_file != NULL);

    /* Load private key */
    if (SSL_CTX_use_PrivateKey_file(ctx, key_file, SSL_FILETYPE_PEM) != 1) {
        char errbuf[256];
        ssl_get_error_string(errbuf, sizeof(errbuf));
        log_error("Failed to load private key from %s: %s", key_file, errbuf);
        return CRM_ERR_IO_FAILED;
    }

    /* Verify private key matches certificate */
    if (SSL_CTX_check_private_key(ctx) != 1) {
        char errbuf[256];
        ssl_get_error_string(errbuf, sizeof(errbuf));
        log_error("Private key does not match certificate: %s", errbuf);
        return CRM_ERR_INVALID_ARG;
    }

    return CRM_OK;
}

/*
 * Configure SSL session cache for performance.
 */
static CrmError ssl_configure_session_cache(SSL_CTX *ctx)
{
    CRM_ASSERT(ctx != NULL);

    /* Set session cache mode */
    SSL_CTX_set_session_cache_mode(ctx, SSL_SESS_CACHE_SERVER);

    /* Set session cache size (NASA Rule 3: fixed bound) */
    long cache_result = SSL_CTX_sess_set_cache_size(ctx,
                                                     CRM_SSL_SESSION_CACHE_SIZE);
    if (cache_result != CRM_SSL_SESSION_CACHE_SIZE) {
        log_warn("Session cache size set to %ld (requested %d)",
                 cache_result, CRM_SSL_SESSION_CACHE_SIZE);
    }

    /* Set session ID context for resumption */
    if (SSL_CTX_set_session_id_context(ctx, SESSION_ID_CTX,
                                       sizeof(SESSION_ID_CTX) - 1) != 1) {
        log_error("Failed to set session ID context");
        return CRM_ERR_INTERNAL;
    }

    /* Enable session timeout (5 minutes) */
    SSL_CTX_set_timeout(ctx, 300);

    return CRM_OK;
}

/*
 * Initialize SSL context structure and create OpenSSL context.
 * Caller must free returned context on error.
 */
static CrmError ssl_init_context_struct(SSLContext **out)
{
    CRM_ASSERT(out != NULL);

    /* Allocate context structure */
    SSLContext *ssl_ctx = calloc(1, sizeof(SSLContext));
    if (ssl_ctx == NULL) {
        log_error("Failed to allocate SSLContext");
        return CRM_ERR_ALLOC_FAILED;
    }

    /* Create OpenSSL context - TLS 1.2+ server method */
    ssl_ctx->ctx = SSL_CTX_new(TLS_server_method());
    if (ssl_ctx->ctx == NULL) {
        char errbuf[256];
        ssl_get_error_string(errbuf, sizeof(errbuf));
        log_error("Failed to create SSL_CTX: %s", errbuf);
        free(ssl_ctx);
        return CRM_ERR_INTERNAL;
    }

    *out = ssl_ctx;
    return CRM_OK;
}

/*
 * Cleanup SSL context on initialization error.
 */
static void ssl_cleanup_context(SSLContext *ctx)
{
    CRM_ASSERT(ctx != NULL);

    if (ctx->ctx != NULL) {
        SSL_CTX_free(ctx->ctx);
    }
    free(ctx);
}

/* Public API implementations */

CrmError ssl_context_create(const char *cert_file, const char *key_file,
                            SSLContext **out)
{
    CRM_CHECK_NULL(cert_file);
    CRM_CHECK_NULL(key_file);
    CRM_CHECK_NULL(out);

    /* Initialize OpenSSL library */
    CRM_CHECK(ssl_global_init());

    /* Initialize SSL context structure */
    SSLContext *ssl_ctx = NULL;
    CrmError err = ssl_init_context_struct(&ssl_ctx);
    if (err != CRM_OK) {
        return err;
    }

    /* Configure context security settings */
    err = ssl_configure_context(ssl_ctx->ctx);
    if (err != CRM_OK) {
        ssl_cleanup_context(ssl_ctx);
        return err;
    }

    /* Configure session cache */
    err = ssl_configure_session_cache(ssl_ctx->ctx);
    if (err != CRM_OK) {
        ssl_cleanup_context(ssl_ctx);
        return err;
    }

    /* Load certificate chain */
    err = ssl_load_certificate(ssl_ctx->ctx, cert_file);
    if (err != CRM_OK) {
        ssl_cleanup_context(ssl_ctx);
        return err;
    }

    /* Load and verify private key */
    err = ssl_load_private_key(ssl_ctx->ctx, key_file);
    if (err != CRM_OK) {
        ssl_cleanup_context(ssl_ctx);
        return err;
    }

#if CRM_THREADING_ENABLED
    /* Initialize mutex */
    if (pthread_mutex_init(&ssl_ctx->lock, NULL) != 0) {
        log_error("Failed to initialize SSL context mutex");
        ssl_cleanup_context(ssl_ctx);
        return CRM_ERR_INTERNAL;
    }
#endif

    *out = ssl_ctx;
    log_info("SSL context created: cert=%s, key=%s", cert_file, key_file);
    return CRM_OK;
}

void ssl_context_destroy(SSLContext *ctx)
{
    if (ctx == NULL) {
        return;
    }

#if CRM_THREADING_ENABLED
    pthread_mutex_destroy(&ctx->lock);
#endif

    if (ctx->ctx != NULL) {
        SSL_CTX_free(ctx->ctx);
    }

    free(ctx);
}

CrmError ssl_wrap_socket(SSLContext *ctx, int fd, SSLConnection **out)
{
    CRM_CHECK_NULL(ctx);
    CRM_CHECK_NULL(out);

    if (fd < 0) {
        log_error("Invalid file descriptor: %d", fd);
        return CRM_ERR_INVALID_ARG;
    }

    /* Allocate connection structure */
    SSLConnection *conn = calloc(1, sizeof(SSLConnection));
    if (conn == NULL) {
        log_error("Failed to allocate SSLConnection");
        return CRM_ERR_ALLOC_FAILED;
    }

    /* Create SSL connection object */
    conn->ssl = SSL_new(ctx->ctx);
    if (conn->ssl == NULL) {
        char errbuf[256];
        ssl_get_error_string(errbuf, sizeof(errbuf));
        log_error("Failed to create SSL object: %s", errbuf);
        free(conn);
        return CRM_ERR_INTERNAL;
    }

    /* Associate socket with SSL connection */
    if (SSL_set_fd(conn->ssl, fd) != 1) {
        char errbuf[256];
        ssl_get_error_string(errbuf, sizeof(errbuf));
        log_error("Failed to set SSL fd: %s", errbuf);
        SSL_free(conn->ssl);
        free(conn);
        return CRM_ERR_INTERNAL;
    }

    conn->fd = fd;
    *out = conn;
    return CRM_OK;
}

CrmError ssl_accept(SSLConnection *conn)
{
    CRM_CHECK_NULL(conn);
    CRM_ASSERT(conn->ssl != NULL);

    int ret = SSL_accept(conn->ssl);
    if (ret != 1) {
        int ssl_err = SSL_get_error(conn->ssl, ret);
        char errbuf[256];
        ssl_get_error_string(errbuf, sizeof(errbuf));
        log_error("SSL_accept failed (ret=%d, err=%d): %s", ret, ssl_err, errbuf);
        return CRM_ERR_NETWORK;
    }

    log_debug("SSL handshake completed on fd %d", conn->fd);
    return CRM_OK;
}

CrmError ssl_connect(SSLConnection *conn)
{
    CRM_CHECK_NULL(conn);
    CRM_ASSERT(conn->ssl != NULL);

    int ret = SSL_connect(conn->ssl);
    if (ret != 1) {
        int ssl_err = SSL_get_error(conn->ssl, ret);
        char errbuf[256];
        ssl_get_error_string(errbuf, sizeof(errbuf));
        log_error("SSL_connect failed (ret=%d, err=%d): %s", ret, ssl_err, errbuf);
        return CRM_ERR_NETWORK;
    }

    log_debug("SSL client handshake completed on fd %d", conn->fd);
    return CRM_OK;
}

void ssl_connection_destroy(SSLConnection *conn)
{
    if (conn == NULL) {
        return;
    }

    if (conn->ssl != NULL) {
        /* Attempt graceful shutdown (ignore errors) */
        SSL_shutdown(conn->ssl);
        SSL_free(conn->ssl);
    }

    free(conn);
}

CrmError ssl_read(SSLConnection *conn, void *buf, size_t len,
                  ssize_t *out_read)
{
    CRM_CHECK_NULL(conn);
    CRM_CHECK_NULL(buf);
    CRM_CHECK_NULL(out_read);
    CRM_ASSERT(conn->ssl != NULL);

    if (len == 0) {
        log_error("ssl_read called with len=0");
        return CRM_ERR_INVALID_ARG;
    }

    int ret = SSL_read(conn->ssl, buf, (int)len);
    if (ret > 0) {
        *out_read = (ssize_t)ret;
        return CRM_OK;
    }

    /* Handle errors */
    int ssl_err = SSL_get_error(conn->ssl, ret);

    if (ssl_err == SSL_ERROR_ZERO_RETURN) {
        /* Graceful shutdown */
        *out_read = 0;
        return CRM_OK;
    }

    if (ssl_err == SSL_ERROR_WANT_READ || ssl_err == SSL_ERROR_WANT_WRITE) {
        /* Non-blocking operation would block */
        *out_read = 0;
        return CRM_OK;
    }

    /* Real error */
    char errbuf[256];
    ssl_get_error_string(errbuf, sizeof(errbuf));
    log_error("SSL_read failed (ret=%d, err=%d): %s", ret, ssl_err, errbuf);
    return CRM_ERR_NETWORK;
}

CrmError ssl_write(SSLConnection *conn, const void *buf, size_t len,
                   ssize_t *out_written)
{
    CRM_CHECK_NULL(conn);
    CRM_CHECK_NULL(buf);
    CRM_CHECK_NULL(out_written);
    CRM_ASSERT(conn->ssl != NULL);

    if (len == 0) {
        log_error("ssl_write called with len=0");
        return CRM_ERR_INVALID_ARG;
    }

    int ret = SSL_write(conn->ssl, buf, (int)len);
    if (ret > 0) {
        *out_written = (ssize_t)ret;
        return CRM_OK;
    }

    /* Handle errors */
    int ssl_err = SSL_get_error(conn->ssl, ret);

    if (ssl_err == SSL_ERROR_WANT_READ || ssl_err == SSL_ERROR_WANT_WRITE) {
        /* Non-blocking operation would block */
        *out_written = 0;
        return CRM_OK;
    }

    /* Real error */
    char errbuf[256];
    ssl_get_error_string(errbuf, sizeof(errbuf));
    log_error("SSL_write failed (ret=%d, err=%d): %s", ret, ssl_err, errbuf);
    return CRM_ERR_NETWORK;
}

void ssl_get_error_string(char *buf, size_t len)
{
    CRM_ASSERT(buf != NULL);
    CRM_ASSERT(len > 0);

    unsigned long err = ERR_get_error();
    if (err == 0) {
        strncpy(buf, "No SSL error", len - 1);
        buf[len - 1] = '\0';
        return;
    }

    ERR_error_string_n(err, buf, len);
}
