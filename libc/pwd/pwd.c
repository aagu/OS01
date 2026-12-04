#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct passwd g_pw;
static char g_line[256];

static struct passwd *pwd_default_root(void) {
    static char name[]   = "root";
    static char passwd[] = "x";
    static char gecos[]  = "root";
    static char dir[]    = "/root";
    static char shell[]  = "/bin/sh";
    g_pw.pw_name   = name;
    g_pw.pw_passwd = passwd;
    g_pw.pw_uid    = 0;
    g_pw.pw_gid    = 0;
    g_pw.pw_gecos  = gecos;
    g_pw.pw_dir    = dir;
    g_pw.pw_shell  = shell;
    return &g_pw;
}

static int parse_passwd_line(char *line, struct passwd *out) {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
        line[--len] = '\0';
    }
    if (len == 0 || line[0] == '#') return 0;

    char *fields[7];
    char *p = line;
    for (int i = 0; i < 6; i++) {
        char *colon = strchr(p, ':');
        if (!colon) return 0;
        *colon = '\0';
        fields[i] = p;
        p = colon + 1;
    }
    fields[6] = p;

    out->pw_name   = fields[0];
    out->pw_passwd = fields[1];
    out->pw_uid    = (uid_t)strtoul(fields[2], NULL, 10);
    out->pw_gid    = (gid_t)strtoul(fields[3], NULL, 10);
    out->pw_gecos  = fields[4];
    out->pw_dir    = fields[5];
    out->pw_shell  = fields[6];
    return 1;
}

struct passwd *getpwnam(const char *name) {
    if (!name || !name[0]) return NULL;
    FILE *fp = fopen("/etc/passwd", "r");
    if (fp) {
        while (fgets(g_line, sizeof(g_line), fp)) {
            if (parse_passwd_line(g_line, &g_pw) && strcmp(g_pw.pw_name, name) == 0) {
                fclose(fp);
                return &g_pw;
            }
        }
        fclose(fp);
    }
    if (strcmp(name, "root") == 0) {
        return pwd_default_root();
    }
    return NULL;
}

struct passwd *getpwuid(uid_t uid) {
    FILE *fp = fopen("/etc/passwd", "r");
    if (fp) {
        while (fgets(g_line, sizeof(g_line), fp)) {
            if (parse_passwd_line(g_line, &g_pw) && g_pw.pw_uid == uid) {
                fclose(fp);
                return &g_pw;
            }
        }
        fclose(fp);
    }
    if (uid == 0) {
        return pwd_default_root();
    }
    return NULL;
}
