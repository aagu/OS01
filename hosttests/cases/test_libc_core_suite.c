/* @os01-test
 * id: test_libc_core_suite
 * layer: host
 * subsystem: libc
 * timing: strict
 * tier: nightly
 * link: libc-core-suite
 * scenarios: [libc.libc.getopt, libc.libc.list, libc.libc.rbtree, libc.libc.string]
 */
/* Aggregated libc core host suite (21 cases: getopt + string + list). */
#include "test_framework.h"
#include <getopt.h>
#include <list.h>
#include <rbtree.h>
#include <stddef.h>
#include <string.h>

/* ── getopt cases (from test_libc_getopt.c) ── */

/* Reset global parser state before each scenario. */
static void reset_getopt(void) {
    optind = 1;
    optarg = NULL;
    optopt = 0;
    opterr = 1;
}

static void test_getopt_bundled(void) {
    reset_getopt();
    char *argv[] = {"prog", "-abc", NULL};
    int argc = 2;
    int r;
    r = getopt(argc, argv, "abc");
    assert_eq(r, 'a');
    r = getopt(argc, argv, "abc");
    assert_eq(r, 'b');
    r = getopt(argc, argv, "abc");
    assert_eq(r, 'c');
    r = getopt(argc, argv, "abc");
    assert_eq(r, -1);
}

static void test_getopt_attached_value(void) {
    reset_getopt();
    char *argv[] = {"prog", "-dVAL", NULL};
    int argc = 2;
    int r = getopt(argc, argv, "d:");
    assert_eq(r, 'd');
    /* buggy: optarg points at the whole "-dVAL" instead of "VAL" */
    assert_str_eq(optarg, "VAL");
}

static void test_getopt_separate_value(void) {
    reset_getopt();
    char *argv[] = {"prog", "-d", "VAL", NULL};
    int argc = 3;
    int r = getopt(argc, argv, "d:");
    assert_eq(r, 'd');
    assert_str_eq(optarg, "VAL");
}

static void test_getopt_missing_arg_colon(void) {
    reset_getopt();
    char *argv[] = {"prog", "-a", NULL};
    int argc = 2;
    /* optstring begins with ':' => missing arg should return ':' */
    int r = getopt(argc, argv, ":a:");
    assert_eq(r, ':');
}

static void test_getopt_dash_mode(void) {
    reset_getopt();
    char *argv[] = {"prog", "file1", "file2", NULL};
    int argc = 3;
    /* optstring begins with '-' => operands returned as code 1 with optarg */
    int r = getopt(argc, argv, "-ab");
    assert_eq(r, 1);
    if (r == 1)
        assert_str_eq(optarg, "file1");
    r = getopt(argc, argv, "-ab");
    assert_eq(r, 1);
    if (r == 1)
        assert_str_eq(optarg, "file2");
}

static void test_getopt_double_dash(void) {
    reset_getopt();
    char *argv[] = {"prog", "--", "-a", NULL};
    int argc = 3;
    int r = getopt(argc, argv, "a");
    assert_eq(r, -1);
}

static void test_getopt_plus_stop(void) {
    reset_getopt();
    char *argv[] = {"prog", "-a", "file", "-b", NULL};
    int argc = 4;
    int r;
    /* optstring begins with '+' => POSIX + mode:
     * stop scanning at the first non-option, no permutation. */
    r = getopt(argc, argv, "+ab");
    assert_eq(r, 'a');
    r = getopt(argc, argv, "+ab");
    assert_eq(r, -1);
    /* must stop at "file" (index 2), leaving "-b" unprocessed */
    assert_eq(optind, 2);

    /* In + mode the leading '+' is a mode flag, NOT an option char.
     * A "-+" token must be reported as an unknown option ('?'),
     * not matched as option '+'. */
    reset_getopt();
    char *argv2[] = {"prog", "-+", NULL};
    int argc2 = 2;
    r = getopt(argc2, argv2, "+ab");
    assert_eq(r, '?');
}

static void test_getopt_reset(void) {
    reset_getopt();
    char *argv[] = {"prog", "-a", "-b", NULL};
    int argc = 3;
    int r = getopt(argc, argv, "ab");
    assert_eq(r, 'a');
    r = getopt(argc, argv, "ab");
    assert_eq(r, 'b');
    r = getopt(argc, argv, "ab");
    assert_eq(r, -1);
    /* optind=0 must re-initialize the scan from the start */
    optind = 0;
    r = getopt(argc, argv, "ab");
    assert_eq(r, 'a');
}


