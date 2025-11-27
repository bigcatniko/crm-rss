/*
 * LifeCRM - SSL/TLS Usage Example
 *
 * Demonstrates how to integrate SSL/TLS into the HTTP server.
 * Shows both server-side and client-side SSL usage.
 */

#include "http/ssl.h"
#include "util/log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/* Example 1: Simple HTTPS server */
__attribute__((unused))
static void example_https_server(void)
{
    printf("\n=== Example 1: HTTPS Server ===\n\n");

    /* Step 1: Create SSL context with certificate and key */
    printf("1. Creating SSL context...\n");
    SSLContext *ssl_ctx = NULL;
    CrmError err = ssl_context_create("certs/server.crt",
                                      "certs/server.key",
                                      &ssl_ctx);
    if (err != CRM_OK) {
        printf("   ERROR: Failed to create SSL context: %d\n", err);
        printf("   (Make sure certs/server.crt and certs/server.key exist)\n");
        return;
    }
    printf("   Success: SSL context created with TLS 1.2+ support\n");

    /* Step 2: Create listening socket (standard TCP socket) */
    printf("\n2. Creating listening socket...\n");
    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        printf("   ERROR: Failed to create socket\n");
        ssl_context_destroy(ssl_ctx);
        return;
    }

    /* Set socket options */
    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    /* Bind to port 8443 (HTTPS) */
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(8443);

    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        printf("   ERROR: Failed to bind to port 8443\n");
        close(listen_fd);
        ssl_context_destroy(ssl_ctx);
        return;
    }

    if (listen(listen_fd, 128) < 0) {
        printf("   ERROR: Failed to listen\n");
        close(listen_fd);
        ssl_context_destroy(ssl_ctx);
        return;
    }
    printf("   Success: Listening on https://0.0.0.0:8443\n");

    /* Step 3: Accept connection and wrap with SSL */
    printf("\n3. Accepting connections (press Ctrl+C to exit)...\n");
    printf("   (Try: curl -k https://localhost:8443/)\n\n");

    struct sockaddr_in client_addr;
    socklen_t client_len = sizeof(client_addr);
    int client_fd = accept(listen_fd, (struct sockaddr *)&client_addr,
                           &client_len);
    if (client_fd < 0) {
        printf("   ERROR: Failed to accept connection\n");
        close(listen_fd);
        ssl_context_destroy(ssl_ctx);
        return;
    }

    char client_ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, sizeof(client_ip));
    printf("   Accepted connection from %s:%d\n", client_ip,
           ntohs(client_addr.sin_port));

    /* Step 4: Wrap socket with SSL */
    printf("\n4. Performing SSL handshake...\n");
    SSLConnection *ssl_conn = NULL;
    err = ssl_wrap_socket(ssl_ctx, client_fd, &ssl_conn);
    if (err != CRM_OK) {
        printf("   ERROR: Failed to wrap socket: %d\n", err);
        close(client_fd);
        close(listen_fd);
        ssl_context_destroy(ssl_ctx);
        return;
    }

    /* Perform TLS handshake */
    err = ssl_accept(ssl_conn);
    if (err != CRM_OK) {
        printf("   ERROR: SSL handshake failed: %d\n", err);
        ssl_connection_destroy(ssl_conn);
        close(client_fd);
        close(listen_fd);
        ssl_context_destroy(ssl_ctx);
        return;
    }
    printf("   Success: TLS handshake completed\n");

    /* Step 5: Read request over SSL */
    printf("\n5. Reading HTTPS request...\n");
    char request_buf[4096];
    ssize_t n_read = 0;
    err = ssl_read(ssl_conn, request_buf, sizeof(request_buf) - 1, &n_read);
    if (err != CRM_OK || n_read <= 0) {
        printf("   ERROR: Failed to read request: %d\n", err);
    } else {
        request_buf[n_read] = '\0';
        printf("   Received %zd bytes:\n", n_read);
        printf("   %.*s\n", (int)(n_read > 100 ? 100 : n_read), request_buf);
    }

    /* Step 6: Send response over SSL */
    printf("\n6. Sending HTTPS response...\n");
    const char *response =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/html\r\n"
        "Connection: close\r\n"
        "\r\n"
        "<html><body><h1>Secure LifeCRM</h1>"
        "<p>This response was sent over TLS 1.2+!</p>"
        "</body></html>\r\n";

    ssize_t n_written = 0;
    err = ssl_write(ssl_conn, response, strlen(response), &n_written);
    if (err != CRM_OK) {
        printf("   ERROR: Failed to write response: %d\n", err);
    } else {
        printf("   Success: Sent %zd bytes\n", n_written);
    }

    /* Cleanup */
    printf("\n7. Cleaning up...\n");
    ssl_connection_destroy(ssl_conn);
    close(client_fd);
    close(listen_fd);
    ssl_context_destroy(ssl_ctx);
    printf("   Done\n");
}

