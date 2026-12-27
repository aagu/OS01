// ── OS01 Shell (xv6-style + POSIX Job Control) ────────────
// Tagged-union AST + recursive-descent parser + fork/exec executor.
// Builtins: cd, pwd, echo, exit, help, jobs, fg, bg.
// Operators: |  <  >  >>  &
//
// fd 0 = /dev/tty   (inherited from init or PTY slave)
// fd 1 = /dev/tty   (text output)
// fd 2 = /dev/tty   (error output)

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>      /* exit(3) — POSIX atexit-aware exit (AAGU-4.6) */
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

// ── AST node types ────────────────────────────────────────

#define EXEC  1
#define REDIR 2
#define PIPE  3
#define BACK  4

#define MAXARGS       16
#define MAXLINE       256
#define MAX_JOBS      16
#define MAX_JOB_PROCS 8

struct cmd { int type; };

struct execcmd {
    int type;
    char *argv[MAXARGS];
    char  buf[MAXLINE];
};

struct redircmd {
    int type;
    struct cmd *cmd;
    char file[MAXLINE];
    int mode;
    int fd;
};

struct pipecmd {
    int type;
    struct cmd *left;
    struct cmd *right;
};

struct backcmd {
    int type;
    struct cmd *cmd;
};

// ── Job table ──────────────────────────────────────────────

enum job_state {
    JOB_FREE    = 0,
    JOB_RUNNING = 1,
    JOB_STOPPED = 2,
    JOB_DONE    = 3,
};

struct job {
    int   id;
    pid_t pgid;
    pid_t pids[MAX_JOB_PROCS];
    int   nprocs;
    int   alive;
    int   state;
    char  cmd[MAXLINE];
};

static struct job g_jobs[MAX_JOBS];
static int        g_interactive = 0;
static pid_t      g_shell_pgid  = 0;
static int        g_current_job_id = 0;

// ── Parser globals ─────────────────────────────────────────

static char g_line[MAXLINE];
static char g_cmdline[MAXLINE];
static int  g_pos;
static int  g_tok_type;
static char g_tok_word[MAXLINE];
static int  g_tok_ready;

// Pool allocators
static struct execcmd  execcmd_pool[8];
static struct redircmd redircmd_pool[8];
static struct pipecmd  pipecmd_pool[8];
static struct backcmd  backcmd_pool[4];
static int execcmd_n, redircmd_n, pipecmd_n, backcmd_n;

// ── Forward declarations ──────────────────────────────────

static struct cmd *parsecmd(char *s);
static void wait_for_job(struct job *j);
static void reap_background_jobs(void);

// ── Tokenizer ──────────────────────────────────────────────

