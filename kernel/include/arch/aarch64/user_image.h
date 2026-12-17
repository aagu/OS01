#include <arch/aarch64/vmm_backend.h>
#ifndef OS01_AARCH64_USER_IMAGE_H
#define OS01_AARCH64_USER_IMAGE_H

/* AArch64 M4 user image — a private, mm-owned address space built from
 * a memory-resident ET_EXEC file.
 *
 * The image owns:
 *   - one mm_t with its own user root (the mm's pgdir field holds the
 *     root PA, per the M4 representation contract),
 *   - nothing else: every ELF and stack leaf is owned by the mm's
 *     resident chain (user_vm_map_image_page), and the teardown
 *     releases each page after verifying its PA.
 *
 * The construction and the teardown both run from an EL1 thread
 * context with local interrupts enabled: the M3 arch_vmm_* write
 * entries require that, and the teardown must be able to make progress
 * while the pages are released.
 */

#include <stddef.h>
#include <stdint.h>

#include <arch/regs.h>     /* pt_regs_t */
#include <memory/user_stack.h>  /* shared product capacity */

struct mm_struct;
typedef struct mm_struct mm_t;
struct vfs_node;

struct aarch64_user_image;

/* User stack: RW/NX pages growing UP from AARCH64_USER_STACK_BASE; the
 * page below the base (0x203ff000) stays unmapped and acts as the guard
 * page — the ELF layout validator caps every segment end at
 * 0x203ff000, so nothing can legitimately live there.
 *
 * The selftest image keeps the historical single-page stack
 * (AARCH64_USER_STACK_PAGES_SELFTEST, so [BASE, STACK_TOP)); the
 * product spawn/exec path commits the shared product capacity —
 * USER_PRODUCT_STACK_PAGES eager 4 KiB leaves inside one VMA_STACK,
 * i.e. the same 2 MiB the x86_64 port builds. */
#define AARCH64_USER_STACK_BASE  UINT64_C(0x20400000)
#define AARCH64_USER_STACK_PAGES_SELFTEST 1u
#define AARCH64_PRODUCT_STACK_PAGES       USER_PRODUCT_STACK_PAGES
#define AARCH64_USER_STACK_TOP \
    (AARCH64_USER_STACK_BASE + AARCH64_USER_STACK_PAGES_SELFTEST * 0x1000)
#define AARCH64_USER_STACK_GUARD UINT64_C(0x203ff000)

/* Auxv contract of libc/csu/csu.c (__libc_start_main): argv NULL,
 * envp NULL, then the auxv pair array terminated by AT_NULL.  The
 * frame itself is built by the shared memory/user_stack_build.c; the
 * image setup contributes AT_PHDR/PHENT/PHNUM/PAGESZ (plus AT_ENTRY and
 * AT_BASE when interpreted) and 16 CSPRNG AT_RANDOM bytes. */
#define AARCH64_USER_INTERP_AUXV_PAIRS  8u
#define AARCH64_USER_INTERP_PAD_WORDS   2u
#define AARCH64_USER_AT_RANDOM_BYTES 16u

/* Minimum free execution stack space below initial SP_EL0 after argv/envp
 * strings and pointer tables are placed in the 4 KiB stack page. */
#define AARCH64_USER_STACK_HEADROOM UINT64_C(512)

/* Initial EL0 PSTATE: EL0t (M = 0) with D/A/F masked and I enabled.
 * User code runs with interrupts on.  F masks FIQ — it has nothing to
 * do with FP/SIMD access (that is controlled solely by
 * CPACR_EL1.FPEN, which the kernel sets to 0b11 on every CPU; per-task
 * FP state is saved/restored by switch_to()). */
#define AARCH64_USER_TASK_PSTATE  UINT64_C(0x240)

/* Build an image from `bytes`/`size` with a `stack_pages`-page user
 * stack (see the stack window constants above; the selftest callers
 * pass AARCH64_USER_STACK_PAGES_SELFTEST, the product spawn path
 * passes AARCH64_PRODUCT_STACK_PAGES).  The bytes are consumed
 * synchronously — every ELF page is copied into mm-owned pages, so
 * the caller may release the buffer once this returns.
 *
 * On success *out receives an owned image and the function returns 0.
 * On failure *out is NULL and nothing is owned; the error is -EINVAL
 * (bad argument), -ENOEXEC (rejected format or layout), -ENOMEM (no
 * memory for the image, its pages or its root) or the runtime-gate
 * errno (-EAGAIN / -EOPNOTSUPP) propagated from the mm runtime. */
int aarch64_user_image_load(const void *bytes, size_t size,
                             unsigned stack_pages,
                             struct aarch64_user_image **out);

/* Build an image by streaming ELF64 headers and PT_LOAD pages directly
 * from a VFS file node (no whole-file buffer pre-allocation). */
int aarch64_user_image_load_node(struct vfs_node *node, unsigned stack_pages,
                                 struct aarch64_user_image **out);

/* Build the empty fork shell: a new image record that copies the
 * parent's entry and owns a fresh, unpublished, empty mm (no VMA, no
 * resident record, no leaf).  user_vm_clone_fork() fills the mm.  On
 * failure *out is NULL and nothing is owned. */
int aarch64_user_image_fork_shell(const struct aarch64_user_image *parent,
                                  struct aarch64_user_image **out);

/* Tear an image down: the leaves are unmapped in reverse order, each
 * returned PA is verified against the manifest before the page is
 * released, and only then is the empty mm destroyed.  A root that is
 * still published or still installed, or a leaf whose PA does not match
 * the manifest, is a fatal invariant violation — the kernel stops
 * instead of releasing pages that may still be reachable. */
void aarch64_user_image_destroy(struct aarch64_user_image *image);

/* The mm that owns the image's user root. */
mm_t *aarch64_user_image_mm(const struct aarch64_user_image *image);

/* The physical address of the image's user root (what TTBR0_EL1 takes
 * and what the M3 publish registry records). */
uint64_t aarch64_user_image_root_pa(const struct aarch64_user_image *image);

/* Fill an exception frame with the image's initial state: a zeroed
 * register file, the ELF entry as the return address, the user stack
 * top (or initial_sp) as SP_EL0, AARCH64_USER_TASK_PSTATE as the
 * saved PSTATE, and x0/x1/x2 = argc/argv/envp. */
void aarch64_user_image_init_regs(const struct aarch64_user_image *image,
                                  pt_regs_t *regs);

/* Validate that argv/envp counts and string bytes fit inside a
 * `stack_pages`-page user stack while leaving at least
 * AARCH64_USER_STACK_HEADROOM bytes below the 16-byte-aligned initial
 * SP_EL0 (the auxv payload — AT_RANDOM bytes and the AT_RANDOM /
 * AT_PAGESZ / AT_NULL pairs — is part of the budget).  Returns 0 or
 * -E2BIG. */
int aarch64_user_image_check_stack_args(const char *const *argv,
                                        const char *const *envp,
                                        unsigned stack_pages);

/* Populate the image's user stack (the `stack_pages` pages the image
 * was built with) with argv/envp strings, the NULL-terminated pointer
 * vectors, the auxv pair array (AT_RANDOM / AT_PAGESZ / AT_NULL), and
 * argc at [initial_sp], and record initial_sp/argc/argv_ptr/envp_ptr
 * on `image`.  Returns 0 or -E2BIG / -EINVAL. */
int aarch64_user_image_setup_stack(struct aarch64_user_image *image,
                                   const char *const *argv,
                                   const char *const *envp,
                                   unsigned stack_pages);

#endif /* OS01_AARCH64_USER_IMAGE_H */