/* Example 2: Integration pattern for existing HTTP server */
static void example_integration_pattern(void)
{
    printf("\n\n=== Example 2: Server Integration Pattern ===\n\n");

    printf("Typical integration into existing HTTP server:\n\n");

    printf("/* Global SSL context (created at startup) */\n");
    printf("SSLContext *g_ssl_context = NULL;\n\n");

    printf("/* Server initialization */\n");
    printf("CrmError server_init(const char *cert, const char *key) {\n");
    printf("    /* Create SSL context once at startup */\n");
    printf("    CRM_CHECK(ssl_context_create(cert, key, &g_ssl_context));\n");
    printf("    \n");
    printf("    /* ... rest of server init ...\n");
    printf("    return CRM_OK;\n");
    printf("}\n\n");

    printf("/* Handle new connection */\n");
    printf("CrmError handle_connection(int client_fd, bool use_ssl) {\n");
    printf("    SSLConnection *ssl_conn = NULL;\n");
    printf("    \n");
    printf("    if (use_ssl) {\n");
    printf("        /* Wrap socket with SSL */\n");
    printf("        CRM_CHECK(ssl_wrap_socket(g_ssl_context, client_fd, &ssl_conn));\n");
    printf("        \n");
    printf("        /* Perform handshake */\n");
    printf("        CRM_CHECK(ssl_accept(ssl_conn));\n");
    printf("    }\n");
    printf("    \n");
    printf("    /* Read request (abstracted for HTTP/HTTPS) */\n");
    printf("    char buf[8192];\n");
    printf("    ssize_t n;\n");
    printf("    \n");
    printf("    if (use_ssl) {\n");
    printf("        CRM_CHECK(ssl_read(ssl_conn, buf, sizeof(buf), &n));\n");
    printf("    } else {\n");
    printf("        n = read(client_fd, buf, sizeof(buf));\n");
    printf("        if (n < 0) return CRM_ERR_IO_FAILED;\n");
    printf("    }\n");
    printf("    \n");
    printf("    /* Process request */\n");
    printf("    HttpRequest req;\n");
    printf("    parse_http_request(buf, (size_t)n, &req);\n");
    printf("    \n");
    printf("    /* Generate response */\n");
    printf("    const char *response = generate_response(&req);\n");
    printf("    \n");
    printf("    /* Send response */\n");
    printf("    if (use_ssl) {\n");
    printf("        CRM_CHECK(ssl_write(ssl_conn, response, strlen(response), &n));\n");
    printf("    } else {\n");
    printf("        write(client_fd, response, strlen(response));\n");
    printf("    }\n");
    printf("    \n");
    printf("    /* Cleanup */\n");
    printf("    if (ssl_conn) ssl_connection_destroy(ssl_conn);\n");
    printf("    close(client_fd);\n");
    printf("    \n");
    printf("    return CRM_OK;\n");
    printf("}\n\n");

    printf("/* Server shutdown */\n");
    printf("void server_shutdown(void) {\n");
    printf("    ssl_context_destroy(g_ssl_context);\n");
    printf("}\n");
}

/* Example 3: Performance considerations */
static void example_performance_tips(void)
{
    printf("\n\n=== Example 3: Performance & Security Notes ===\n\n");

    printf("Performance Features:\n");
    printf("  - Session resumption enabled (256 sessions cached)\n");
    printf("  - SSL_MODE_RELEASE_BUFFERS reduces memory by ~34KB per connection\n");
    printf("  - Session timeout: 5 minutes\n");
    printf("  - Pre-allocated session cache (NASA Rule 3 compliant)\n\n");

    printf("Security Features:\n");
    printf("  - TLS 1.2+ only (no SSLv2, SSLv3, TLS 1.0, TLS 1.1)\n");
    printf("  - Compression disabled (CRIME attack mitigation)\n");
    printf("  - Server cipher preference enabled\n");
    printf("  - Certificate chain validation\n");
    printf("  - Private key verification\n\n");

    printf("NASA Power of Ten Compliance:\n");
    printf("  - Rule 2: All loops bounded (session cache, init retries)\n");
    printf("  - Rule 3: Session cache pre-allocated at context creation\n");
    printf("  - Rule 4: All functions < 60 lines\n");
    printf("  - Rule 5: CRM_ASSERT on all pointers and bounds\n");
    printf("  - Rule 7: All OpenSSL return values checked\n\n");

    printf("Error Handling:\n");
    printf("  - All functions return CrmError enum\n");
    printf("  - Output parameters for success values\n");
    printf("  - ssl_get_error_string() for debugging\n");
    printf("  - Detailed logging at each step\n\n");

    printf("Generating self-signed certificates for testing:\n");
    printf("  $ mkdir -p certs\n");
    printf("  $ openssl req -x509 -newkey rsa:2048 -nodes \\\\\n");
    printf("      -keyout certs/server.key \\\\\n");
    printf("      -out certs/server.crt \\\\\n");
    printf("      -days 365 -subj '/CN=localhost'\n");
}

int main(void)
{
    log_init(LOG_INFO);

    printf("======================================\n");
    printf("  LifeCRM SSL/TLS Usage Examples\n");
    printf("======================================\n");

    /* Show integration patterns */
    example_integration_pattern();
    example_performance_tips();

    /* Note: Actual server example requires certificates */
    printf("\n\n=== Example 1: Live HTTPS Server ===\n\n");
    printf("To run the live HTTPS server example:\n");
    printf("  1. Generate self-signed certificate (see above)\n");
    printf("  2. Uncomment the example_https_server() call below\n");
    printf("  3. Recompile and run\n");
    printf("  4. Test with: curl -k https://localhost:8443/\n\n");

    /* Uncomment to run actual server (requires certificates) */
    /* example_https_server(); */

    printf("======================================\n");
    printf("  Examples complete\n");
    printf("======================================\n");

    return 0;
}
