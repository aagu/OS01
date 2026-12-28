/*
 * user/settings/settings_model.c — State machine & async job runner for /bin/settings (GUI-6G)
 */
#include "settings_model.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void settings_model_init(settings_model_t *m, const settings_cli_config_t *cli)
{
    if (!m) return;
    memset(m, 0, sizeof(*m));
    m->job.pid = -1;
    m->job.pipe_fd = -1;
    m->section = cli ? cli->initial_section : SETTINGS_SEC_APPEARANCE;

    if (cli && cli->config_explicit && cli->config_path[0] != '\0') {
        snprintf(m->config_path, sizeof(m->config_path), "%s", cli->config_path);
    } else {
        snprintf(m->config_path, sizeof(m->config_path), "%s", desktop_config_default_path());
    }

    (void)desktop_config_load(m->config_path, &m->cfg);
    if (cli) {
        if (cli->scale_explicit) m->cfg.scale_pct = cli->scale_pct;
        if (cli->seed_explicit) m->cfg.theme_seed = (uint32_t)cli->seed;
        if (cli->dark_explicit) m->cfg.dark_mode = cli->dark_mode;
    }

    /* Seed default display modes until live `setres -l` completes */
    static const sys_display_mode_t fallback_modes[] = {
        { 800u, 600u }, { 1024u, 768u }, { 1280u, 720u }, { 1920u, 1080u }
    };
    m->display_modes.count = 4u;
    for (size_t i = 0; i < 4u; i++) {
        m->display_modes.modes[i] = fallback_modes[i];
    }
    m->display_modes.current_w = 1280u;
    m->display_modes.current_h = 720u;
    m->display_modes.has_current = true;

    m->dirty = true;
}

void settings_model_shutdown(settings_model_t *m)
{
    if (!m) return;
    if (m->job.pipe_fd >= 0) {
        close(m->job.pipe_fd);
        m->job.pipe_fd = -1;
    }
    if (m->job.pid > 0) {
        int st = 0;
        pid_t w = -1;
        for (int i = 0; i < 20; i++) {
            w = waitpid(m->job.pid, &st, WNOHANG);
            if (w == m->job.pid || (w < 0 && errno != EINTR)) {
                break;
            }
            if (i == 0 && w == 0) {
                (void)kill(m->job.pid, SIGTERM);
            }
            struct timespec ts = { 0, 10000000l }; /* 10 ms */
            (void)nanosleep(&ts, NULL);
        }
        if (w == 0) {
            (void)kill(m->job.pid, SIGKILL);
            do {
                w = waitpid(m->job.pid, &st, 0);
            } while (w < 0 && errno == EINTR);
        }
        m->job.pid = -1;
    }
    m->job.active = false;
}

void settings_model_refresh_system(settings_model_t *m,
                                   const char *proc_root,
                                   const char *wallpaper_dir)
{
    if (!m) return;
    sys_service_read_sysinfo(&m->sysinfo);
    m->ssh = sys_service_probe_ssh_in(proc_root);
    m->mount_count = sys_service_list_external_mounts(m->mounts, SYS_SVC_MAX_MOUNTS);
    m->wallpaper_count = sys_service_list_wallpapers(wallpaper_dir,
                                                     m->wallpapers,
                                                     SYS_SVC_MAX_WALLPAPERS);
    m->dirty = true;
}

void settings_model_set_section(settings_model_t *m, settings_section_t sec)
{
    if (!m || sec >= SETTINGS_SEC_COUNT) return;
    if (m->section != sec) {
        m->section = sec;
        m->confirm = SETTINGS_CONFIRM_NONE;
        m->dirty = true;
    }
}

void settings_model_show_snackbar(settings_model_t *m, const char *text, uint64_t now_ms)
{
    if (!m || !text) return;
    snprintf(m->snackbar, sizeof(m->snackbar), "%s", text);
    m->snackbar_visible = true;
    m->snackbar_expire_ms = now_ms + SETTINGS_SNACKBAR_MS;
    m->dirty = true;
}

void settings_model_tick(settings_model_t *m, uint64_t now_ms)
{
    if (!m) return;
    (void)settings_model_poll_job(m, now_ms);
    if (m->snackbar_visible && now_ms >= m->snackbar_expire_ms) {
        m->snackbar_visible = false;
        m->dirty = true;
    }
}

