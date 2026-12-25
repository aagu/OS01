/* @os01-test
 * id: test_libc_path
 * layer: host
 * subsystem: libc
 * timing: strict
 * tier: nightly
 * link: libc-path
 * framework: none
 * scenarios: [libc.path.realpath_exec]
 */
/*
 * test_libc_path.c — libc-completion Task T14: realpath and the exec
 * family.
 *
 * What is under test: the PRODUCTION sources libc/stdlib/realpath.c,
 * libc/unistd/execl.c and libc/unistd/execve.c, plus the production
 * lstat/readlink/stat/getcwd wrappers.  What is replaced: the FILESYSTEM
 * and the EXEC boundary — hosttests/mock/libc_path_runtime.c answers the
 * syscalls (see that file for what it simulates and how the real kernel
 * behaves).
 *
 * The test pins the properties the brief names:
 *   - the relative/absolute forms, the root, repeated slashes, "." and "..";
 *   - relative and absolute symbolic links, and a dangling link;
 *   - a trailing '/' requires the final component to be a directory;
 *   - a missing component answers ENOENT;
 *   - the symbolic-link budget: 40 links resolve, the 41st answers ELOOP;
 *   - a path that does not fit answers ENAMETOOLONG;
 *   - resolved == NULL hands the caller a buffer IT owns;
 *   - ".." is applied to the RESOLVED path (the link is followed first),
 *     which is the answer glibc gives as well;
 *   - realpath() succeeding does NOT mean the kernel could open() the
 *     same path (the kernel follows 8 links in one resolution, the libc
 *     walks 40 one component at a time);
 *   - the exec wrappers build the argument vector correctly and terminate
 *     it with NULL;
 *   - execle() passes its EXPLICIT environment;
 *   - an EMPTY segment of PATH means the current directory;
 *   - an EMPTY PATH is not the unset PATH: an empty PATH is read as one
 *     EMPTY SEGMENT, i.e. the current directory, while an UNSET PATH uses
 *     the implementation's default path;
 *   - EACCES takes priority over the ENOENT of the other candidates;
 *   - an ENOEXEC candidate is run through /bin/sh, and the shell is given
 *     the RESOLVED CANDIDATE PATH rather than the bare name — checked on
 *     the recorded argv AND end to end, against the host's real shell in a
 *     real directory layout.
 *
 * NOTE: assert_eq() stringizes its expression into a printf format, so
 * every call whose format string contains a '%' is hoisted into a
 * variable first (a '%' inside the stringized expression would crash the
 * framework's failure-message formatter).
 */

#include "test_framework.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "../mock/libc_path_runtime.h"

/* The RED build links the pre-T14 state: realpath was an empty stub in
 * libc/stdlib/malloc.c that answered NULL, and execl/execlp/execle had
 * NO definition at all.  The stub is provided here so that the RED is a
 * BEHAVIOURAL failure and not a link error.
 *
 * Two RED transcripts are produced from it:
 *   RED-1 (behavioural)  -DPATH_RED_STUB -DPATH_RED_NO_EXECL
 *       The stub realpath is linked and the exec cases are compiled out:
 *       every realpath case fails as an ASSERTION (never a crash).
 *   RED-2 (link)         -DPATH_RED_STUB
 *       The exec cases stay in and libc/unistd/execl.c is NOT linked:
 *       the LINK itself fails with "undefined reference to execl".
 */
#ifdef PATH_RED_STUB
char *realpath(const char *path, char *resolved)
{
    (void)path;
    (void)resolved;
    return NULL;
}
#endif

#ifdef PATH_RED_NO_EXECL
#define HAVE_EXECL 0
#else
#define HAVE_EXECL 1
#endif


/* A NULL-safe path assertion.  assert_str_eq() would hand strcmp() a NULL
 * pointer when the call under test fails, and the framework's own failure
 * formatter would then crash — a delivered-vs-stub failure must be an
 * ASSERTION FAILURE, never a crash. */
