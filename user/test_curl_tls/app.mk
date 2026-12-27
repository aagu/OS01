# CURL-5 minimal mbedTLS TLS 1.2 probe (target archive link + test CA file).
APP_SOURCES := test_curl_tls.c
APP_LDLIBS := -lmbedtls $(USER_RUNTIME_ARCHIVE)