HOST_CASE(libc_core_suite, getopt_bundled, NULL, test_getopt_bundled, NULL);
HOST_CASE(libc_core_suite, getopt_attached_value, NULL, test_getopt_attached_value, NULL);
HOST_CASE(libc_core_suite, getopt_separate_value, NULL, test_getopt_separate_value, NULL);
HOST_CASE(libc_core_suite, getopt_missing_arg_colon, NULL, test_getopt_missing_arg_colon, NULL);
HOST_CASE(libc_core_suite, getopt_dash_mode, NULL, test_getopt_dash_mode, NULL);
HOST_CASE(libc_core_suite, getopt_double_dash, NULL, test_getopt_double_dash, NULL);
HOST_CASE(libc_core_suite, getopt_plus_stop, NULL, test_getopt_plus_stop, NULL);
HOST_CASE(libc_core_suite, getopt_reset, NULL, test_getopt_reset, NULL);

/* ── string cases (from test_libc_string.c) ── */

extern void* memset(void* bufptr, int value, size_t size);
extern void* memcpy(void* dstptr, const void* srcptr, size_t size);
extern void* memmove(void* dstptr, const void* srcptr, size_t size);
extern size_t strlen(const char* s);
extern int strcmp(const char* a, const char* b);
extern int strncmp(const char* a, const char* b, size_t n);
extern char* strcpy(char* dest, const char* src);

static void test_memset(void) {
    char buf[16];
    memset(buf, 0xAB, 6);
    assert_eq(buf[0], (char)0xAB);
    assert_eq(buf[5], (char)0xAB);
    buf[6] = 0xCC;
    assert_eq(buf[6], (char)0xCC);
    memset(buf, 0, 16);
    for (int i = 0; i < 16; i++)
        assert_eq(buf[i], (char)0);
}

static void test_memcpy(void) {
    char src[] = "Hello World";
    char dst[16] = {0};
    memcpy(dst, src, 12);
    assert_mem_eq(dst, src, 12);
}

static void test_memmove_forward(void) {
    char buf[16];
    memset(buf, 0, 16);
    memcpy(buf, "ABCDEFGHIJ", 10);
    memmove(buf + 3, buf, 7);
    assert_eq(buf[3], 'A');
    assert_eq(buf[9], 'G');
}

static void test_memmove_backward(void) {
    char buf[16];
    memset(buf, 0, 16);
    memcpy(buf, "ABCDEFGHIJ", 10);
    memmove(buf, buf + 3, 7);
    assert_eq(buf[0], 'D');
    assert_eq(buf[6], 'J');
}

static void test_strlen(void) {
    assert_eq(strlen(""), 0);
    assert_eq(strlen("a"), 1);
    assert_eq(strlen("Hello"), 5);
}

static void test_strcmp(void) {
    assert_eq(strcmp("", ""), 0);
    assert_eq(strcmp("abc", "abc"), 0);
    assert_true(strcmp("abc", "abd") < 0);
    assert_true(strcmp("abd", "abc") > 0);
}

static void test_strncmp(void) {
    assert_eq(strncmp("abc", "abc", 3), 0);
    assert_eq(strncmp("abc", "abd", 2), 0);
    assert_true(strncmp("abc", "abd", 3) < 0);
}

static void test_strcpy(void) {
    char buf[16];
    memset(buf, 0xAA, 16);
    strcpy(buf, "test");
    // KNOWN BUG: strcpy doesn't null-terminate!
    // The do-while checks *src != 0 AFTER incrementing dest,
    // so '\0' is never written to dest.
    assert_eq(buf[0], 't');
    assert_eq(buf[1], 'e');
    assert_eq(buf[2], 's');
    assert_eq(buf[3], 't');
    assert_eq(buf[4], (char)0);  // null terminator
}


HOST_CASE(libc_core_suite, memset, NULL, test_memset, NULL);
HOST_CASE(libc_core_suite, memcpy, NULL, test_memcpy, NULL);
HOST_CASE(libc_core_suite, memmove_forward, NULL, test_memmove_forward, NULL);
HOST_CASE(libc_core_suite, memmove_backward, NULL, test_memmove_backward, NULL);
HOST_CASE(libc_core_suite, strlen, NULL, test_strlen, NULL);
HOST_CASE(libc_core_suite, strcmp, NULL, test_strcmp, NULL);
HOST_CASE(libc_core_suite, strncmp, NULL, test_strncmp, NULL);
HOST_CASE(libc_core_suite, strcpy, NULL, test_strcpy, NULL);

