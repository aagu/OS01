#include "pkg_model.h"

#include <stdio.h>
#include <string.h>

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

void pkg_log_ring_init(pkg_log_ring_t *r) {
    if (!r) return;
    memset(r, 0, sizeof(*r));
}

static bool ranges_overlap(uint32_t a0, uint32_t a1, uint32_t b0, uint32_t b1) {
    return a0 < b1 && b0 < a1;
}

void pkg_log_ring_append(pkg_log_ring_t *r, const char *line, bool is_stderr) {
    if (!r || !line) return;
    size_t len = strlen(line);
    if (len > 511u) len = 511u;
    uint32_t need = (uint32_t)len + 1u;

    /* Wrap write_pos cleanly so each line is contiguous in buf[]. */
    if (r->write_pos + need > PKG_LOG_BUF_BYTES) {
        uint32_t old_wp = r->write_pos;
        /* Drop oldest entries residing in the tail [old_wp, PKG_LOG_BUF_BYTES). */
        while (r->count > 0u) {
            const pkg_log_line_t *e = &r->lines[r->head];
            if (e->offset >= old_wp) {
                r->head = (r->head + 1u) % PKG_LOG_MAX_LINES;
                r->count--;
            } else {
                break;
            }
        }
        r->write_pos = 0u;
    }

    uint32_t off = r->write_pos;
    uint32_t end = off + need;
    /* Drop any oldest entries whose byte range overlaps [off, off + len + 1). */
    while (r->count > 0u) {
        const pkg_log_line_t *e = &r->lines[r->head];
        uint32_t e0 = e->offset;
        uint32_t e1 = e0 + (uint32_t)e->len + 1u;
        if (ranges_overlap(e0, e1, off, end)) {
            r->head = (r->head + 1u) % PKG_LOG_MAX_LINES;
            r->count--;
        } else {
            break;
        }
    }

    if (len > 0u) memcpy(r->buf + off, line, len);
    r->buf[off + len] = '\0';
    r->write_pos = off + need;

    uint32_t slot;
    if (r->count < PKG_LOG_MAX_LINES) {
        slot = (r->head + r->count) % PKG_LOG_MAX_LINES;
        r->count++;
    } else {
        slot = r->head;
        r->head = (r->head + 1u) % PKG_LOG_MAX_LINES;
    }
    r->lines[slot].offset = off;
    r->lines[slot].len = (uint16_t)len;
    r->lines[slot].is_stderr = is_stderr ? 1u : 0u;
    r->lines[slot].reserved = 0u;
}

uint32_t pkg_log_ring_count(const pkg_log_ring_t *r) {
    return r ? r->count : 0u;
}

bool pkg_log_ring_get(const pkg_log_ring_t *r, uint32_t idx,
                      char *dst, size_t cap, bool *out_is_stderr) {
    if (!r || !dst || cap == 0u || idx >= r->count) return false;
    uint32_t slot = (r->head + idx) % PKG_LOG_MAX_LINES;
    const pkg_log_line_t *e = &r->lines[slot];
    if (e->offset + e->len >= PKG_LOG_BUF_BYTES) {
        dst[0] = '\0';
        if (out_is_stderr) *out_is_stderr = (e->is_stderr != 0u);
        return false;
    }
    size_t n = e->len;
    if (n >= cap) n = cap - 1u;
    if (n > 0u) memcpy(dst, r->buf + e->offset, n);
    dst[n] = '\0';
    if (out_is_stderr) *out_is_stderr = (e->is_stderr != 0u);
    return true;
}

void pkg_model_init(pkg_model_t *m) {
    if (!m) return;
    memset(m, 0, sizeof(*m));
    pkg_log_ring_init(&m->log);
    m->selected_idx = -1;
    copy_str(m->last_status_line, sizeof(m->last_status_line), "Ready");
    m->dirty = true;
}

