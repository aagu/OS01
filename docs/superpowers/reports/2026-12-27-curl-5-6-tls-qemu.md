# CURL-5 / CURL-6 双架构 TLS/HTTPS QEMU 验收报告

- **日期**：2026-12-27
- **目标**：在 `x86_64-clang` 与 `aarch64-clang` 的常规 `base` 镜像上，用 QEMU 用户网络验证 CURL-5（mbedTLS 目标归档链接、PSA Crypto、OS01 熵源、文件式 PEM CA、TLS 1.2 证书/主机名校验与 RTC）与 CURL-6（`/bin/curl` 的 mbedTLS HTTPS 后端、默认 CA 与 `--cacert`、HTTP 回归及受控 HTTPS 正反例）。
- **结论**：**CURL-5、CURL-6 完成**。双架构 QEMU 实测均 PASS，CI/夜间 suite 已接线。

## 入口与实现

```bash
make PROFILE=x86_64-clang test-curl-tls
make PROFILE=aarch64-clang test-curl-tls
```

- 目标 `test-curl-tls` 构建常规 `IMAGE_SET=base` 镜像；该镜像由 v2 包集合包含 `/bin/curl`（os01-packages curl 8.24.0 static PIE，静态链接 mbedTLS 3.6.2）与 `/etc/ssl/certs/ca-certificates.crt` 默认 CA bundle。
- `user/test_curl_tls/test_curl_tls.c` 是 CURL-5 最小 TLS 客户端：链接 sysroot 目标归档 `-lmbedtls`，调用 `psa_crypto_init()`，经 mbedTLS 使能 `getrandom()` 硬件熵源，使用 `mbedtls_x509_crt_parse_file()` 加载 PEM CA 文件，在 TLS 1.2 下完成证书链与主机名校验，并输出 `rtc=<epoch> ca=<n> psa=<rc> cipher=<name>`。该测试程序只发布为 user 构建产物，不进入产品 rootfs。
- `qemutests/curl_tls_service.py` 生成两套测试 CA 与四张服务器证书（受信任、第二 CA、主机名不匹配、过期），在宿主回环启动 HTTP/HTTPS 服务器并记录每个端点的请求路径。
- `qemutests/curl_tls_e2e.py` 复制 base 镜像为私有 scratch 镜像，用 debugfs 注入 `/bin/test_curl_tls`、`/etc/curl-test/ca1.pem`、`/etc/curl-test/ca2.pem`，并把 CA1 追加到 scratch 的默认 CA bundle；随后经串口 shell 运行 13 个步骤，并校验串口输出、curl rc、探针 verify flags、RTC 窗口与宿主请求记录。
- 夜间 suite：`curl-tls-x86_64` / `curl-tls-aarch64`（`config/test-ci-schedule.json`、`.github/workflows/ci.yml`、`qemutests/suites.py`、`config/test-scenarios.json` 场景 `net.tls.curl_https`）；宿主回归 `qemutests/test_curl_tls.py`。

## 验收步骤与覆盖项

1. `version`：`/bin/curl --version` 显示 `curl 8.24.0`、`libcurl/8.24.0 mbedTLS/3.6.2`、`Protocols: http https`、`Features:` 含 `SSL`。
2. `http_payload` / `http_redirect` / `http_refused`：HTTP payload、`-L` 重定向与拒绝连接（curl rc=7）回归。
3. `https_default`：不传 `--cacert`，依赖默认 `/etc/ssl/certs/ca-certificates.crt`（包含测试 CA1）完成受信任证书 HTTPS 下载。
4. `https_cacert`：`--cacert /etc/curl-test/ca2.pem` 使用 CA2 信任根成功下载。
5. `https_unknown_ca`：默认 bundle 不信任 CA2，curl rc=60（`not correctly signed by the trusted CA`），宿主对应服务器请求数为 0。
6. `https_hostname_mismatch`：CA1 签发但 SAN 为 `wrong.os01.test`，访问 `other.os01.test`，curl rc=60（`Common Name (CN) does not match`），请求数为 0。
7. `https_expired`：CA1 签发但有效期 2025-01-01~2025-01-02，curl rc=60（`certificate validity has expired`），请求数为 0。
8. `probe_trusted` / `probe_cacert`：最小 mbedTLS 客户端分别用 CA1 默认信任与 CA2 文件加载完成 TLS 1.2 握手与 HTTP 取数，`psa=0`、`ca=1`、cipher `TLS-ECDHE-RSA-WITH-AES-128-GCM-SHA256`，RTC 与宿主时间差在 300 秒窗口内。
9. `probe_unknown_ca`：rc=1，`FAIL handshake=-0x2700 flags=0x00000008`（`MBEDTLS_X509_BADCERT_NOT_TRUSTED`）。
10. `probe_hostname_mismatch`：rc=1，`FAIL handshake=-0x2700 flags=0x00000004`（`MBEDTLS_X509_BADCERT_CN_MISMATCH`）。