/* ── list cases (from test_libc_list.c) ── */

/* Test structure embedded in list */
typedef struct {
    list_t list;
    int value;
} test_item_t;

static void test_list_init_empty(void) {
    list_t head;
    list_init(&head);
    assert_true(list_is_empty(&head));
    assert_eq(head.next, &head);
    assert_eq(head.prev, &head);
}

static void test_list_add_behind(void) {
    list_t head;
    list_init(&head);
    test_item_t a, b;
    list_init(&a.list);
    list_init(&b.list);

    list_add_to_behind(&head, &a.list);
    assert_false(list_is_empty(&head));
    assert_eq(head.next, &a.list);
    assert_eq(head.prev, &a.list);

    list_add_to_behind(&a.list, &b.list);
    // order: head → a → b → head
    assert_eq(head.next, &a.list);
    assert_eq(a.list.next, &b.list);
    assert_eq(b.list.next, &head);
    assert_eq(b.list.prev, &a.list);
}

static void test_list_add_before(void) {
    list_t head;
    list_init(&head);
    test_item_t a, b;
    list_init(&a.list);
    list_init(&b.list);

    list_add_to_before(&head, &a.list);
    assert_eq(head.prev, &a.list);

    list_add_to_before(&a.list, &b.list);
    // order: head → b → a → head
    assert_eq(head.next, &b.list);
    assert_eq(b.list.next, &a.list);
    assert_eq(a.list.next, &head);
}

static void test_list_del(void) {
    list_t head;
    list_init(&head);
    test_item_t a, b;
    list_init(&a.list);
    list_init(&b.list);

    list_add_to_behind(&head, &a.list);
    list_add_to_behind(&a.list, &b.list);

    // remove a
    list_del(&a.list);
    assert_eq(head.next, &b.list);
    assert_eq(b.list.prev, &head);
    assert_eq(b.list.next, &head);
    assert_eq(head.prev, &b.list);
}

static void test_list_next_prev(void) {
    list_t head;
    list_init(&head);
    test_item_t a, b;
    list_init(&a.list);
    list_init(&b.list);

    list_add_to_behind(&head, &a.list);
    list_add_to_behind(&a.list, &b.list);

    assert_eq(list_next(&head), &a.list);
    assert_eq(list_next(&a.list), &b.list);
    assert_eq(list_next(&b.list), &head);

    assert_eq(list_prev(&head), &b.list);
    assert_eq(list_prev(&b.list), &a.list);
    assert_eq(list_prev(&a.list), &head);
}


HOST_CASE(libc_core_suite, list_init_empty, NULL, test_list_init_empty, NULL);
HOST_CASE(libc_core_suite, list_add_behind, NULL, test_list_add_behind, NULL);
HOST_CASE(libc_core_suite, list_add_before, NULL, test_list_add_before, NULL);
HOST_CASE(libc_core_suite, list_del, NULL, test_list_del, NULL);
HOST_CASE(libc_core_suite, list_next_prev, NULL, test_list_next_prev, NULL);


/* ── rbtree cases (migrated from user/systest/test_rbtree.c) ── */

typedef struct test_rb_node {
    rbtree_node_t node;
    int key;
} test_rb_node_t;

static int test_rb_cmp(rbtree_node_t *a, rbtree_node_t *b) {
    test_rb_node_t *ta = (test_rb_node_t *)a;
    test_rb_node_t *tb = (test_rb_node_t *)b;
    if (ta->key < tb->key) return -1;
    if (ta->key > tb->key) return 1;
    return 0;
}

static void test_rbtree_insert_order(void) {
    rbtree_root_t root;
    rbtree_init(&root);
    test_rb_node_t n[5];
    int keys[] = {30, 10, 50, 20, 40};
    for (int i = 0; i < 5; i++) {
        n[i].key = keys[i];
        rbtree_insert(&root, &n[i].node, test_rb_cmp);
    }
    int prev = -1;
    for (rbtree_node_t *cur = rbtree_first(&root); cur; cur = rbtree_next(cur)) {
        test_rb_node_t *tn = (test_rb_node_t *)cur;
        assert_true(tn->key > prev);
        prev = tn->key;
    }
}