void pkg_model_rebuild_filter(pkg_model_t *m) {
    if (!m) return;
    char prev_name[PKG_NAME_MAX];
    prev_name[0] = '\0';
    const pkg_item_t *cur = pkg_model_selected_item(m);
    if (cur) copy_str(prev_name, sizeof(prev_name), cur->name);

    m->filtered_count = 0u;
    int32_t restored_idx = -1;
    for (size_t i = 0; i < m->list.count; i++) {
        if (pkg_item_matches_filter(&m->list.items[i], m->filter, m->search_text)) {
            if (prev_name[0] && strcmp(m->list.items[i].name, prev_name) == 0) {
                restored_idx = (int32_t)m->filtered_count;
            }
            m->filtered[m->filtered_count++] = (uint16_t)i;
        }
    }

    if (restored_idx >= 0) {
        m->selected_idx = restored_idx;
    } else if (m->filtered_count > 0u) {
        if (m->selected_idx < 0 || (size_t)m->selected_idx >= m->filtered_count) {
            m->selected_idx = 0;
        }
    } else {
        m->selected_idx = -1;
    }
    if (m->list_scroll < 0) m->list_scroll = 0;
    if ((size_t)m->list_scroll >= m->filtered_count && m->filtered_count > 0u) {
        m->list_scroll = (int32_t)m->filtered_count - 1;
    }
    m->dirty = true;
}

const pkg_item_t *pkg_model_selected_item(const pkg_model_t *m) {
    if (!m || m->selected_idx < 0 || (size_t)m->selected_idx >= m->filtered_count) {
        return NULL;
    }
    uint16_t idx = m->filtered[m->selected_idx];
    if (idx >= m->list.count) return NULL;
    return &m->list.items[idx];
}

void pkg_model_set_filter(pkg_model_t *m, pkg_filter_t f) {
    if (!m || f >= PKG_FILTER_COUNT) return;
    if (m->filter != f) {
        m->filter = f;
        m->list_scroll = 0;
        pkg_model_rebuild_filter(m);
    }
}

void pkg_model_search_key(pkg_model_t *m, uint32_t keycode, char ascii) {
    if (!m || !m->search_focused) return;
    size_t len = strlen(m->search_text);
    if (keycode == 0x1Bu || ascii == 27) { /* Escape */
        m->search_text[0] = '\0';
        m->search_focused = false;
        pkg_model_rebuild_filter(m);
        return;
    }
    if (keycode == 0x08u || keycode == 0x7Fu || ascii == '\b' || ascii == 127) {
        if (len > 0u) {
            m->search_text[len - 1u] = '\0';
            pkg_model_rebuild_filter(m);
        }
        return;
    }
    if (ascii >= 0x20 && ascii <= 0x7E) {
        if (len + 1u < PKG_SEARCH_MAX) {
            m->search_text[len] = ascii;
            m->search_text[len + 1u] = '\0';
            pkg_model_rebuild_filter(m);
        }
    }
}

void pkg_model_select_row(pkg_model_t *m, int32_t row) {
    if (!m) return;
    if (row < 0 || (size_t)row >= m->filtered_count) return;
    m->selected_idx = row;
    m->detail_scroll = 0;
    const pkg_item_t *it = pkg_model_selected_item(m);
    if (!it) return;

    if (strcmp(m->detail_pkg_name, it->name) != 0) {
        pkg_file_list_clear(&m->detail_files);
        m->detail_loading = false;
        m->detail_pkg_name[0] = '\0';
        /* Only call ospkg files for installed / upgradable packages (Spec §4.3). */
        if ((it->status == PKG_STATUS_INSTALLED || it->status == PKG_STATUS_UPGRADABLE) &&
            !m->job_running) {
            copy_str(m->detail_pkg_name, sizeof(m->detail_pkg_name), it->name);
            m->detail_loading = true;
            pkg_model_request_job(m, PKG_JOB_FILES, it->name);
        }
    }
    m->dirty = true;
}