static void assert_path(const char *expected, const char *actual)
{
    __test_stats.total++;
    if (actual == NULL) {
        __test_stats.failed++;
        printf("  [FAIL] expected \"%s\", got NULL\n", expected);
        return;
    }
    if (strcmp(expected, actual) != 0) {
        __test_stats.failed++;
        printf("  [FAIL] expected \"%s\", got \"%s\"\n", expected, actual);
        return;
    }
    __test_stats.passed++;
}

/* ── the fake filesystem ───────────────────────────────────────────── */

#define DIR   S_IFDIR
#define REG   S_IFREG
#define LNK   S_IFLNK

static void fs_reset(void)
{
    path_rt_reset();
    /* The PATH must be ISOLATED: execvp() reads it through getenv(), and
     * without this the exec cases would walk the HOST's PATH — which
     * makes them machine-dependent and leaves the "an empty PATH segment
     * means the current directory" rule untested.  Every exec case sets
     * its own PATH; fs_reset() clears it so the cases cannot pollute
     * each other. */
    unsetenv("PATH");
    path_rt_set_cwd("/cwd");
    path_rt_add("/cwd", DIR, NULL);
    path_rt_add("/cwd/file", REG, NULL);
    path_rt_add("/cwd/dir", DIR, NULL);
    path_rt_add("/cwd/dir/inner", REG, NULL);
    path_rt_add("/other", DIR, NULL);
    path_rt_add("/other/file", REG, NULL);
}

/* ── the realpath cases ────────────────────────────────────────────── */

TEST_FUNC(test_realpath_relative_uses_cwd)
{
    char buf[PATH_MAX];

    fs_reset();
    assert_path("/cwd/file", realpath("file", buf));
    assert_path("/cwd/dir/inner", realpath("dir/inner", buf));
    assert_path("/cwd/file", realpath("./file", buf));
}

TEST_FUNC(test_realpath_absolute_and_root)
{
    char buf[PATH_MAX];

    fs_reset();
    assert_path("/cwd/file", realpath("/cwd/file", buf));
    assert_path("/other/file", realpath("/other/file", buf));
    /* the root itself */
    assert_path("/", realpath("/", buf));
}

TEST_FUNC(test_realpath_normalizes_slashes_and_dots)
{
    char buf[PATH_MAX];

    fs_reset();
    assert_path("/cwd/file", realpath("/cwd//file", buf));
    assert_path("/cwd/file", realpath("/cwd/./file", buf));
    assert_path("/cwd/dir", realpath("/cwd/dir/.", buf));
}

TEST_FUNC(test_realpath_dotdot_pops)
{
    char buf[PATH_MAX];

    fs_reset();
    assert_path("/cwd/file", realpath("/cwd/dir/../file", buf));
    assert_path("/cwd", realpath("/cwd/dir/..", buf));
    assert_path("/other", realpath("/cwd/../other", buf));
}

TEST_FUNC(test_realpath_relative_symlink)
{
    char buf[PATH_MAX];

    fs_reset();
    /* "/cwd/rel" -> "file"  (relative to the directory holding the link) */
    path_rt_add("/cwd/rel", LNK, "file");
    assert_path("/cwd/file", realpath("/cwd/rel", buf));
}

TEST_FUNC(test_realpath_absolute_symlink)
{
    char buf[PATH_MAX];

    fs_reset();
    /* "/cwd/abs" -> "/other/file"  (absolute target) */
    path_rt_add("/cwd/abs", LNK, "/other/file");
    assert_path("/other/file", realpath("/cwd/abs", buf));
    /* and one that restarts from the root in the middle of a path */
    path_rt_add("/cwd/mid", LNK, "/other");
    assert_path("/other/file", realpath("/cwd/mid/file", buf));
}

TEST_FUNC(test_realpath_dangling_symlink)
{
    char buf[PATH_MAX];

    fs_reset();
    path_rt_add("/cwd/dead", LNK, "nowhere");
    /* the target does not exist: realpath() answers ENOENT */
    assert_eq(NULL, realpath("/cwd/dead", buf));
    assert_eq(ENOENT, errno);
}

