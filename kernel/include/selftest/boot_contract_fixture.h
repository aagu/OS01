#ifndef _OS01_SELFTEST_BOOT_CONTRACT_FIXTURE_H
#define _OS01_SELFTEST_BOOT_CONTRACT_FIXTURE_H

#if defined(OS01_SELFTEST) || defined(OS01_TEST_FAULT)
void boot4_test_register(void);
#else
static inline void boot4_test_register(void) {}
#endif

#endif /* _OS01_SELFTEST_BOOT_CONTRACT_FIXTURE_H */