void pkg_model_request_job(pkg_model_t *m, pkg_job_kind_t kind, const char *pkg_name) {
    if (!m || kind == PKG_JOB_NONE) return;
    /* Single-concurrency guard: ignore mutating requests while busy */
    if (m->job_running) return;
    m->has_pending_job = true;
    m->pending_kind = kind;
    copy_str(m->pending_pkg, sizeof(m->pending_pkg), pkg_name ? pkg_name : "");
    m->dirty = true;
}

void pkg_model_open_dialog(pkg_model_t *m, pkg_dialog_kind_t dlg, const char *pkg_name) {
    if (!m || m->job_running) return;
    m->dialog = dlg;
    copy_str(m->dialog_target, sizeof(m->dialog_target), pkg_name ? pkg_name : "");
    m->dirty = true;
}

void pkg_model_dialog_confirm(pkg_model_t *m) {
    if (!m || m->dialog == PKG_DIALOG_NONE) return;
    pkg_dialog_kind_t dlg = m->dialog;
    char target[PKG_NAME_MAX];
    copy_str(target, sizeof(target), m->dialog_target);
    m->dialog = PKG_DIALOG_NONE;
    m->dialog_target[0] = '\0';

    switch (dlg) {
    case PKG_DIALOG_CONFIRM_REMOVE:
        pkg_model_request_job(m, PKG_JOB_REMOVE, target);
        break;
    case PKG_DIALOG_CONFIRM_ROLLBACK:
        pkg_model_request_job(m, PKG_JOB_ROLLBACK, "");
        break;
    case PKG_DIALOG_CONFIRM_UPGRADE_ALL:
        pkg_model_request_job(m, PKG_JOB_UPGRADE_ALL, "");
        break;
    default:
        break;
    }
    m->dirty = true;
}

void pkg_model_dialog_cancel(pkg_model_t *m) {
    if (!m) return;
    m->dialog = PKG_DIALOG_NONE;
    m->dialog_target[0] = '\0';
    m->dirty = true;
}

void pkg_model_on_proc_started(pkg_model_t *m, pkg_job_kind_t kind, const char *label) {
    if (!m) return;
    m->job_running = true;
    m->running_kind = kind;
    copy_str(m->running_label, sizeof(m->running_label), label ? label : "ospkg");
    snprintf(m->last_status_line, sizeof(m->last_status_line), "Running: %s...", m->running_label);
    char hdr[160];
    snprintf(hdr, sizeof(hdr), "$ %s", m->running_label);
    pkg_log_ring_append(&m->log, hdr, false);
    m->dirty = true;
}

void pkg_model_on_proc_line(pkg_model_t *m, const char *line, bool is_stderr) {
    if (!m || !line) return;
    pkg_log_ring_append(&m->log, line, is_stderr);
    if (is_stderr && line[0]) {
        snprintf(m->last_status_line, sizeof(m->last_status_line), "Warn: %s", line);
    }
    /* Keep scroll pinned near bottom */
    uint32_t cnt = pkg_log_ring_count(&m->log);
    if (cnt > 6u) m->log_scroll = (int32_t)(cnt - 6u);
    else m->log_scroll = 0;
    m->dirty = true;
}