static int save_cfg_with_feedback(settings_model_t *m, const char *ok_msg, uint64_t now_ms)
{
    int rc = desktop_config_save(m->config_path, &m->cfg);
    if (rc == 0) {
        if (ok_msg) settings_model_show_snackbar(m, ok_msg, now_ms);
    } else {
        settings_model_show_snackbar(m, "Failed to save desktop config", now_ms);
    }
    m->dirty = true;
    return rc;
}

int settings_model_set_seed(settings_model_t *m, uint32_t seed, uint64_t now_ms)
{
    if (!m || seed > 3u) return -1;
    m->cfg.theme_seed = seed;
    char msg[64];
    snprintf(msg, sizeof(msg), "Theme seed: %s", desktop_config_seed_to_str(seed));
    return save_cfg_with_feedback(m, msg, now_ms);
}

int settings_model_toggle_dark(settings_model_t *m, uint64_t now_ms)
{
    if (!m) return -1;
    m->cfg.dark_mode = !m->cfg.dark_mode;
    return save_cfg_with_feedback(m, m->cfg.dark_mode ? "Dark mode enabled" : "Light mode enabled", now_ms);
}

int settings_model_set_focus_ring(settings_model_t *m, uint8_t dp, uint64_t now_ms)
{
    if (!m || dp > 2u) return -1;
    m->cfg.focus_ring_dp = dp;
    char msg[64];
    snprintf(msg, sizeof(msg), "Focus ring: %u dp", (unsigned)dp);
    return save_cfg_with_feedback(m, msg, now_ms);
}

int settings_model_select_wallpaper(settings_model_t *m, const char *path, uint64_t now_ms)
{
    if (!m || !path || path[0] == '\0') return -1;
    if (strcmp(path, "none") != 0 && path[0] != '/') return -1;
    snprintf(m->cfg.wallpaper, sizeof(m->cfg.wallpaper), "%s", path);
    return save_cfg_with_feedback(m, "Wallpaper updated", now_ms);
}

int settings_model_set_scale(settings_model_t *m, uint32_t scale_pct, uint64_t now_ms)
{
    if (!m || !desktop_config_scale_is_valid(scale_pct)) return -1;
    m->cfg.scale_pct = scale_pct;
    int rc = save_cfg_with_feedback(m, NULL, now_ms);

    if (m->cfg.tty_sync) {
        m->pending_wm_scale = true;
        m->pending_wm_scale_pct = scale_pct;
        char pct_str[16];
        snprintf(pct_str, sizeof(pct_str), "%u", (unsigned)scale_pct);
        char *const argv[] = { "/bin/setscale", pct_str, "--all", NULL };
        (void)settings_model_start_job(m, SETTINGS_JOB_SETSCALE, "setscale --all", argv, now_ms);
    } else {
        m->pending_wm_scale = true;
        m->pending_wm_scale_pct = scale_pct;
        char msg[64];
        snprintf(msg, sizeof(msg), "Scale set to %u%%", (unsigned)scale_pct);
        settings_model_show_snackbar(m, msg, now_ms);
    }
    return rc;
}

int settings_model_toggle_tty_sync(settings_model_t *m, uint64_t now_ms)
{
    if (!m) return -1;
    m->cfg.tty_sync = !m->cfg.tty_sync;
    return save_cfg_with_feedback(m,
                                  m->cfg.tty_sync ? "GUI + TTY scale sync ON" : "GUI-only scale mode",
                                  now_ms);
}

int settings_model_apply_resolution(settings_model_t *m, uint32_t w, uint32_t h, uint64_t now_ms)
{
    if (!m || w < 320u || h < 200u) return -1;
    char mode_str[32];
    snprintf(mode_str, sizeof(mode_str), "%ux%u", (unsigned)w, (unsigned)h);
    char *const argv[] = { "/bin/setres", mode_str, NULL };
    return settings_model_start_job(m, SETTINGS_JOB_SETRES_APPLY, "setres", argv, now_ms);
}

int settings_model_probe_resolutions(settings_model_t *m, uint64_t now_ms)
{
    if (!m) return -1;
    char *const argv[] = { "/bin/setres", "-l", NULL };
    return settings_model_start_job(m, SETTINGS_JOB_SETRES_LIST, "setres -l", argv, now_ms);
}