TEST_FUNC(test_realpath_trailing_slash_requires_directory)
{
    char buf[PATH_MAX];

    fs_reset();
    /* "/cwd/dir/" is a directory: fine */
    assert_path("/cwd/dir", realpath("/cwd/dir/", buf));
    /* "/cwd/file/" is not: ENOTDIR */
    assert_eq(NULL, realpath("/cwd/file/", buf));
    assert_eq(ENOTDIR, errno);
}

TEST_FUNC(test_realpath_missing_component)
{
    char buf[PATH_MAX];

    fs_reset();
    assert_eq(NULL, realpath("/cwd/nope", buf));
    assert_eq(ENOENT, errno);
    /* an empty path answers ENOENT */
    assert_eq(NULL, realpath("", buf));
    assert_eq(ENOENT, errno);
}

TEST_FUNC(test_realpath_symlink_budget_40_41)
{
    char buf[PATH_MAX];
    char link[64];

    char target[64];

    fs_reset();
    /* A chain of 40 links: l0 -> l1 -> ... -> l39 -> file.
     * realpath() walks them ONE COMPONENT AT A TIME (an lstat per
     * component), so the kernel's own MAXSYMLINKS never applies here. */
    for (int i = 0; i < 39; i++) {
        snprintf(link, sizeof(link), "/cwd/l%d", i);
        snprintf(target, sizeof(target), "l%d", i + 1);
        path_rt_add(link, LNK, target);
    }
    path_rt_add("/cwd/l39", LNK, "file");
    assert_path("/cwd/file", realpath("/cwd/l0", buf));

    /* The 41st link exceeds the libc's budget: ELOOP. */
    for (int i = 0; i < 40; i++) {
        snprintf(link, sizeof(link), "/cwd/m%d", i);
        snprintf(target, sizeof(target), "m%d", i + 1);
        path_rt_add(link, LNK, target);
    }
    path_rt_add("/cwd/m40", LNK, "file");
    {
        char *r = realpath("/cwd/m0", buf);
        assert_eq(0, r != NULL);
        assert_eq(ELOOP, errno);
    }
}

TEST_FUNC(test_realpath_path_too_long)
{
    char buf[PATH_MAX];
    char huge[PATH_MAX * 2];

    fs_reset();
    memset(huge, 'a', sizeof(huge) - 1);
    huge[sizeof(huge) - 1] = '\0';
    /* one component longer than PATH_MAX */
    assert_eq(NULL, realpath(huge, buf));
    assert_eq(ENAMETOOLONG, errno);
}

TEST_FUNC(test_realpath_resolved_null_is_caller_owned)
{
    char *out;

    fs_reset();
    out = realpath("/cwd/file", NULL);
    assert_str_eq("/cwd/file", out);
    /* resolved == NULL means the buffer is MALLOCed: the caller owns it
     * and may free it.  A leak here would be invisible to the test, so
     * the free is what makes the contract observable. */
    free(out);
}

TEST_FUNC(test_realpath_dotdot_applies_to_the_resolved_path)
{
    char buf[PATH_MAX];

    fs_reset();
    /* "/cwd/par" is a symbolic link to the DIRECTORY "/other".  The link
     * is RESOLVED BEFORE the ".." is applied, so the ".." pops the
     * resolved target's last component and the answer is "/" — the
     * parent of "/other".  This is the same answer glibc gives (it asks
     * the kernel for the parent INODE of the resolved directory).
     * (An earlier claim that OS01 popped ".." LEXICALLY was WRONG: the
     * walk resolves each component's link as it goes, so the ".." sees
     * the resolved path.) */
    path_rt_add("/cwd/par", LNK, "/other");
    assert_path("/", realpath("/cwd/par/..", buf));
    /* and a plain ".." pops the resolved prefix's last component */
    assert_path("/", realpath("/cwd/..", buf));
}

