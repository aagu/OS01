/* hosttests/mock/intr_dispatch/x86_vectors_lit.h
 *
 * The x86_64 exception-vector numbers the intr host tests assert on.
 *
 * ONE literal source for the three layers that spell them: the decoder
 * test, the dispatcher (adapter) test and the routing-backend test.  The
 * copies used to live in each TU under three different names, so a change
 * to one layer's expectation could silently diverge from the other two —
 * the layer that drifted would then assert against a number no production
 * path ever uses.
 *
 * These are LITERALS on purpose: the expectation must NOT be derived
 * from the code under test.  spec §6.1 is the contract; the production
 * <arch/x86_64/intr_vectors.h> is the implementation, and the decode
 * test links that header only as a build prerequisite.
 */
#ifndef HOSTTEST_INTR_X86_VECTORS_LIT_H
#define HOSTTEST_INTR_X86_VECTORS_LIT_H

/* The four migrated vectors (spec §6.1). */
#define X86_VEC_LIT_DE 0ULL   /* #DE — divide error          */
#define X86_VEC_LIT_UD 6ULL   /* #UD — undefined opcode      */
#define X86_VEC_LIT_GP 13ULL  /* #GP — general protection    */
#define X86_VEC_LIT_PF 14ULL  /* #PF — page fault            */

/* A reserved slot outside the four-case whitelist: it decodes
 * consistently (OTHER / UNKNOWN / no address) but is NOT migrated, so
 * the backend must fail closed on it. */
#define X86_VEC_LIT_UNMIGRATED 21ULL

#endif /* HOSTTEST_INTR_X86_VECTORS_LIT_H */
