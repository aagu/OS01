#ifndef _TESTD_PLAN_PARSE_H
#define _TESTD_PLAN_PARSE_H

#include <stddef.h>
#include <stdint.h>

#define TESTD_MAX_STEPS     32
#define TESTD_MAX_CMD_LEN   256
#define TESTD_MAX_ID_LEN    64

struct testd_step {
    char id[TESTD_MAX_ID_LEN];
    char cmd[TESTD_MAX_CMD_LEN];
    uint32_t timeout_s;
    int required;
};

struct testd_plan {
    char suite[TESTD_MAX_ID_LEN];
    int interactive;
    struct testd_step steps[TESTD_MAX_STEPS];
    int step_count;
};

/* Parse a simple key=value line-oriented /etc/test.plan file:
 *   suite=<name>
 *   mode=<plan|interactive>
 *   step id=<id> timeout=<sec> req=<0|1> cmd=<command line...>
 * Blank lines and '#' comments are ignored.
 * Returns 0 on success, -1 on syntax/overflow error. */
int testd_parse_plan(const char *text, size_t len, struct testd_plan *out);

#endif /* _TESTD_PLAN_PARSE_H */
