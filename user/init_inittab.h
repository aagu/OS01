#ifndef OS01_USER_INIT_INITTAB_H
#define OS01_USER_INIT_INITTAB_H

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "init_backoff.h"

/* Action bitmasks (MUST be powers of 2: run_actions() uses bitmask matching). */
#define ACT_SYSINIT     0x01
#define ACT_WAIT        0x02
#define ACT_ONCE        0x04
#define ACT_RESPAWN     0x08
#define ACT_ASKFIRST    0x10
#define ACT_CTRLALTDEL  0x20
#define ACT_SHUTDOWN    0x40
#define ACT_RESTART     0x80

#define INIT_MAX_ACTIONS       32
#define INIT_INITTAB_MAX_FILES 64
#define INIT_INITTAB_NAME_MAX  64

struct init_action {
    int action;
    char tty[32];
    char process[128];
    struct init_backoff backoff;
};

static inline int init_parse_action(const char *name)
{
    static const struct { const char *name; int action; } map[] = {
        {"sysinit",    ACT_SYSINIT},
        {"wait",       ACT_WAIT},
        {"once",       ACT_ONCE},
        {"respawn",    ACT_RESPAWN},
        {"askfirst",   ACT_ASKFIRST},
        {"ctrlaltdel", ACT_CTRLALTDEL},
        {"shutdown",   ACT_SHUTDOWN},
        {"restart",    ACT_RESTART},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strcmp(name, map[i].name) == 0)
            return map[i].action;
    }
    return -1;
}

static inline void init_add_action(struct init_action *actions, int *action_count,
                                   int max_actions, int action,
                                   const char *tty, const char *process)
{
    char id_buf[sizeof(actions[0].tty)];
    if (tty) {
        size_t len = strlen(tty);
        if (len >= sizeof(id_buf)) {
            printf("init: tty/id truncated (needs %lu, max %lu): '%s'\n",
                   (unsigned long)len,
                   (unsigned long)(sizeof(id_buf) - 1), tty);
            len = sizeof(id_buf) - 1;
        }
        memcpy(id_buf, tty, len);
        id_buf[len] = '\0';
    } else {
        id_buf[0] = '\0';
    }

    struct init_action *a = NULL;
    if (id_buf[0] != '\0') {
        for (int i = 0; i < *action_count; i++) {
            if (strcmp(actions[i].tty, id_buf) == 0) {
                a = &actions[i];
                break;
            }
        }
    }

    if (!a) {
        if (*action_count >= max_actions) {
            printf("init: too many inittab entries (max %lu),"
                   " ignoring '%s'\n", (unsigned long)max_actions, process);
            return;
        }
        a = &actions[(*action_count)++];
    }

    memset(a, 0, sizeof(*a));
    a->action = action;
    memcpy(a->tty, id_buf, sizeof(a->tty));

    size_t len = strlen(process);
    if (len >= sizeof(a->process)) {
        printf("init: process truncated (needs %lu, max %lu): '%s'\n",
               (unsigned long)len,
               (unsigned long)(sizeof(a->process) - 1), process);
        len = sizeof(a->process) - 1;
    }
    memcpy(a->process, process, len);
    a->process[len] = '\0';
}

/* Parse a single inittab file (format: id:action:process).
 * Returns 0 if the file was opened and parsed, -1 if it could not be opened. */