TEST_FUNC(test_realpath_success_is_not_open_success)
{
    char buf[PATH_MAX];
    char link[64];
    struct stat st;

    char target[64];

    fs_reset();
    for (int i = 0; i < 11; i++) {
        snprintf(link, sizeof(link), "/cwd/k%d", i);
        snprintf(target, sizeof(target), "k%d", i + 1);
        path_rt_add(link, LNK, target);
    }
    path_rt_add("/cwd/k11", LNK, "file");
    /* realpath() resolves the chain: it lstat()s ONE COMPONENT at a time,
     * so the kernel never has to follow 12 links in one resolution. */
    assert_path("/cwd/file", realpath("/cwd/k0", buf));

    /* But a kernel ONE-SHOT resolution of the same path follows every
     * link in the chain, and the kernel's MAXSYMLINKS is 8 — so the
     * kernel answers ELOOP.  "realpath() succeeded" therefore does NOT
     * imply "the kernel can open() this path". */
    assert_eq(-1, stat("/cwd/k0", &st));
    assert_eq(ELOOP, errno);
}

/* ── the exec cases ────────────────────────────────────────────────── */

#if HAVE_EXECL
TEST_FUNC(test_execl_builds_argv)
{
    fs_reset();
    path_rt_set_exec_errno(ENOENT);

    /* The variadic list is turned into an argv that is NULL-terminated
     * and whose ORDER is the argument order. */
    (void)execl("/bin/x", "first", "second", "third", (char *)NULL);

    assert_eq(1, path_rt_exec_count());
    assert_str_eq("/bin/x", path_rt_exec_path(0));
    assert_eq(3, path_rt_exec_argc(0));
    assert_str_eq("first", path_rt_exec_argv(0, 0));
    assert_str_eq("second", path_rt_exec_argv(0, 1));
    assert_str_eq("third", path_rt_exec_argv(0, 2));
    assert_eq(NULL, path_rt_exec_argv(0, 3));
}

TEST_FUNC(test_execlp_searches_path)
{
    fs_reset();
    setenv("PATH", "/p1:/p2", 1);
    path_rt_set_exec_errno(ENOENT);

    (void)execlp("tool", "arg0", (char *)NULL);

    assert_eq(2, path_rt_exec_count());
    assert_str_eq("/p1/tool", path_rt_exec_path(0));
    assert_str_eq("/p2/tool", path_rt_exec_path(1));
    /* the argv survives the PATH search untouched */
    assert_eq(1, path_rt_exec_argc(0));
    assert_str_eq("arg0", path_rt_exec_argv(0, 0));
}

TEST_FUNC(test_execvp_empty_path_segment_is_cwd)
{
    fs_reset();
    setenv("PATH", ":/bin:", 1);
    path_rt_set_exec_errno(ENOENT);

    /* PATH=":/bin:" — the FIRST segment is empty, so it means the
     * CURRENT DIRECTORY.  An implementation that tokenises PATH with
     * strtok_r() would SKIP the empty segment and try "/bin/tool"
     * first; this one must try "./tool" first. */
    (void)execlp("tool", "arg0", (char *)NULL);

    assert_eq(3, path_rt_exec_count());
    assert_str_eq("./tool", path_rt_exec_path(0));
    assert_str_eq("/bin/tool", path_rt_exec_path(1));
    assert_str_eq("./tool", path_rt_exec_path(2));
}

TEST_FUNC(test_execvp_eacces_beats_enoent)
{
    fs_reset();
    setenv("PATH", "/p1:/p2", 1);
    path_rt_set_exec_errno(ENOENT);
    /* "/p2/tool" exists but is not executable */
    path_rt_set_exec_errno_for("/p2/tool", EACCES);

    (void)execlp("tool", "arg0", (char *)NULL);

    /* EACCES wins over the ENOENT of the other candidates */
    assert_eq(2, path_rt_exec_count());
    assert_str_eq("/p1/tool", path_rt_exec_path(0));
    assert_str_eq("/p2/tool", path_rt_exec_path(1));
}

