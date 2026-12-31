/* hosttests/mock/host_weak_errno.c — weak plain errno for legacy libc host tests.
 *
 * Production libc objects compiled with the OS01 headers under
 * OS01_HOST_TEST reference errno as a plain `extern int errno;`.  Host glibc
 * keeps errno in TLS, so a binary that links libc_vsprintf.o (which now
 * expands GNU %m via errno/strerror) without a strong plain-errno mock used
 * to fail with "TLS definition ... mismatches non-TLS reference".  Provide a
 * weak definition as the default; binaries that ship their own strong errno
 * mock (e.g. stdio_test_shims.o) keep overriding it.
 */
__attribute__((weak)) int errno = 0;