static bool binary_exists(const char *path)
{
    struct stat st;
    return path && path[0] != '\0' && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

int settings_model_toggle_ssh(settings_model_t *m, const char *dropbear_bin, uint64_t now_ms)
{
    if (!m) return -1;
    const char *bin = (dropbear_bin && dropbear_bin[0] != '\0') ? dropbear_bin : "/bin/dropbear";
    if (m->ssh.running && m->ssh.pid > 1) {
        if (sys_service_stop_ssh(m->ssh.pid) == 0) {
            m->ssh.running = false;
            m->ssh.pid = 0;
            settings_model_show_snackbar(m, "SSH service stopped", now_ms);
            return 0;
        }
        settings_model_show_snackbar(m, "Failed to stop SSH service", now_ms);
        return -1;
    }
    if (!binary_exists(bin)) {
        settings_model_show_snackbar(m, "SSH binary not installed (/bin/dropbear)", now_ms);
        return -1;
    }
    if (sys_service_start_ssh(bin) == 0) {
        m->ssh = sys_service_probe_ssh();
        if (!m->ssh.running) {
            m->ssh.running = true;
        }
        settings_model_show_snackbar(m, "SSH service started", now_ms);
        return 0;
    }
    settings_model_show_snackbar(m, "Failed to start SSH service", now_ms);
    return -1;
}

int settings_model_run_bugreport(settings_model_t *m, uint64_t now_ms)
{
    if (!m) return -1;
    char *const argv[] = { "/bin/bugreport", NULL };
    return settings_model_start_job(m, SETTINGS_JOB_BUGREPORT, "bugreport", argv, now_ms);
}

void settings_model_request_confirm(settings_model_t *m, settings_confirm_kind_t kind)
{
    if (!m) return;
    m->confirm = kind;
    m->dirty = true;
}

void settings_model_cancel_confirm(settings_model_t *m)
{
    if (!m) return;
    m->confirm = SETTINGS_CONFIRM_NONE;
    m->dirty = true;
}

int settings_model_accept_confirm(settings_model_t *m, uint64_t now_ms)
{
    if (!m || m->confirm == SETTINGS_CONFIRM_NONE) return -1;
    const char *bin = (m->confirm == SETTINGS_CONFIRM_REBOOT) ? "/bin/reboot" : "/bin/poweroff";
    const char *lbl = (m->confirm == SETTINGS_CONFIRM_REBOOT) ? "reboot" : "poweroff";
    m->confirm = SETTINGS_CONFIRM_NONE;
    m->dirty = true;

    if (!binary_exists(bin)) {
        char msg[SETTINGS_SNACKBAR_MAX];
        snprintf(msg, sizeof(msg), "%s unavailable (%s)", lbl, bin);
        settings_model_show_snackbar(m, msg, now_ms);
        return -1;
    }
    char *const argv[] = { (char *)bin, NULL };
    return settings_model_start_job(m, SETTINGS_JOB_CUSTOM, lbl, argv, now_ms);
}

int settings_model_start_job(settings_model_t *m,
                             settings_job_kind_t kind,
                             const char *label,
                             char *const argv[],
                             uint64_t now_ms)
{
    if (!m || !argv || !argv[0]) return -1;
    if (m->job.active) {
        settings_model_show_snackbar(m, "Another command is still running", now_ms);
        return -1;
    }

    int pfd[2];
    if (pipe(pfd) != 0) {
        settings_model_show_snackbar(m, "Failed to create command pipe", now_ms);
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        settings_model_show_snackbar(m, "Failed to spawn command", now_ms);
        return -1;
    }
    if (pid == 0) {
        close(pfd[0]);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            if (dup2(devnull, STDIN_FILENO) < 0) _exit(126);
            if (devnull > 2) close(devnull);
        }
        if (dup2(pfd[1], STDOUT_FILENO) < 0) _exit(126);
        if (dup2(pfd[1], STDERR_FILENO) < 0) _exit(126);
        if (pfd[1] > 2) close(pfd[1]);
        long max_fd = 256;
#ifdef _SC_OPEN_MAX
        long sc_max = sysconf(_SC_OPEN_MAX);
        if (sc_max > 0) {
            max_fd = (sc_max > 1024) ? 1024 : sc_max;
        }
#endif
        for (int fd = 3; fd < (int)max_fd; fd++) {
            (void)close(fd);
        }
        execv(argv[0], argv);
        _exit(127);
    }

    close(pfd[1]);
    int fl = fcntl(pfd[0], F_GETFL, 0);
    if (fl >= 0) {
        (void)fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);
    }
    (void)fcntl(pfd[0], F_SETFD, FD_CLOEXEC);

    memset(&m->job, 0, sizeof(m->job));
    m->job.active = true;
    m->job.kind = kind;
    m->job.pid = pid;
    m->job.pipe_fd = pfd[0];
    snprintf(m->job.label, sizeof(m->job.label), "%s", label ? label : argv[0]);
    m->dirty = true;
    return 0;
}