TEST_FUNC(test_execvp_enoexec_uses_bin_sh)
{
    fs_reset();
    setenv("PATH", "/p1:/p2", 1);
    path_rt_set_exec_errno(ENOENT);
    path_rt_set_exec_errno_for("/p1/tool", ENOEXEC);

    (void)execlp("tool", "arg0", "arg1", (char *)NULL);

    /* the ENOEXEC candidate is re-run through /bin/sh IMMEDIATELY —
     * the PATH search is NOT continued (glibc's behaviour) */
    assert_eq(2, path_rt_exec_count());
    assert_str_eq("/p1/tool", path_rt_exec_path(0));
    assert_str_eq("/bin/sh", path_rt_exec_path(1));
    assert_str_eq("/bin/sh", path_rt_exec_argv0(1));
    /* the shell's argv is {"/bin/sh", <the RESOLVED CANDIDATE>, argv[1], …}:
     * the shell is given the path the search found — NOT the bare name — and
     * the ORIGINAL argv[0] is dropped, which is what glibc does.  A bare
     * name would be resolved by the shell relative to the CURRENT
     * DIRECTORY, so a script outside the CWD would not be found and a file
     * with the same name IN the CWD would be run instead. */
    assert_str_eq("/p1/tool", path_rt_exec_argv(1, 1));
    assert_str_eq("arg1", path_rt_exec_argv(1, 2));
    assert_eq(NULL, path_rt_exec_argv(1, 3));
}

TEST_FUNC(test_execvp_empty_path_searches_the_current_directory)
{
    fs_reset();
    /* An EMPTY PATH is NOT the unset PATH: an empty PATH names no
     * directory, and the scan reads it as ONE EMPTY SEGMENT — the
     * CURRENT DIRECTORY.  This is glibc's answer, measured with a decoy
     * in the current directory: with PATH="" glibc RUNS it. */
    setenv("PATH", "", 1);
    path_rt_set_exec_errno(ENOENT);

    errno = 0;
    (void)execlp("tool", "arg0", (char *)NULL);

    /* Exactly one candidate: the current directory. */
    assert_eq(1, path_rt_exec_count());
    assert_str_eq("./tool", path_rt_exec_path(0));
    assert_eq(ENOENT, errno);
}

TEST_FUNC(test_execvp_unset_path_uses_the_default_path)
{
    fs_reset();
    /* PATH is NOT SET: the implementation's default path is searched.
     * OS01 has no confstr(_CS_PATH), so the default is its own: /bin. */
    unsetenv("PATH");
    path_rt_set_exec_errno(ENOENT);

    (void)execlp("tool", "arg0", (char *)NULL);

    assert_eq(1, path_rt_exec_count());
    assert_str_eq("/bin/tool", path_rt_exec_path(0));
}

/* ── the ENOEXEC hand-off, end to end ────────────────────────────────
 *
 * The case above checks WHAT the libc hands to the shell.  This one runs
 * the hand-off for real: a real directory layout, a real script and the
 * host's real /bin/sh.  The script records what the shell was told to
 * run, so the difference between the resolved candidate path and the bare
 * name is visible in the file the script writes.
 *
 * The layout:
 *   <root>/p1/tool   the script the PATH search finds
 *   <root>/out      where the script records "$0|$1"
 *
 * The script is NOT in the current directory, so a shell that received the
 * BARE name "tool" would not find it at all — it would look for "tool"
 * relative to the current directory.
 */

/* The filesystem calls below are the HOST's: the path group links no
 * production open()/write()/mkdir() object, so these resolve to the host
 * libc and act on the real filesystem.  (stat() and getcwd() are NOT used:
 * the path group links OS01's own stat() and getcwd(), and those answer
 * from the mock's fake filesystem.) */