## 双架构证据

### x86_64-clang

- 运行目录：`build/x86_64-clang/logs/tests/curl-tls-x86_64/20261227T025841Z-d1c81c42135944e6923234f07132d98e/`
- `result.json`：`status=PASS`、`suite=curl-tls-x86_64`、`runner_exit_code=0`、`duration_s=11.68`
- `curl --version`：`curl 8.24.0 (x86_64-unknown-linux-gnu) libcurl/8.24.0 mbedTLS/3.6.2` / `Protocols: http https` / `Features: HTTPS-proxy Largefile SSL threadsafe`
- 探针：`PASS rtc=1798340328 ca=1 psa=0 cipher=TLS-ECDHE-RSA-WITH-AES-128-GCM-SHA256 bytes=137`
- 负例：`https_unknown_ca` rc=60、`https_hostname_mismatch` rc=60、`https_expired` rc=60；探针 flags `0x00000008` / `0x00000004`
- `curl-tls.json` 宿主请求：`http=/payload,/redirect,/payload`（3）、`trusted=2`、`cacert=2`、`unknown_ca=0`、`hostname_mismatch=0`、`expired=0`
- 源镜像 sha256：`34e7b7ca8ffd2c95cf1e397dd9a4e3d87f966a3da9608cdf4d8409a8554c1ef5`（前后一致）

### aarch64-clang

- 运行目录：`build/aarch64-clang/logs/tests/curl-tls-aarch64/20261227T025857Z-d6e965a0789f44b6aa05820204022204/`
- `result.json`：`status=PASS`、`suite=curl-tls-aarch64`、`runner_exit_code=0`、`duration_s=13.09`
- `curl --version`：`curl 8.24.0 (aarch64-unknown-linux-gnu) libcurl/8.24.0 mbedTLS/3.6.2` / `Protocols: http https` / `Features: HTTPS-proxy Largefile SSL`
- 探针：`PASS rtc=1798340346 ca=1 psa=0 cipher=TLS-ECDHE-RSA-WITH-AES-128-GCM-SHA256 bytes=137`
- 负例：`https_unknown_ca` rc=60、`https_hostname_mismatch` rc=60、`https_expired` rc=60；探针 flags `0x00000008` / `0x00000004`
- `curl-tls.json` 宿主请求：`http=/payload,/redirect,/payload`（3）、`trusted=2`、`cacert=2`、`unknown_ca=0`、`hostname_mismatch=0`、`expired=0`
- 源镜像 sha256：`66b3d2682991135fbe296b1f04c6d72a94e6e4698bef28272bcfeb87cddc86f6`（前后一致）

## 门禁结果

| 门禁 | 结果 |
|---|---|
| `python3 -m unittest qemutests.test_curl_tls -v` | PASS（16 tests） |
| `make regen-test-catalog` / `make check-test-catalog` / `make check-scenarios` | PASS（598 条目 / 586 场景） |
| `make check-ci-schedule` | PASS |
| `python3 -m unittest qemutests.test_ci_and_timing_suite.CiScheduleCheckTests` | PASS |
| `make PROFILE=x86_64-clang test-curl-tls` | PASS |
| `make PROFILE=aarch64-clang test-curl-tls` | PASS |
