/* Minimal mbedTLS TLS 1.2 client probe for CURL-5/CURL-6 QEMU acceptance.
 *
 * Usage: test_curl_tls_probe <host> <port> <ca_file> [server_name]
 * Reads the CA PEM file through mbedTLS FS_IO, initializes PSA Crypto and
 * the mbedTLS entropy source (OS01 getrandom), verifies the server
 * certificate and hostname over TLS 1.2, and prints an evidence line.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <mbedtls/build_info.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/ssl.h>
#include <mbedtls/version.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

#define PAYLOAD "OS01 curl HTTPS payload\n"
#define REQUEST "GET /payload HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n"

static long long realtime_epoch(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
        return -1;
    return (long long)ts.tv_sec;
}

static int ssl_send_cb(void *ctx, const unsigned char *buf, size_t len)
{
    int fd = *(int *)ctx;
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return MBEDTLS_ERR_SSL_WANT_WRITE;
        }
        if (n == 0)
            break;
        off += (size_t)n;
    }
    return (int)off;
}

static int ssl_recv_cb(void *ctx, unsigned char *buf, size_t len)
{
    int fd = *(int *)ctx;
    for (;;) {
        ssize_t n = recv(fd, buf, len, 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return MBEDTLS_ERR_SSL_WANT_READ;
        }
        return (int)n;
    }
}

static int tcp_connect(const char *host, const char *port)
{
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    int fd = -1;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0 || res == NULL)
        return -1;
    fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd >= 0 && connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        printf("FAIL args usage=test_curl_tls_probe host port ca_file [server_name]\n");
        return 2;
    }
    const char *host = argv[1];
    const char *port = argv[2];
    const char *ca_file = argv[3];
    const char *server_name = (argc >= 5 && argv[4][0]) ? argv[4] : host;

    long long rtc = realtime_epoch();
    psa_status_t psa_rc = psa_crypto_init();

    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt ca;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context entropy;
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&conf);
    mbedtls_x509_crt_init(&ca);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_entropy_init(&entropy);

    int ret = 1;
    int exit_rc = 1;
    int fd = -1;
    int ca_count = 0;
    char cert_buf[4096];
    ret = mbedtls_x509_crt_parse_file(&ca, ca_file);
    if (ret != 0) {
        printf("FAIL ca_parse=-0x%04X rtc=%lld psa=%d\n", -ret, rtc, (int)psa_rc);
        goto cleanup;
    }
    for (const mbedtls_x509_crt *c = &ca; c != NULL && c->version != 0; c = c->next)
        ca_count++;
    if (ca_count <= 0) {
        printf("FAIL ca_empty rtc=%lld psa=%d\n", rtc, (int)psa_rc);
        goto cleanup;
    }
    if (psa_rc != PSA_SUCCESS) {
        printf("FAIL psa_init=%d rtc=%lld ca=%d\n", (int)psa_rc, rtc, ca_count);
        goto cleanup;
    }
    static const char pers[] = "os01-curl-tls-probe";
    ret = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
                                (const unsigned char *)pers, sizeof(pers) - 1);
    if (ret != 0) {
        printf("FAIL drbg_seed=-0x%04X rtc=%lld ca=%d psa=%d\n", -ret, rtc, ca_count, (int)psa_rc);
        goto cleanup;
    }
    ret = mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT,
                                      MBEDTLS_SSL_TRANSPORT_STREAM,
                                      MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0) {
        printf("FAIL config_defaults=-0x%04X rtc=%lld ca=%d psa=%d\n", -ret, rtc, ca_count, (int)psa_rc);
        goto cleanup;
    }
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&conf, &ca, NULL);
    mbedtls_ssl_conf_min_tls_version(&conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);

    ret = mbedtls_ssl_setup(&ssl, &conf);
    if (ret != 0) {
        printf("FAIL ssl_setup=-0x%04X rtc=%lld ca=%d psa=%d\n", -ret, rtc, ca_count, (int)psa_rc);
        goto cleanup;
    }
    ret = mbedtls_ssl_set_hostname(&ssl, server_name);
    if (ret != 0) {
        printf("FAIL set_hostname=-0x%04X rtc=%lld ca=%d psa=%d\n", -ret, rtc, ca_count, (int)psa_rc);
        goto cleanup;
    }
    fd = tcp_connect(host, port);
    if (fd < 0) {
        printf("FAIL connect rtc=%lld ca=%d psa=%d\n", rtc, ca_count, (int)psa_rc);
        goto cleanup;
    }
    mbedtls_ssl_set_bio(&ssl, &fd, ssl_send_cb, ssl_recv_cb, NULL);

    while ((ret = mbedtls_ssl_handshake(&ssl)) != 0) {
        if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE)
            continue;
        uint32_t flags = mbedtls_ssl_get_verify_result(&ssl);
        printf("FAIL handshake=-0x%04X flags=0x%08X rtc=%lld ca=%d psa=%d\n",
               -ret, (unsigned)flags, rtc, ca_count, (int)psa_rc);
        goto cleanup;
    }

    const char *cipher = mbedtls_ssl_get_ciphersuite(&ssl);
    char req[256];
    int req_len = snprintf(req, sizeof(req), REQUEST, server_name);
    if (req_len <= 0 || req_len >= (int)sizeof(req)) {
        printf("FAIL request_format rtc=%lld ca=%d psa=%d\n", rtc, ca_count, (int)psa_rc);
        goto cleanup;
    }
    size_t sent = 0;
    while (sent < (size_t)req_len) {
        int n = mbedtls_ssl_write(&ssl, (const unsigned char *)req + sent,
                                  (size_t)req_len - sent);
        if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE)
            continue;
        if (n <= 0) {
            printf("FAIL write=-0x%04X rtc=%lld ca=%d psa=%d\n", -n, rtc, ca_count, (int)psa_rc);
            goto cleanup;
        }
        sent += (size_t)n;
    }
    size_t total = 0;
    int got_payload = 0;
    for (;;) {
        int n = mbedtls_ssl_read(&ssl, (unsigned char *)cert_buf, sizeof(cert_buf) - 1);
        if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE)
            continue;
        if (n <= 0)
            break;
        total += (size_t)n;
        if (total <= sizeof(cert_buf) - 1) {
            cert_buf[total] = '\0';
            if (strstr(cert_buf, PAYLOAD) != NULL)
                got_payload = 1;
        }
    }
    if (!got_payload) {
        printf("FAIL payload bytes=%zu rtc=%lld ca=%d psa=%d cipher=%s\n",
               total, rtc, ca_count, (int)psa_rc, cipher ? cipher : "?");
        goto cleanup;
    }
    printf("PASS rtc=%lld ca=%d psa=%d cipher=%s bytes=%zu\n",
           rtc, ca_count, (int)psa_rc, cipher ? cipher : "?", total);
    exit_rc = 0;

cleanup:
    if (exit_rc == 0)
        mbedtls_ssl_close_notify(&ssl);
    if (fd >= 0)
        close(fd);
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&conf);
    mbedtls_x509_crt_free(&ca);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
    return exit_rc;
}