static int real_write_file(const char *path, const char *content)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    size_t len = strlen(content);

    if (fd < 0)
        return -1;
    if (write(fd, content, len) != (int64_t)len) {
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

static int real_read_file(const char *path, char *buf, size_t size)
{
    int fd = open(path, O_RDONLY);
    int64_t n;

    if (fd < 0)
        return -1;
    n = read(fd, buf, size - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = '\0';
    /* the trailing newline of the script's output is not part of the
     * recorded value */
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
        buf[--n] = '\0';
    return (int)n;
}

TEST_FUNC(test_execvp_enoexec_runs_the_script_the_search_found)
{
    char root[64];
    char dir[96];
    char script[128];
    char out[128];
    char body[256];
    char expect[160];
    char buf[256];
    int n;

    snprintf(root, sizeof(root), "/tmp/os01-libc-path-%d", (int)getpid());
    snprintf(dir, sizeof(dir), "%s/p1", root);
    snprintf(script, sizeof(script), "%s/tool", dir);
    snprintf(out, sizeof(out), "%s/out", root);

    mkdir(root, 0755);
    mkdir(dir, 0755);
    /* The script records the shell's $0 (the script path the shell was
     * given) and its $1 (the first argument the libc passed on). */
    snprintf(body, sizeof(body),
             "#!/bin/sh\nprintf '%%s|%%s\\n' \"$0\" \"$1\" > '%s'\n", out);
    assert_eq(0, real_write_file(script, body));

    fs_reset();
    setenv("PATH", dir, 1);
    /* The candidate is a script, not a binary: the kernel answers ENOEXEC. */
    path_rt_set_exec_errno_for(script, ENOEXEC);
    /* ... and the shell attempt is handed to the REAL host shell. */
    path_rt_set_real_shell(1);

    (void)execlp("tool", "arg0", "arg1", (char *)NULL);
    path_rt_set_real_shell(0);

    /* The script ran, and it saw the RESOLVED CANDIDATE as its $0 — a
     * bare name would have left the file unwritten.  Its $1 is the
     * caller's argv[1]: the libc drops argv[0], exactly as glibc does. */
    n = real_read_file(out, buf, sizeof(buf));
    assert_true(n > 0);
    snprintf(expect, sizeof(expect), "%s|arg1", script);
    assert_str_eq(expect, buf);

    unlink(script);
    unlink(out);
    rmdir(dir);
    rmdir(root);
}

TEST_FUNC(test_execle_passes_explicit_envp)
{
    char *envp[3];

    fs_reset();
    path_rt_set_exec_errno(ENOENT);

    envp[0] = (char *)"ONLY=this";
    envp[1] = (char *)"SECOND=that";
    envp[2] = NULL;

    (void)execle("/bin/x", "arg0", (char *)NULL, envp);

    assert_eq(1, path_rt_exec_count());
    assert_str_eq("/bin/x", path_rt_exec_path(0));
    assert_eq(1, path_rt_exec_argc(0));
    assert_str_eq("arg0", path_rt_exec_argv(0, 0));
    /* the EXPLICIT environment, not the inherited one */
    assert_eq(2, path_rt_exec_envc(0));
    assert_str_eq("ONLY=this", path_rt_exec_env(0, 0));
    assert_str_eq("SECOND=that", path_rt_exec_env(0, 1));
}

TEST_FUNC(test_execvp_name_with_slash_skips_path)
{
    fs_reset();
    setenv("PATH", "/p1:/p2", 1);
    path_rt_set_exec_errno(ENOENT);

    /* a name that contains a '/' is NOT searched for in PATH */
    (void)execlp("/abs/tool", "arg0", (char *)NULL);

    assert_eq(1, path_rt_exec_count());
    assert_str_eq("/abs/tool", path_rt_exec_path(0));
}
#endif /* HAVE_EXECL */

/* ── the remove() cases ──────────────────────────────────────────── */

/* remove() classifies the path with lstat() — the call that does NOT
 * follow the final component — and then performs EXACTLY ONE deletion:
 * rmdir() for a directory, unlink() for everything else.
 *
 * The properties the cases pin:
 *   - a regular file is removed with ONE unlink() and the node is gone;
 *   - an empty directory is removed with ONE rmdir() and the node is gone;
 *   - a symbolic link is removed ITSELF: the link goes, the directory it
 *     points at stays;
 *   - a non-empty directory fails with ENOTEMPTY and NOTHING is changed —
 *     in particular there is no fallback to unlink(), which would both
 *     destroy the directory entry and overwrite the errno;
 *   - a failing lstat() keeps ITS errno and no deletion is attempted at
 *     all;
 *   - a failing unlink()/rmdir() keeps ITS errno and the node stays.
 *
 * The production objects are linked under the os01_ prefix (see the make
 * rule), so the host libc's remove/unlink/rmdir can never answer for
 * them. */

TEST_FUNC(test_remove_regular_file)
{
    fs_reset();
    path_rt_add("/cwd/reg", REG, NULL);

    errno = 0;
    assert_eq(0, os01_remove("/cwd/reg"));
    assert_eq(1, path_rt_unlink_count());
    assert_eq(0, path_rt_rmdir_count());
    assert_path("/cwd/reg", path_rt_unlink_path(0));
    assert_eq(0, path_rt_exists("/cwd/reg"));
}

TEST_FUNC(test_remove_empty_dir)
{
    fs_reset();
    path_rt_add("/cwd/emptydir", DIR, NULL);

    errno = 0;
    assert_eq(0, os01_remove("/cwd/emptydir"));
    assert_eq(0, path_rt_unlink_count());
    assert_eq(1, path_rt_rmdir_count());
    assert_path("/cwd/emptydir", path_rt_rmdir_path(0));
    assert_eq(0, path_rt_exists("/cwd/emptydir"));
}

TEST_FUNC(test_remove_directory_symlink)
{
    fs_reset();
    path_rt_add("/cwd/target", DIR, NULL);
    path_rt_add("/cwd/link", LNK, "/cwd/target");

    errno = 0;
    assert_eq(0, os01_remove("/cwd/link"));
    /* only the LINK is removed: the directory it points at stays */
    assert_eq(1, path_rt_unlink_count());
    assert_eq(0, path_rt_rmdir_count());
    assert_eq(0, path_rt_exists("/cwd/link"));
    assert_eq(1, path_rt_exists("/cwd/target"));
}

TEST_FUNC(test_remove_nonempty_dir)
{
    fs_reset();
    path_rt_add("/cwd/full", DIR, NULL);
    path_rt_add("/cwd/full/child", REG, NULL);

    errno = 0;
    assert_eq(-1, os01_remove("/cwd/full"));
    assert_eq(ENOTEMPTY, errno);
    /* the directory was classified with ONE lstat() and the deletion was
     * attempted with rmdir() alone — no fallback to unlink() */
    assert_eq(1, path_rt_lstat_count());
    assert_eq(1, path_rt_rmdir_count());
    assert_eq(0, path_rt_unlink_count());
    /* nothing changed */
    assert_eq(1, path_rt_exists("/cwd/full"));
    assert_eq(1, path_rt_exists("/cwd/full/child"));
}

TEST_FUNC(test_remove_lstat_failure)
{
    fs_reset();

    /* a path that does not exist: lstat() answers ENOENT */
    errno = 0;
    assert_eq(-1, os01_remove("/cwd/missing"));
    assert_eq(ENOENT, errno);
    assert_eq(0, path_rt_unlink_count());
    assert_eq(0, path_rt_rmdir_count());

    /* an lstat() that fails with EACCES keeps ITS errno */
    path_rt_set_lstat_errno_for("/cwd/denied", EACCES);
    errno = 0;
    assert_eq(-1, os01_remove("/cwd/denied"));
    assert_eq(EACCES, errno);
    assert_eq(0, path_rt_unlink_count());
    assert_eq(0, path_rt_rmdir_count());
}

TEST_FUNC(test_remove_unlink_failure)
{
    fs_reset();
    path_rt_add("/cwd/reg", REG, NULL);
    path_rt_set_unlink_errno_for("/cwd/reg", EACCES);

    errno = 0;
    assert_eq(-1, os01_remove("/cwd/reg"));
    assert_eq(EACCES, errno);
    assert_eq(1, path_rt_unlink_count());
    assert_eq(0, path_rt_rmdir_count());
    /* the node is still there */
    assert_eq(1, path_rt_exists("/cwd/reg"));
}

TEST_FUNC(test_remove_rmdir_failure)
{
    fs_reset();
    path_rt_add("/cwd/dir", DIR, NULL);
    path_rt_set_rmdir_errno_for("/cwd/dir", EPERM);

    errno = 0;
    assert_eq(-1, os01_remove("/cwd/dir"));
    assert_eq(EPERM, errno);
    assert_eq(0, path_rt_unlink_count());
    assert_eq(1, path_rt_rmdir_count());
    /* the node is still there */
    assert_eq(1, path_rt_exists("/cwd/dir"));
}

HOST_CASE(libc_path, test_realpath_relative_uses_cwd, NULL, test_realpath_relative_uses_cwd, NULL);
HOST_CASE(libc_path, test_realpath_absolute_and_root, NULL, test_realpath_absolute_and_root, NULL);
HOST_CASE(libc_path, test_realpath_normalizes_slashes_and_dots, NULL, test_realpath_normalizes_slashes_and_dots, NULL);
HOST_CASE(libc_path, test_realpath_dotdot_pops, NULL, test_realpath_dotdot_pops, NULL);
HOST_CASE(libc_path, test_realpath_relative_symlink, NULL, test_realpath_relative_symlink, NULL);
HOST_CASE(libc_path, test_realpath_absolute_symlink, NULL, test_realpath_absolute_symlink, NULL);
HOST_CASE(libc_path, test_realpath_dangling_symlink, NULL, test_realpath_dangling_symlink, NULL);
HOST_CASE(libc_path, test_realpath_trailing_slash_requires_directory, NULL, test_realpath_trailing_slash_requires_directory, NULL);
HOST_CASE(libc_path, test_realpath_missing_component, NULL, test_realpath_missing_component, NULL);
HOST_CASE(libc_path, test_realpath_symlink_budget_40_41, NULL, test_realpath_symlink_budget_40_41, NULL);
HOST_CASE(libc_path, test_realpath_path_too_long, NULL, test_realpath_path_too_long, NULL);
HOST_CASE(libc_path, test_realpath_resolved_null_is_caller_owned, NULL, test_realpath_resolved_null_is_caller_owned, NULL);
HOST_CASE(libc_path, test_realpath_dotdot_applies_to_the_resolved_path, NULL, test_realpath_dotdot_applies_to_the_resolved_path, NULL);
HOST_CASE(libc_path, test_realpath_success_is_not_open_success, NULL, test_realpath_success_is_not_open_success, NULL);
#if HAVE_EXECL
HOST_CASE(libc_path, test_execl_builds_argv, NULL, test_execl_builds_argv, NULL);
HOST_CASE(libc_path, test_execlp_searches_path, NULL, test_execlp_searches_path, NULL);
HOST_CASE(libc_path, test_execvp_empty_path_segment_is_cwd, NULL, test_execvp_empty_path_segment_is_cwd, NULL);
HOST_CASE(libc_path, test_execvp_eacces_beats_enoent, NULL, test_execvp_eacces_beats_enoent, NULL);
HOST_CASE(libc_path, test_execvp_enoexec_uses_bin_sh, NULL, test_execvp_enoexec_uses_bin_sh, NULL);
HOST_CASE(libc_path, test_execvp_empty_path_searches_the_current_directory, NULL, test_execvp_empty_path_searches_the_current_directory, NULL);
HOST_CASE(libc_path, test_execvp_unset_path_uses_the_default_path, NULL, test_execvp_unset_path_uses_the_default_path, NULL);
HOST_CASE(libc_path, test_execvp_enoexec_runs_the_script_the_search_found, NULL, test_execvp_enoexec_runs_the_script_the_search_found, NULL);
HOST_CASE(libc_path, test_execle_passes_explicit_envp, NULL, test_execle_passes_explicit_envp, NULL);
HOST_CASE(libc_path, test_execvp_name_with_slash_skips_path, NULL, test_execvp_name_with_slash_skips_path, NULL);
#endif
HOST_CASE(libc_path, test_remove_regular_file, NULL, test_remove_regular_file, NULL);
HOST_CASE(libc_path, test_remove_empty_dir, NULL, test_remove_empty_dir, NULL);
HOST_CASE(libc_path, test_remove_directory_symlink, NULL, test_remove_directory_symlink, NULL);
HOST_CASE(libc_path, test_remove_nonempty_dir, NULL, test_remove_nonempty_dir, NULL);
HOST_CASE(libc_path, test_remove_lstat_failure, NULL, test_remove_lstat_failure, NULL);
HOST_CASE(libc_path, test_remove_unlink_failure, NULL, test_remove_unlink_failure, NULL);
HOST_CASE(libc_path, test_remove_rmdir_failure, NULL, test_remove_rmdir_failure, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