static inline int init_parse_inittab_file(const char *path,
                                          struct init_action *actions,
                                          int *action_count, int max_actions)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;

    char *buf = (char *)malloc(4096);
    if (!buf) {
        close(fd);
        return -1;
    }
    ssize_t n = read(fd, buf, 4096 - 1);
    close(fd);
    if (n <= 0) {
        free(buf);
        return 0;
    }
    if (n == 4096 - 1) {
        printf("init: %s: file exceeds 4095 bytes, tail truncated\n", path);
    }
    buf[n] = '\0';

    char *p = buf;
    char *end = buf + n;
    int lineno = 0;

    while (p < end) {
        char *line_start = p;
        lineno++;

        char *nl = p;
        while (nl < end && *nl != '\n')
            nl++;
        char *line_end = nl;

        if (line_end > line_start && line_end[-1] == '\r')
            line_end--;

        char saved = *line_end;
        *line_end = '\0';

        char *s = line_start;
        while (*s == ' ' || *s == '\t')
            s++;

        if (*s != '\0' && *s != '#') {
            char *fields[3] = {NULL, NULL, NULL};
            char *fp = s;
            int colons = 0;
            for (int i = 0; i < 3; i++) {
                fields[i] = fp;
                while (*fp && *fp != ':')
                    fp++;
                if (*fp == ':') {
                    *fp = '\0';
                    fp++;
                    colons++;
                } else {
                    break;
                }
            }
            int has_extra = (colons >= 3);

            if (!fields[0] || !fields[1] || !fields[2]) {
                printf("init: %s:%d: missing fields"
                       " (need id:action:process)\n",
                       path, lineno);
            } else if (has_extra) {
                printf("init: %s:%d: too many fields"
                       " (expected 3 colon-separated fields)\n",
                       path, lineno);
            } else {
                for (int i = 0; i < 3; i++) {
                    char *fs = fields[i];
                    while (*fs == ' ' || *fs == '\t')
                        fs++;
                    fields[i] = fs;
                    char *fe = fs + strlen(fs);
                    while (fe > fs && (fe[-1] == ' ' || fe[-1] == '\t')) {
                        fe--;
                        *fe = '\0';
                    }
                }

                if (fields[2][0] == '\0') {
                    printf("init: %s:%d: empty process\n", path, lineno);
                } else if (fields[1][0] == '\0') {
                    printf("init: %s:%d: empty action\n", path, lineno);
                } else {
                    int action = init_parse_action(fields[1]);
                    if (action < 0) {
                        printf("init: %s:%d: unknown action '%s'\n",
                               path, lineno, fields[1]);
                    } else {
                        init_add_action(actions, action_count, max_actions,
                                        action, fields[0], fields[2]);
                    }
                }
            }
        }

        *line_end = saved;
        p = nl;
        if (p < end)
            p++;
    }
    free(buf);
    return 0;
}

/* Scan a drop-in directory (e.g. /etc/inittab.d) in lexicographical filename
 * order, parsing every non-hidden regular file.
 * Returns the number of files parsed, or -1 if the directory cannot be opened. */
static inline int init_parse_inittab_dir(const char *dir_path,
                                         struct init_action *actions,
                                         int *action_count, int max_actions)
{
    DIR *d = opendir(dir_path);
    if (!d)
        return -1;

    char (*names)[INIT_INITTAB_NAME_MAX] =
        (char (*)[INIT_INITTAB_NAME_MAX])malloc(INIT_INITTAB_MAX_FILES * INIT_INITTAB_NAME_MAX);
    if (!names) {
        closedir(d);
        return -1;
    }

    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        const char *name = ent->d_name;
        if (!name[0] || name[0] == '.')
            continue;
        if (strlen(name) >= INIT_INITTAB_NAME_MAX) {
            printf("init: %s: skipping overly long drop-in name '%s'\n",
                   dir_path, name);
            continue;
        }
        char full[256];
        int n = snprintf(full, sizeof(full), "%s/%s", dir_path, name);
        if (n <= 0 || (size_t)n >= sizeof(full))
            continue;
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode))
            continue;
        if (count >= INIT_INITTAB_MAX_FILES) {
            printf("init: %s: too many drop-in files (max %d), ignoring '%s'\n",
                   dir_path, INIT_INITTAB_MAX_FILES, name);
            continue;
        }
        snprintf(names[count], INIT_INITTAB_NAME_MAX, "%s", name);
        count++;
    }
    closedir(d);

    /* Lexicographical insertion sort by filename */
    for (int i = 1; i < count; i++) {
        char key[INIT_INITTAB_NAME_MAX];
        memcpy(key, names[i], sizeof(key));
        int j = i;
        while (j > 0 && strcmp(names[j - 1], key) > 0) {
            memcpy(names[j], names[j - 1], INIT_INITTAB_NAME_MAX);
            j--;
        }
        memcpy(names[j], key, sizeof(key));
    }

    int parsed = 0;
    for (int i = 0; i < count; i++) {
        char full[256];
        int n = snprintf(full, sizeof(full), "%s/%s", dir_path, names[i]);
        if (n > 0 && (size_t)n < sizeof(full)) {
            if (init_parse_inittab_file(full, actions, action_count, max_actions) == 0)
                parsed++;
        }
    }

    free(names);
    return parsed;
}

/* Load drop-in files from dir_path first (lexicographical order), then
 * file_path (/etc/inittab) so explicit overrides win by matching id. */
static inline void init_load_inittab(const char *dir_path, const char *file_path,
                                     struct init_action *actions,
                                     int *action_count, int max_actions)
{
    int dir_files = -1;
    int file_ok = -1;

    if (dir_path && dir_path[0])
        dir_files = init_parse_inittab_dir(dir_path, actions, action_count, max_actions);
    if (file_path && file_path[0])
        file_ok = init_parse_inittab_file(file_path, actions, action_count, max_actions);

    if (dir_files <= 0 && file_ok < 0) {
        printf("init: no /etc/inittab.d or /etc/inittab entries found, using defaults\n");
    }
}

#endif /* OS01_USER_INIT_INITTAB_H */