bool settings_model_poll_job(settings_model_t *m, uint64_t now_ms)
{
    if (!m || !m->job.active) return false;

    if (m->job.pipe_fd >= 0) {
        for (;;) {
            if (m->job.output_len + 1u >= sizeof(m->job.output)) {
                char discard[128];
                ssize_t r = read(m->job.pipe_fd, discard, sizeof(discard));
                if (r > 0) continue;
                if (r < 0 && errno == EINTR) continue;
#ifdef EWOULDBLOCK
                if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
#else
                if (r == 0 || (r < 0 && errno != EAGAIN)) {
#endif
                    close(m->job.pipe_fd);
                    m->job.pipe_fd = -1;
                }
                break;
            }
            ssize_t r = read(m->job.pipe_fd,
                             m->job.output + m->job.output_len,
                             sizeof(m->job.output) - 1u - m->job.output_len);
            if (r > 0) {
                m->job.output_len += (size_t)r;
                m->job.output[m->job.output_len] = '\0';
            } else if (r < 0 && errno == EINTR) {
                continue;
            } else {
#ifdef EWOULDBLOCK
                if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
#else
                if (r == 0 || (r < 0 && errno != EAGAIN)) {
#endif
                    close(m->job.pipe_fd);
                    m->job.pipe_fd = -1;
                }
                break;
            }
        }
    }

    int status = 0;
    pid_t w;
    do {
        w = waitpid(m->job.pid, &status, WNOHANG);
    } while (w < 0 && errno == EINTR);
    if (w == 0) {
        return false;
    }
    if (w < 0) {
        if (m->job.pipe_fd >= 0) {
            close(m->job.pipe_fd);
            m->job.pipe_fd = -1;
        }
        m->job.active = false;
        m->job.pid = -1;
        m->job.last_failed = true;
        m->job.last_exit_code = -1;
        char msg[SETTINGS_SNACKBAR_MAX];
        snprintf(msg, sizeof(msg), "%s lost child process", m->job.label);
        settings_model_show_snackbar(m, msg, now_ms);
        m->dirty = true;
        return true;
    }

    if (m->job.pipe_fd >= 0) {
        /* Drain any remaining bytes after child exit */
        while (m->job.output_len + 1u < sizeof(m->job.output)) {
            ssize_t r = read(m->job.pipe_fd,
                             m->job.output + m->job.output_len,
                             sizeof(m->job.output) - 1u - m->job.output_len);
            if (r > 0) {
                m->job.output_len += (size_t)r;
                m->job.output[m->job.output_len] = '\0';
            } else if (r < 0 && errno == EINTR) {
                continue;
            } else {
                break;
            }
        }
        close(m->job.pipe_fd);
        m->job.pipe_fd = -1;
    }

    int code = WIFEXITED(status) ? WEXITSTATUS(status)
             : (WIFSIGNALED(status) ? (128 + WTERMSIG(status)) : 128);
    m->job.last_exit_code = code;
    m->job.last_failed = (code != 0);
    m->job.active = false;
    m->job.pid = -1;

    if (code == 0) {
        if (m->job.kind == SETTINGS_JOB_SETRES_LIST && m->job.output_len > 0u) {
            sys_display_modes_t parsed;
            sys_service_parse_setres_list(m->job.output, &parsed);
            if (parsed.count > 0u) {
                m->display_modes = parsed;
            }
        }
        char msg[SETTINGS_SNACKBAR_MAX];
        snprintf(msg, sizeof(msg), "%s completed", m->job.label);
        settings_model_show_snackbar(m, msg, now_ms);
    } else {
        char msg[SETTINGS_SNACKBAR_MAX];
        snprintf(msg, sizeof(msg), "%s failed (exit %d)", m->job.label, code);
        settings_model_show_snackbar(m, msg, now_ms);
    }

    m->dirty = true;
    return true;
}