static void test_rbtree_erase_middle(void) {
    rbtree_root_t root;
    rbtree_init(&root);
    test_rb_node_t n[3];
    n[0].key = 10; n[1].key = 20; n[2].key = 30;
    for (int i = 0; i < 3; i++)
        rbtree_insert(&root, &n[i].node, test_rb_cmp);
    rbtree_erase(&root, &n[1].node);
    rbtree_node_t *first = rbtree_first(&root);
    assert_eq(((test_rb_node_t *)first)->key, 10);
    rbtree_node_t *second = rbtree_next(first);
    assert_true(second != NULL);
    assert_eq(((test_rb_node_t *)second)->key, 30);
    assert_true(rbtree_next(second) == NULL);
}

static void test_rbtree_stress_100(void) {
    rbtree_root_t root;
    rbtree_init(&root);
    test_rb_node_t nodes[100];
    for (int i = 0; i < 100; i++) {
        nodes[i].key = (i * 73 + 17) % 1000;
        rbtree_insert(&root, &nodes[i].node, test_rb_cmp);
    }
    int prev = -1, count = 0;
    for (rbtree_node_t *cur = rbtree_first(&root); cur; cur = rbtree_next(cur)) {
        test_rb_node_t *tn = (test_rb_node_t *)cur;
        assert_true(tn->key >= prev);
        prev = tn->key;
        count++;
    }
    assert_eq(count, 100);
    for (int i = 0; i < 100; i++) {
        int idx = (i * 47 + 23) % 100;
        rbtree_erase(&root, &nodes[idx].node);
    }
    assert_true(rbtree_empty(&root));
}

static void test_rbtree_last(void) {
    rbtree_root_t root;
    rbtree_init(&root);
    test_rb_node_t n[3];
    n[0].key = 10; n[1].key = 20; n[2].key = 30;
    for (int i = 0; i < 3; i++)
        rbtree_insert(&root, &n[i].node, test_rb_cmp);
    rbtree_node_t *last = rbtree_last(&root);
    assert_true(last != NULL);
    assert_eq(((test_rb_node_t *)last)->key, 30);
}

static void test_rbtree_prev_traversal(void) {
    rbtree_root_t root;
    rbtree_init(&root);
    test_rb_node_t n[5];
    int keys[] = {30, 10, 50, 20, 40};
    for (int i = 0; i < 5; i++) {
        n[i].key = keys[i];
        rbtree_insert(&root, &n[i].node, test_rb_cmp);
    }
    int expected[] = {50, 40, 30, 20, 10};
    int idx = 0;
    for (rbtree_node_t *cur = rbtree_last(&root); cur; cur = rbtree_prev(cur)) {
        test_rb_node_t *tn = (test_rb_node_t *)cur;
        assert_true(idx < 5);
        assert_eq(tn->key, expected[idx]);
        idx++;
    }
    assert_eq(idx, 5);
}

static void test_rbtree_prev_null(void) {
    rbtree_root_t root;
    rbtree_init(&root);
    test_rb_node_t n[2];
    n[0].key = 10; n[1].key = 20;
    rbtree_insert(&root, &n[0].node, test_rb_cmp);
    rbtree_insert(&root, &n[1].node, test_rb_cmp);
    rbtree_node_t *first = rbtree_first(&root);
    assert_true(rbtree_prev(first) == NULL);
    rbtree_root_t empty;
    rbtree_init(&empty);
    assert_true(rbtree_last(&empty) == NULL);
}

HOST_CASE(libc_core_suite, rbtree_insert_order, NULL, test_rbtree_insert_order, NULL);
HOST_CASE(libc_core_suite, rbtree_erase_middle, NULL, test_rbtree_erase_middle, NULL);
HOST_CASE(libc_core_suite, rbtree_stress_100, NULL, test_rbtree_stress_100, NULL);
HOST_CASE(libc_core_suite, rbtree_last, NULL, test_rbtree_last, NULL);
HOST_CASE(libc_core_suite, rbtree_prev_traversal, NULL, test_rbtree_prev_traversal, NULL);
HOST_CASE(libc_core_suite, rbtree_prev_null, NULL, test_rbtree_prev_null, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