void pkg_model_on_proc_done(pkg_model_t *m, pkg_job_kind_t kind,
                            const char *target_pkg, int exit_code,
                            const char *stdout_buf, uint64_t now_ms) {
    if (!m) return;
    m->job_running = false;
    m->running_kind = PKG_JOB_NONE;
    m->detail_loading = false;

    if (kind == PKG_JOB_LIST) {
        if (exit_code == PKG_OSPKG_OK) {
            pkg_parse_list_text(stdout_buf, &m->list);
            pkg_model_rebuild_filter(m);
            pkg_file_list_clear(&m->detail_files);
            m->detail_pkg_name[0] = '\0';
            const pkg_item_t *sel = pkg_model_selected_item(m);
            if (sel && (sel->status == PKG_STATUS_INSTALLED ||
                        sel->status == PKG_STATUS_UPGRADABLE)) {
                copy_str(m->detail_pkg_name, sizeof(m->detail_pkg_name), sel->name);
                m->detail_loading = true;
                pkg_model_request_job(m, PKG_JOB_FILES, sel->name);
            }
            snprintf(m->last_status_line, sizeof(m->last_status_line),
                     "Loaded %zu packages (%zu installed, %zu upgradable)",
                     m->list.count, m->list.installed_count, m->list.upgradable_count);
        } else {
            m->log_expanded = true;
            pkg_model_show_snackbar(m, pkg_exit_code_message(exit_code), true, now_ms);
            copy_str(m->last_status_line, sizeof(m->last_status_line),
                     pkg_exit_code_message(exit_code));
        }
        m->dirty = true;
        return;
    }

    if (kind == PKG_JOB_FILES) {
        if (exit_code == PKG_OSPKG_OK) {
            copy_str(m->detail_pkg_name, sizeof(m->detail_pkg_name),
                     target_pkg ? target_pkg : "");
            pkg_parse_files_text(stdout_buf, &m->detail_files);
            snprintf(m->last_status_line, sizeof(m->last_status_line),
                     "%s: %zu files", m->detail_pkg_name, m->detail_files.count);
        } else {
            pkg_file_list_clear(&m->detail_files);
            pkg_model_show_snackbar(m, pkg_exit_code_message(exit_code), true, now_ms);
        }
        m->dirty = true;
        return;
    }

    if (kind == PKG_JOB_VERIFY) {
        pkg_parse_verify_text(stdout_buf, &m->last_verify);
        m->has_verify_summary = true;
        if (exit_code == PKG_OSPKG_OK && m->last_verify.total == 0u) {
            pkg_model_show_snackbar(m, "Verify OK: all packages intact", false, now_ms);
            copy_str(m->last_status_line, sizeof(m->last_status_line),
                     "Verify OK: all packages intact");
        } else {
            char msg[128];
            snprintf(msg, sizeof(msg), "Verify found %u issue(s) (exit %d)",
                     m->last_verify.total, exit_code);
            m->log_expanded = true;
            pkg_model_show_snackbar(m, msg, true, now_ms);
            copy_str(m->last_status_line, sizeof(m->last_status_line), msg);
        }
        m->dirty = true;
        return;
    }

    /* Mutating jobs: UPDATE / INSTALL / UPGRADE / UPGRADE_ALL / REMOVE / ROLLBACK */
    (void)target_pkg;
    if (exit_code == PKG_OSPKG_OK) {
        char msg[128];
        snprintf(msg, sizeof(msg), "%s succeeded", m->running_label);
        pkg_model_show_snackbar(m, msg, false, now_ms);
        copy_str(m->last_status_line, sizeof(m->last_status_line), msg);
        /* Refresh list automatically after mutating action */
        pkg_model_request_job(m, PKG_JOB_LIST, "");
    } else {
        m->log_expanded = true;
        pkg_model_show_snackbar(m, pkg_exit_code_message(exit_code), true, now_ms);
        copy_str(m->last_status_line, sizeof(m->last_status_line),
                 pkg_exit_code_message(exit_code));
    }
    m->dirty = true;
}

void pkg_model_show_snackbar(pkg_model_t *m, const char *msg, bool is_error, uint64_t now_ms) {
    if (!m || !msg) return;
    copy_str(m->snackbar_text, sizeof(m->snackbar_text), msg);
    m->snackbar_is_error = is_error;
    m->snackbar_until_ms = now_ms + PKG_SNACKBAR_TTL_MS;
    m->dirty = true;
}

void pkg_model_tick_snackbar(pkg_model_t *m, uint64_t now_ms) {
    if (!m || m->snackbar_text[0] == '\0') return;
    if (now_ms >= m->snackbar_until_ms) {
        m->snackbar_text[0] = '\0';
        m->dirty = true;
    }
}
