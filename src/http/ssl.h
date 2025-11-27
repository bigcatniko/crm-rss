#ifndef CRM_HTTP_SSL_H
#define CRM_HTTP_SSL_H

/*
 * LifeCRM - SSL/TLS Infrastructure
 *
 * Secure socket layer for HTTPS support.
 * - TLS 1.2+ only for security
 * - Session resumption with fixed-size cache (NASA Rule 3)
 * - All memory pre-allocated at context creation
 * - Thread-safe when CRM_THREADING_ENABLED
 *
 * NASA Rule Compliance:
 * - Rule 2: All loops bounded by constants
 * - Rule 3: No malloc in hot path (session cache pre-allocated)
 * - Rule 4: Functions < 60 lines
 * - Rule 5: High assertion density
 * - Rule 7: Check all OpenSSL return values
 */

#include "core/error.h"
#include <stddef.h>
#include <sys/types.h>

/* Opaque types - internals hidden from users */
typedef struct SSLContext SSLContext;
typedef struct SSLConnection SSLConnection;

/*
 * Create SSL context with certificate and private key.
 *
 * Initializes OpenSSL library, loads certificate chain and private key,
 * sets up session cache, and configures TLS 1.2+ only.
 *
 * @param cert_file Path to PEM-encoded certificate file
 * @param key_file Path to PEM-encoded private key file
 * @param out Output parameter for created context
 * @return CRM_OK on success
 *
 * @pre cert_file != NULL && key_file != NULL && out != NULL
 * @post *out points to initialized SSL context, or NULL on error
 */
CrmError ssl_context_create(const char *cert_file, const char *key_file,
                            SSLContext **out);

/*
 * Destroy SSL context and free resources.
 *
 * @param ctx Context to destroy (NULL-safe)
 */
void ssl_context_destroy(SSLContext *ctx);

/*
 * Wrap existing socket file descriptor with SSL.
 *
 * Creates SSL connection object and associates it with socket.
 * Does NOT perform handshake - call ssl_accept() or ssl_connect().
 *
 * @param ctx Initialized SSL context
 * @param fd File descriptor of connected socket
 * @param out Output parameter for SSL connection
 * @return CRM_OK on success
 *
 * @pre ctx != NULL && fd >= 0 && out != NULL
 * @post *out points to SSL connection, or NULL on error
 */
CrmError ssl_wrap_socket(SSLContext *ctx, int fd, SSLConnection **out);

/*
 * Accept SSL connection (server-side handshake).
 *
 * Performs TLS handshake as server. Blocks until handshake completes
 * or times out.
 *
 * @param conn SSL connection
 * @return CRM_OK on success, CRM_ERR_NETWORK on failure
 *
 * @pre conn != NULL
 */
CrmError ssl_accept(SSLConnection *conn);

/*
 * Connect SSL connection (client-side handshake).
 *
 * Performs TLS handshake as client. Blocks until handshake completes
 * or times out.
 *
 * @param conn SSL connection
 * @return CRM_OK on success, CRM_ERR_NETWORK on failure
 *
 * @pre conn != NULL
 */
CrmError ssl_connect(SSLConnection *conn);

/*
 * Destroy SSL connection and free resources.
 *
 * Performs SSL shutdown handshake if connection is active.
 * Does NOT close underlying socket - caller must close fd.
 *
 * @param conn Connection to destroy (NULL-safe)
 */
void ssl_connection_destroy(SSLConnection *conn);

/*
 * Read data from SSL connection.
 *
 * Reads up to len bytes from SSL connection into buffer.
 * May read less than len bytes. Returns 0 on graceful close.
 *
 * @param conn SSL connection
 * @param buf Buffer to read into
 * @param len Maximum bytes to read
 * @param out_read Output parameter for bytes read (may be 0)
 * @return CRM_OK on success, CRM_ERR_NETWORK on error
 *
 * @pre conn != NULL && buf != NULL && len > 0 && out_read != NULL
 * @post *out_read contains bytes read (0 indicates EOF)
 */
CrmError ssl_read(SSLConnection *conn, void *buf, size_t len,
                  ssize_t *out_read);

/*
 * Write data to SSL connection.
 *
 * Writes up to len bytes to SSL connection from buffer.
 * May write less than len bytes on partial write.
 *
 * @param conn SSL connection
 * @param buf Buffer to write from
 * @param len Number of bytes to write
 * @param out_written Output parameter for bytes written
 * @return CRM_OK on success, CRM_ERR_NETWORK on error
 *
 * @pre conn != NULL && buf != NULL && len > 0 && out_written != NULL
 * @post *out_written contains bytes written
 */
CrmError ssl_write(SSLConnection *conn, const void *buf, size_t len,
                   ssize_t *out_written);

/*
 * Get human-readable error string from OpenSSL error queue.
 *
 * Retrieves last SSL error and formats into provided buffer.
 * Thread-safe if OpenSSL compiled with threading support.
 *
 * @param buf Buffer to write error string
 * @param len Size of buffer
 *
 * @pre buf != NULL && len > 0
 * @post buf contains null-terminated error string
 */
void ssl_get_error_string(char *buf, size_t len);

#endif /* CRM_HTTP_SSL_H */