static int isspace_char(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static void skip_ws(void) {
    while (g_line[g_pos] && isspace_char(g_line[g_pos]))
        g_pos++;
}

static void next_token(void) {
    skip_ws();
    char c = g_line[g_pos];
    if (c == '\0') { g_tok_type = 0; g_tok_word[0] = '\0'; return; }
    if (c == '|')  { g_tok_type = '|'; g_tok_word[0] = '|'; g_tok_word[1] = '\0'; g_pos++; return; }
    if (c == '&')  { g_tok_type = '&'; g_tok_word[0] = '&'; g_tok_word[1] = '\0'; g_pos++; return; }
    if (c == '<')  { g_tok_type = '<'; g_tok_word[0] = '<'; g_tok_word[1] = '\0'; g_pos++; return; }
    if (c == '>') {
        g_pos++;
        if (g_line[g_pos] == '>') {
            g_tok_type = '+';
            g_tok_word[0] = '>'; g_tok_word[1] = '>'; g_tok_word[2] = '\0';
            g_pos++;
        } else {
            g_tok_type = '>'; g_tok_word[0] = '>'; g_tok_word[1] = '\0';
        }
        return;
    }
    int n = 0;
    while (c && !isspace_char(c) && c != '|' && c != '&' && c != '<' && c != '>') {
        if (n < MAXLINE - 1) g_tok_word[n++] = c;
        c = g_line[++g_pos];
    }
    g_tok_word[n] = '\0';
    g_tok_type = 'a';
}

static int peek_type(void) {
    if (!g_tok_ready) { next_token(); g_tok_ready = 1; }
    return g_tok_type;
}

static void advance(void) {
    if (g_tok_ready) g_tok_ready = 0;
    else next_token();
}

// ── AST allocators ─────────────────────────────────────────

static struct execcmd *alloc_execcmd(void) {
    if (execcmd_n >= 8) return NULL;
    struct execcmd *p = &execcmd_pool[execcmd_n++];
    memset(p, 0, sizeof(*p));
    p->type = EXEC;
    return p;
}

static struct redircmd *alloc_redircmd(void) {
    if (redircmd_n >= 8) return NULL;
    struct redircmd *p = &redircmd_pool[redircmd_n++];
    memset(p, 0, sizeof(*p));
    p->type = REDIR;
    return p;
}

static struct pipecmd *alloc_pipecmd(void) {
    if (pipecmd_n >= 8) return NULL;
    struct pipecmd *p = &pipecmd_pool[pipecmd_n++];
    memset(p, 0, sizeof(*p));
    p->type = PIPE;
    return p;
}

static struct backcmd *alloc_backcmd(void) {
    if (backcmd_n >= 4) return NULL;
    struct backcmd *p = &backcmd_pool[backcmd_n++];
    memset(p, 0, sizeof(*p));
    p->type = BACK;
    return p;
}

static char *copy_str(struct execcmd *ecmd, const char *s) {
    int len = (int)strlen(s) + 1;
    char *p = ecmd->buf;
    for (int i = 0; i < MAXARGS && ecmd->argv[i]; i++) {
        char *s_end = ecmd->argv[i] + strlen(ecmd->argv[i]) + 1;
        if (s_end > p) p = s_end;
    }
    if (p + len > ecmd->buf + sizeof(ecmd->buf)) return NULL;
    memcpy(p, s, (size_t)len);
    return p;
}

// ── Parser ─────────────────────────────────────────────────

static struct cmd *parseexec(void);

static struct cmd *parseredirs(struct cmd *cmd) {
    int t;
    while ((t = peek_type()) == '<' || t == '>' || t == '+') {
        advance();
        if (peek_type() != 'a') return NULL;
        struct redircmd *rcmd = alloc_redircmd();
        if (!rcmd) return NULL;
        rcmd->cmd = cmd;
        size_t flen = strlen(g_tok_word);
        if (flen >= sizeof(rcmd->file)) flen = sizeof(rcmd->file) - 1;
        memcpy(rcmd->file, g_tok_word, flen);
        rcmd->file[flen] = '\0';
        advance();
        if (t == '<') { rcmd->mode = O_RDONLY; rcmd->fd = 0; }
        else if (t == '>') { rcmd->mode = O_WRONLY | O_CREAT | O_TRUNC; rcmd->fd = 1; }
        else { rcmd->mode = O_WRONLY | O_CREAT | O_APPEND; rcmd->fd = 1; }
        cmd = (struct cmd *)rcmd;
    }
    return cmd;
}

static struct cmd *parseexec(void) {
    struct execcmd *ecmd = alloc_execcmd();
    if (!ecmd) return NULL;
    int argc = 0;
    while (peek_type() == 'a') {
        if (argc >= MAXARGS - 1) break;
        ecmd->argv[argc] = copy_str(ecmd, g_tok_word);
        if (!ecmd->argv[argc]) break;
        argc++; advance();
    }
    ecmd->argv[argc] = NULL;
    return parseredirs((struct cmd *)ecmd);
}

static struct cmd *parsepipe(void) {
    struct cmd *cmd = parseexec();
    if (!cmd) return NULL;
    if (peek_type() == '|') {
        advance();
        struct pipecmd *pcmd = alloc_pipecmd();
        if (!pcmd) return cmd;
        pcmd->left = cmd;
        pcmd->right = parsepipe();
        if (!pcmd->right) return cmd;
        return (struct cmd *)pcmd;
    }
    return cmd;
}

static struct cmd *parseback(void) {
    struct cmd *cmd = parsepipe();
    if (!cmd) return NULL;
    if (peek_type() == '&') {
        advance();
        struct backcmd *bcmd = alloc_backcmd();
        if (!bcmd) return cmd;
        bcmd->cmd = cmd;
        return (struct cmd *)bcmd;
    }
    return cmd;
}

static struct cmd *parsecmd(char *s) {
    execcmd_n = redircmd_n = pipecmd_n = backcmd_n = 0;
    int i;
    for (i = 0; s[i] && i < MAXLINE - 1; i++) g_line[i] = s[i];
    g_line[i] = '\0';

    // Save trimmed command line for job display
    int start = 0;
    while (g_line[start] && isspace_char(g_line[start])) start++;
    int end = i;
    while (end > start && isspace_char(g_line[end - 1])) end--;
    int len = end - start;
    if (len >= MAXLINE) len = MAXLINE - 1;
    memcpy(g_cmdline, g_line + start, (size_t)len);
    g_cmdline[len] = '\0';

    g_pos = 0; g_tok_ready = 0;
    if (peek_type() == 0) return NULL;
    return parseback();
}

// ── Job table helpers ──────────────────────────────────────

static int job_id_in_use(int id) {
    for (int i = 0; i < MAX_JOBS; i++) {
        if (g_jobs[i].state != JOB_FREE && g_jobs[i].id == id)
            return 1;
    }
    return 0;
}

static struct job *job_alloc(pid_t pgid, const char *cmdline) {
    int slot = -1;
    for (int i = 0; i < MAX_JOBS; i++) {
        if (g_jobs[i].state == JOB_FREE) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return NULL;

    int id = 1;
    while (job_id_in_use(id)) id++;

    struct job *j = &g_jobs[slot];
    memset(j, 0, sizeof(*j));
    j->id = id;
    j->pgid = pgid;
    j->state = JOB_RUNNING;
    if (cmdline) {
        size_t len = strlen(cmdline);
        if (len >= sizeof(j->cmd)) len = sizeof(j->cmd) - 1;
        memcpy(j->cmd, cmdline, len);
        j->cmd[len] = '\0';
    }
    g_current_job_id = id;
    return j;
}

static void job_free(struct job *j) {
    if (!j) return;
    int old_id = j->id;
    memset(j, 0, sizeof(*j));
    j->state = JOB_FREE;
    if (g_current_job_id == old_id) {
        g_current_job_id = 0;
        for (int i = MAX_JOBS - 1; i >= 0; i--) {
            if (g_jobs[i].state == JOB_STOPPED) {
                g_current_job_id = g_jobs[i].id;
                return;
            }
        }
        for (int i = MAX_JOBS - 1; i >= 0; i--) {
            if (g_jobs[i].state == JOB_RUNNING) {
                g_current_job_id = g_jobs[i].id;
                return;
            }
        }
    }
}

static void job_add_pid(struct job *j, pid_t pid) {
    if (!j || j->nprocs >= MAX_JOB_PROCS) return;
    j->pids[j->nprocs++] = pid;
    j->alive++;
}

static struct job *job_find_by_id(int id) {
    if (id <= 0) return NULL;
    for (int i = 0; i < MAX_JOBS; i++) {
        if (g_jobs[i].state != JOB_FREE && g_jobs[i].id == id)
            return &g_jobs[i];
    }
    return NULL;
}

static struct job *job_find_by_pid(pid_t pid) {
    for (int i = 0; i < MAX_JOBS; i++) {
        if (g_jobs[i].state == JOB_FREE) continue;
        for (int k = 0; k < g_jobs[i].nprocs; k++) {
            if (g_jobs[i].pids[k] == pid)
                return &g_jobs[i];
        }
    }
    return NULL;
}

static struct job *job_find_current(void) {
    struct job *j = job_find_by_id(g_current_job_id);
    if (j) return j;
    for (int i = MAX_JOBS - 1; i >= 0; i--) {
        if (g_jobs[i].state == JOB_STOPPED) return &g_jobs[i];
    }
    for (int i = MAX_JOBS - 1; i >= 0; i--) {
        if (g_jobs[i].state == JOB_RUNNING) return &g_jobs[i];
    }
    return NULL;
}

static void job_update_status(struct job *j, pid_t pid, int status) {
    if (!j) return;
    if (WIFEXITED(status) || WIFSIGNALED(status)) {
        for (int k = 0; k < j->nprocs; k++) {
            if (j->pids[k] == pid) {
                j->pids[k] = 0;
                if (j->alive > 0) j->alive--;
                break;
            }
        }
        if (j->alive == 0) {
            j->state = JOB_DONE;
        }
    } else if (WIFSTOPPED(status)) {
        j->state = JOB_STOPPED;
        g_current_job_id = j->id;
    } else if (WIFCONTINUED(status)) {
        j->state = JOB_RUNNING;
    }
}

static void reap_background_jobs(void) {
    for (;;) {
        int st = 0;
        pid_t r = waitpid(-1, &st, WNOHANG | WUNTRACED | WCONTINUED);
        if (r <= 0) break;
        struct job *j = job_find_by_pid(r);
        if (!j) continue;
        job_update_status(j, r, st);
        if (j->state == JOB_DONE) {
            printf("[%d] Done                    %s\n", j->id, j->cmd);
            fflush(stdout);
            job_free(j);
        }
    }
}

static int parse_job_spec(const char *arg) {
    if (!arg || !arg[0]) return 0;
    if (arg[0] == '%') arg++;
    if (!arg[0]) return 0;
    int val = 0;
    for (int i = 0; arg[i]; i++) {
        if (arg[i] < '0' || arg[i] > '9') return -1;
        val = val * 10 + (arg[i] - '0');
    }
    return val;
}

// ── Signal handling ────────────────────────────────────────

static void init_job_control(void) {
    if (isatty(0) != 1) {
        g_interactive = 0;
        return;
    }
    g_interactive = 1;
    g_shell_pgid = getpid();
    (void)setpgid(0, g_shell_pgid);
    signal(SIGINT,  SIG_IGN);
    signal(SIGQUIT, SIG_IGN);
    signal(SIGTSTP, SIG_IGN);
    signal(SIGTTIN, SIG_IGN);
    signal(SIGTTOU, SIG_IGN);
    (void)tcsetpgrp(0, g_shell_pgid);
}

static void restore_child_signals(void) {
    signal(SIGINT,  SIG_DFL);
    signal(SIGQUIT, SIG_DFL);
    signal(SIGTSTP, SIG_DFL);
    signal(SIGTTIN, SIG_DFL);
    signal(SIGTTOU, SIG_DFL);
}

// ── Builtins ───────────────────────────────────────────────

static int builtin(struct execcmd *ecmd) {
    if (!ecmd->argv[0]) return 0;
    if (strcmp(ecmd->argv[0], "cd") == 0) {
        const char *dir = ecmd->argv[1] ? ecmd->argv[1] : "/";
        if (chdir(dir) < 0) printf("cd: %s: no such directory\n", dir);
        return 1;
    }
    if (strcmp(ecmd->argv[0], "pwd") == 0) {
        char cwd[256];
        if (getcwd(cwd, sizeof(cwd)) != NULL) printf("%s\n", cwd);
        return 1;
    }
    if (strcmp(ecmd->argv[0], "echo") == 0) {
        for (int i = 1; ecmd->argv[i]; i++) {
            if (i > 1) printf(" ");
            printf("%s", ecmd->argv[i]);
        }
        printf("\n");
        return 1;
    }
    if (strcmp(ecmd->argv[0], "exit") == 0) {
        exit(0);
    }
    if (strcmp(ecmd->argv[0], "jobs") == 0) {
        reap_background_jobs();
        for (int i = 0; i < MAX_JOBS; i++) {
            struct job *j = &g_jobs[i];
            if (j->state == JOB_FREE) continue;
            const char *st = (j->state == JOB_STOPPED) ? "Stopped" : "Running";
            char mark = (j->id == g_current_job_id) ? '+' : ' ';
            printf("[%d]%c %-23s %s\n", j->id, mark, st, j->cmd);
        }
        fflush(stdout);
        return 1;
    }
    if (strcmp(ecmd->argv[0], "fg") == 0) {
        reap_background_jobs();
        struct job *j = NULL;
        if (ecmd->argv[1]) {
            int id = parse_job_spec(ecmd->argv[1]);
            j = (id > 0) ? job_find_by_id(id) : NULL;
        } else {
            j = job_find_current();
        }
        if (!j) {
            printf("fg: no such job\n");
            fflush(stdout);
            return 1;
        }
        j->state = JOB_RUNNING;
        g_current_job_id = j->id;
        printf("%s\n", j->cmd);
        fflush(stdout);
        if (g_interactive) (void)tcsetpgrp(0, j->pgid);
        (void)kill(-j->pgid, SIGCONT);
        wait_for_job(j);
        return 1;
    }
    if (strcmp(ecmd->argv[0], "bg") == 0) {
        reap_background_jobs();
        struct job *j = NULL;
        if (ecmd->argv[1]) {
            int id = parse_job_spec(ecmd->argv[1]);
            j = (id > 0) ? job_find_by_id(id) : NULL;
        } else {
            j = job_find_current();
        }
        if (!j) {
            printf("bg: no such job\n");
            fflush(stdout);
            return 1;
        }
        j->state = JOB_RUNNING;
        g_current_job_id = j->id;
        (void)kill(-j->pgid, SIGCONT);
        printf("[%d]+ %s &\n", j->id, j->cmd);
        fflush(stdout);
        return 1;
    }
    if (strcmp(ecmd->argv[0], "help") == 0) {
        printf("builtins: cd pwd echo exit help jobs fg bg\n");
        printf("ops: | < > >> &\n");
        return 1;
    }
    return 0;
}

// ── Executor ───────────────────────────────────────────────

static void wait_for_job(struct job *j) {
    if (!j) return;
    if (g_interactive) (void)tcsetpgrp(0, j->pgid);

    while (j->state == JOB_RUNNING && j->alive > 0) {
        int st = 0;
        pid_t r = waitpid(-j->pgid, &st, WUNTRACED);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        job_update_status(j, r, st);
    }

    if (g_interactive) (void)tcsetpgrp(0, g_shell_pgid);

    if (j->state == JOB_STOPPED) {
        printf("\n[%d]+ Stopped                 %s\n", j->id, j->cmd);
        fflush(stdout);
    } else {
        job_free(j);
    }
}

static void exec_stage_child(struct cmd *cmd) {
    while (cmd && cmd->type == REDIR) {
        struct redircmd *rcmd = (struct redircmd *)cmd;
        int fd = open(rcmd->file, rcmd->mode, 0644);
        if (fd < 0) {
            printf("open: %s: failed\n", rcmd->file);
            _exit(1);
        }
        if (fd != rcmd->fd) {
            dup2(fd, rcmd->fd);
            close(fd);
        }
        cmd = rcmd->cmd;
    }
    if (!cmd || cmd->type != EXEC) _exit(0);
    struct execcmd *ecmd = (struct execcmd *)cmd;
    if (!ecmd->argv[0]) _exit(0);
    if (builtin(ecmd)) _exit(0);
    exec(ecmd->argv[0], ecmd->argv, NULL);
    printf("exec: %s: failed\n", ecmd->argv[0]);
    _exit(127);
}

static int flatten_pipeline(struct cmd *cmd, struct cmd **stages, int max_stages) {
    if (!cmd) return 0;
    if (cmd->type == PIPE) {
        struct pipecmd *pcmd = (struct pipecmd *)cmd;
        int n = flatten_pipeline(pcmd->left, stages, max_stages);
        n += flatten_pipeline(pcmd->right, stages + n, max_stages - n);
        return n;
    }
    if (max_stages <= 0) return 0;
    stages[0] = cmd;
    return 1;
}

static void launch_job(struct cmd *cmd) {
    if (!cmd) return;
    int is_bg = 0;
    if (cmd->type == BACK) {
        is_bg = 1;
        cmd = ((struct backcmd *)cmd)->cmd;
        if (!cmd) return;
    }

    struct cmd *stages[MAX_JOB_PROCS];
    int nstages = flatten_pipeline(cmd, stages, MAX_JOB_PROCS);
    if (nstages <= 0) return;

    // Single foreground builtin runs in the shell process directly.
    if (nstages == 1 && !is_bg && stages[0]->type == EXEC) {
        struct execcmd *ecmd = (struct execcmd *)stages[0];
        if (!ecmd->argv[0]) return;
        if (builtin(ecmd)) return;
    }

    struct job *j = job_alloc(0, g_cmdline);
    if (!j) {
        printf("sh: job table full\n");
        fflush(stdout);
        return;
    }

    pid_t pgid = 0;
    int prev_rd = -1;

    for (int i = 0; i < nstages; i++) {
        int p[2] = { -1, -1 };
        if (i < nstages - 1) {
            if (pipe(p) < 0) {
                printf("pipe failed\n");
                break;
            }
        }

        pid_t pid = fork();
        if (pid < 0) {
            printf("fork failed\n");
            if (p[0] >= 0) close(p[0]);
            if (p[1] >= 0) close(p[1]);
            break;
        }

        if (pid == 0) {
            if (g_interactive) {
                pid_t pg = (pgid != 0) ? pgid : getpid();
                (void)setpgid(0, pg);
                restore_child_signals();
            }
            if (prev_rd >= 0) {
                if (prev_rd != 0) {
                    dup2(prev_rd, 0);
                    close(prev_rd);
                }
            }
            if (i < nstages - 1) {
                close(p[0]);
                if (p[1] != 1) {
                    dup2(p[1], 1);
                    close(p[1]);
                }
            }
            exec_stage_child(stages[i]);
            _exit(127);
        }

        if (pgid == 0) {
            pgid = pid;
            j->pgid = pgid;
        }
        if (g_interactive) {
            (void)setpgid(pid, pgid);
        }
        job_add_pid(j, pid);

        if (prev_rd >= 0) close(prev_rd);
        if (i < nstages - 1) {
            close(p[1]);
            prev_rd = p[0];
        } else {
            prev_rd = -1;
        }
    }

    if (prev_rd >= 0) close(prev_rd);

    if (j->nprocs == 0) {
        job_free(j);
        return;
    }

    if (is_bg) {
        printf("[%d] %d\n", j->id, (int)j->pgid);
        fflush(stdout);
    } else {
        wait_for_job(j);
    }
}

// ── Line reader ────────────────────────────────────────────

static int readline(char *buf, int max) {
    struct termios tio;
    bool local_echo = (tcgetattr(0, &tio) == 0) && ((tio.c_lflag & ECHO) == 0);
    int n = 0;

    for (;;) {
        char ch;
        ssize_t r = read(0, &ch, 1);
        if (r == 0) {
            if (n > 0) {
                buf[n] = '\0';
                return n;
            }
            return -1;
        }
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }

        if (ch == '\n' || ch == '\r') {
            if (local_echo) write(1, "\n", 1);
            buf[n] = '\0';
            return n;
        }
        if (ch == 0x7f || ch == '\b') {
            if (n > 0) {
                n--;
                if (local_echo) write(1, "\b \b", 3);
            }
            continue;
        }
        if ((unsigned char)ch < 0x20) continue;  // ignore other control bytes
        if (n < max - 1) {
            buf[n++] = ch;
            if (local_echo) write(1, &ch, 1);
        }
    }
}

// ── Main ───────────────────────────────────────────────────

int main(void) {
    char buf[MAXLINE];
    init_job_control();
    printf("OS01 Shell\n");
    fflush(stdout);

    for (;;) {
        reap_background_jobs();
        printf("$ ");
        fflush(stdout);
        if (readline(buf, MAXLINE) < 0) break;
        reap_background_jobs();
        if (buf[0] == '\0') continue;
        struct cmd *cmd = parsecmd(buf);
        if (cmd) launch_job(cmd);
    }
    return 0;
}
