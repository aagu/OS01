/*
 * user/files/files_model.c — Pure state machine for /bin/files (GUI-6F)
 */
#include "files_model.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

const files_place_t g_files_places[FILES_PLACES_COUNT] = {
    { "根目录", "/" },
    { "主目录", "/home" },
    { "配置",   "/etc" },
    { "临时",   "/tmp" },
};

static char to_lower_ascii(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (char)(c + ('a' - 'A'));
    }
    return c;
}

static bool contains_ci(const char *hay, const char *needle)
{
    if (!needle || needle[0] == '\0') {
        return true;
    }
    if (!hay) {
        return false;
    }
    size_t hlen = strlen(hay);
    size_t nlen = strlen(needle);
    if (nlen > hlen) {
        return false;
    }
    for (size_t i = 0; i + nlen <= hlen; i++) {
        size_t j = 0;
        while (j < nlen && to_lower_ascii(hay[i + j]) == to_lower_ascii(needle[j])) {
            j++;
        }
        if (j == nlen) {
            return true;
        }
    }
    return false;
}

static int cmp_str_ci(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = to_lower_ascii(*a++);
        char cb = to_lower_ascii(*b++);
        if (ca != cb) {
            return (int)(unsigned char)ca - (int)(unsigned char)cb;
        }
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static int compare_entries(const files_model_t *m, uint32_t ia, uint32_t ib)
{
    const files_entry_t *a = &m->entries[ia];
    const files_entry_t *b = &m->entries[ib];

    /* Directories always sort before non-directories. */
    int a_dir = (a->kind == FILES_KIND_DIR) ? 0 : 1;
    int b_dir = (b->kind == FILES_KIND_DIR) ? 0 : 1;
    if (a_dir != b_dir) {
        return a_dir - b_dir;
    }

    int d = 0;
    if (m->sort_mode == FILES_SORT_SIZE) {
        if (a->size < b->size) d = -1;
        else if (a->size > b->size) d = 1;
    } else if (m->sort_mode == FILES_SORT_KIND) {
        d = (int)a->kind - (int)b->kind;
    }
    if (d == 0) {
        d = cmp_str_ci(a->name, b->name);
    }
    return m->sort_desc ? -d : d;
}

void files_model_rebuild_view(files_model_t *m)
{
    if (!m) {
        return;
    }
    size_t n = 0u;
    for (size_t i = 0; i < m->entry_count; i++) {
        if (contains_ci(m->entries[i].name, m->search_query)) {
            m->visible_idx[n++] = (uint32_t)i;
        }
    }
    /* Insertion sort (entry_count <= 1024, pure C11, no global qsort state). */
    for (size_t i = 1; i < n; i++) {
        uint32_t key = m->visible_idx[i];
        size_t j = i;
        while (j > 0 && compare_entries(m, m->visible_idx[j - 1u], key) > 0) {
            m->visible_idx[j] = m->visible_idx[j - 1u];
            j--;
        }
        m->visible_idx[j] = key;
    }

    m->visible_count = n;
    if (n == 0u) {
        m->selected = -1;
        m->scroll_row = 0;
    } else {
        if (m->selected < 0) {
            m->selected = 0;
        } else if ((size_t)m->selected >= n) {
            m->selected = (int32_t)(n - 1u);
        }
        if (m->scroll_row < 0) {
            m->scroll_row = 0;
        } else if ((size_t)m->scroll_row >= n) {
            m->scroll_row = (int32_t)(n - 1u);
        }
    }
    m->dirty = true;
}

void files_model_refresh_mounts(files_model_t *m)
{
    if (!m) {
        return;
    }
    size_t cnt = 0u;
    if (files_fs_read_mounts(m->mounts, FILES_MAX_MOUNTS, &cnt) == 0) {
        m->mount_count = cnt;
    } else {
        m->mount_count = 0u;
    }
    m->dirty = true;
}

int files_model_refresh(files_model_t *m)
{
    if (!m) {
        return -EINVAL;
    }
    size_t cnt = 0u;
    int rc = files_fs_list_dir(m->cwd, m->show_hidden,
                               m->entries, FILES_MAX_ENTRIES, &cnt);
    if (rc != 0) {
        m->entry_count = 0u;
        m->visible_count = 0u;
        m->selected = -1;
        m->dirty = true;
        return rc;
    }
    m->entry_count = cnt;
    files_model_rebuild_view(m);
    return 0;
}

int files_model_open_dir(files_model_t *m, const char *dir_path, bool push_history)
{
    if (!m || !dir_path) {
        return -EINVAL;
    }
    char norm[FILES_PATH_MAX];
    int rc = files_path_normalize(dir_path, norm, sizeof(norm));
    if (rc != 0) {
        return rc;
    }

    size_t cnt = 0u;
    rc = files_fs_list_dir(norm, m->show_hidden,
                           m->entries, FILES_MAX_ENTRIES, &cnt);
    if (rc != 0) {
        return rc;
    }

    if (push_history) {
        if (m->hist_count == 0u || strcmp(m->history[m->hist_pos], norm) != 0) {
            if (m->hist_count > 0u && m->hist_pos + 1u < m->hist_count) {
                m->hist_count = m->hist_pos + 1u;
            }
            if (m->hist_count >= FILES_HISTORY_MAX) {
                memmove(&m->history[0], &m->history[1],
                        (FILES_HISTORY_MAX - 1u) * FILES_PATH_MAX);
                m->hist_count = FILES_HISTORY_MAX - 1u;
            }
            snprintf(m->history[m->hist_count], FILES_PATH_MAX, "%s", norm);
            m->hist_pos = m->hist_count;
            m->hist_count++;
        }
    }

    snprintf(m->cwd, sizeof(m->cwd), "%s", norm);
    m->entry_count = cnt;
    m->selected = (cnt > 0u) ? 0 : -1;
    m->scroll_row = 0;
    m->preview_open = false;
    m->places_drawer_open = false;
    files_model_rebuild_view(m);
    return 0;
}

void files_model_init(files_model_t *m, const char *start_dir)
{
    if (!m) {
        return;
    }
    memset(m, 0, sizeof(*m));
    m->selected = -1;

    const char *target = (start_dir && start_dir[0] != '\0') ? start_dir : "/home";
    struct stat st;
    if (stat(target, &st) != 0 || !S_ISDIR(st.st_mode)) {
        target = "/";
    }
    (void)files_model_open_dir(m, target, true);
    files_model_refresh_mounts(m);
}

bool files_model_go_back(files_model_t *m)
{
    if (!m || m->hist_pos == 0u) {
        return false;
    }
    uint32_t prev = m->hist_pos - 1u;
    if (files_model_open_dir(m, m->history[prev], false) == 0) {
        m->hist_pos = prev;
        return true;
    }
    return false;
}

bool files_model_go_up(files_model_t *m)
{
    if (!m || strcmp(m->cwd, "/") == 0) {
        return false;
    }
    char parent[FILES_PATH_MAX];
    if (files_path_parent(m->cwd, parent, sizeof(parent)) != 0) {
        return false;
    }
    return files_model_open_dir(m, parent, true) == 0;
}

const files_entry_t *files_model_selected_entry(const files_model_t *m)
{
    if (!m || m->selected < 0 || (size_t)m->selected >= m->visible_count) {
        return NULL;
    }
    return &m->entries[m->visible_idx[m->selected]];
}

void files_model_ensure_visible(files_model_t *m)
{
    if (!m || m->selected < 0 || m->visible_rows <= 0) {
        return;
    }
    if (m->selected < m->scroll_row) {
        m->scroll_row = m->selected;
    } else if (m->selected >= m->scroll_row + m->visible_rows) {
        m->scroll_row = m->selected - m->visible_rows + 1;
    }
    if (m->scroll_row < 0) {
        m->scroll_row = 0;
    }
}

void files_model_select(files_model_t *m, int32_t vis_idx)
{
    if (!m || m->visible_count == 0u) {
        return;
    }
    if (vis_idx < 0) vis_idx = 0;
    if ((size_t)vis_idx >= m->visible_count) {
        vis_idx = (int32_t)(m->visible_count - 1u);
    }
    int32_t old_scroll = m->scroll_row;
    bool changed = (m->selected != vis_idx);
    m->selected = vis_idx;
    files_model_ensure_visible(m);
    if (changed || m->scroll_row != old_scroll) {
        m->dirty = true;
    }
}

void files_model_show_snackbar(files_model_t *m, const char *msg, uint64_t now_ms)
{
    if (!m || !msg) {
        return;
    }
    snprintf(m->snackbar_msg, sizeof(m->snackbar_msg), "%s", msg);
    m->snackbar_visible = true;
    m->snackbar_expire_ms = now_ms + 3000ULL;
    m->dirty = true;
}

void files_model_tick(files_model_t *m, uint64_t now_ms)
{
    if (!m) {
        return;
    }
    if (m->snackbar_visible && now_ms >= m->snackbar_expire_ms) {
        m->snackbar_visible = false;
        m->dirty = true;
    }
}

void files_model_activate_selected(files_model_t *m, uint64_t now_ms)
{
    const files_entry_t *ent = files_model_selected_entry(m);
    if (!ent) {
        return;
    }
    char full[FILES_PATH_MAX];
    if (files_path_join(m->cwd, ent->name, full, sizeof(full)) != 0) {
        files_model_show_snackbar(m, "路径过长", now_ms);
        return;
    }

    if (ent->kind == FILES_KIND_DIR) {
        int rc = files_model_open_dir(m, full, true);
        if (rc != 0) {
            files_model_show_snackbar(m, "无法打开目录", now_ms);
        }
        return;
    }

    /* Regular file / symlink / other: open read-only preview/metadata panel. */
    m->preview_entry = *ent;
    int rc = files_fs_read_preview(full, &m->preview);
    if (rc != 0) {
        files_model_show_snackbar(m, "无法读取文件预览", now_ms);
        return;
    }
    m->preview_open = true;
    m->dirty = true;
}

void files_model_open_dialog(files_model_t *m, files_dialog_kind_t kind)
{
    if (!m) {
        return;
    }
    const files_entry_t *ent = files_model_selected_entry(m);
    if ((kind == FILES_DIALOG_RENAME || kind == FILES_DIALOG_DELETE) && !ent) {
        return;
    }
    m->dialog_kind = kind;
    m->search_focused = false;
    m->dialog_input[0] = '\0';
    m->dialog_target[0] = '\0';
    if (ent && (kind == FILES_DIALOG_RENAME || kind == FILES_DIALOG_DELETE)) {
        snprintf(m->dialog_target, sizeof(m->dialog_target), "%s", ent->name);
        if (kind == FILES_DIALOG_RENAME) {
            snprintf(m->dialog_input, sizeof(m->dialog_input), "%s", ent->name);
        }
    }
    m->dirty = true;
}

void files_model_close_dialog(files_model_t *m)
{
    if (!m) {
        return;
    }
    m->dialog_kind = FILES_DIALOG_NONE;
    m->dialog_input[0] = '\0';
    m->dialog_target[0] = '\0';
    m->dirty = true;
}

int files_model_confirm_dialog(files_model_t *m, uint64_t now_ms)
{
    if (!m || m->dialog_kind == FILES_DIALOG_NONE) {
        return 0;
    }
    int rc = 0;
    files_dialog_kind_t kind = m->dialog_kind;
    char input_copy[FILES_INPUT_MAX];
    char target_copy[FILES_NAME_MAX];
    snprintf(input_copy, sizeof(input_copy), "%s", m->dialog_input);
    snprintf(target_copy, sizeof(target_copy), "%s", m->dialog_target);
    files_model_close_dialog(m);

    if (kind == FILES_DIALOG_MKDIR) {
        rc = files_fs_mkdir(m->cwd, input_copy);
        if (rc == 0) {
            (void)files_model_refresh(m);
            for (size_t i = 0; i < m->visible_count; i++) {
                if (strcmp(m->entries[m->visible_idx[i]].name, input_copy) == 0) {
                    m->selected = (int32_t)i;
                    files_model_ensure_visible(m);
                    break;
                }
            }
            files_model_show_snackbar(m, "已创建目录", now_ms);
        } else {
            files_model_show_snackbar(m, (rc == -EEXIST) ? "目录已存在" : "创建目录失败", now_ms);
        }
    } else if (kind == FILES_DIALOG_RENAME) {
        rc = files_fs_rename(m->cwd, target_copy, input_copy);
        if (rc == 0) {
            (void)files_model_refresh(m);
            files_model_show_snackbar(m, "已重命名", now_ms);
        } else {
            files_model_show_snackbar(m, (rc == -EEXIST) ? "目标名称已存在" : "重命名失败", now_ms);
        }
    } else if (kind == FILES_DIALOG_DELETE) {
        char full[FILES_PATH_MAX];
        rc = files_path_join(m->cwd, target_copy, full, sizeof(full));
        if (rc == 0) {
            /* files_fs_delete determines entry type via lstat(). */
            rc = files_fs_delete(full, false);
        }
        if (rc == 0) {
            m->preview_open = false;
            (void)files_model_refresh(m);
            files_model_show_snackbar(m, "已删除", now_ms);
        } else if (rc == -ENOTEMPTY) {
            files_model_show_snackbar(m, "目录非空，请在终端中处理", now_ms);
        } else {
            files_model_show_snackbar(m, "删除失败", now_ms);
        }
    }
    return rc;
}

void files_model_stage_clipboard(files_model_t *m, files_clip_mode_t mode, uint64_t now_ms)
{
    const files_entry_t *ent = files_model_selected_entry(m);
    if (!ent) {
        return;
    }
    char full[FILES_PATH_MAX];
    if (files_path_join(m->cwd, ent->name, full, sizeof(full)) != 0) {
        files_model_show_snackbar(m, "路径过长", now_ms);
        return;
    }
    m->clip_mode = mode;
    snprintf(m->clip_src_path, sizeof(m->clip_src_path), "%s", full);
    snprintf(m->clip_src_name, sizeof(m->clip_src_name), "%s", ent->name);
    files_model_show_snackbar(m, (mode == FILES_CLIP_COPY) ? "已加入复制队列" : "已加入剪切队列", now_ms);
}

int files_model_paste(files_model_t *m, uint64_t now_ms)
{
    if (!m || m->clip_mode == FILES_CLIP_NONE) {
        return 0;
    }
    int rc;
    if (m->clip_mode == FILES_CLIP_COPY) {
        rc = files_fs_copy_file(m->clip_src_path, m->cwd, m->clip_src_name);
        if (rc == 0) {
            (void)files_model_refresh(m);
            files_model_show_snackbar(m, "已复制文件", now_ms);
        } else if (rc == -ENOTSUP) {
            files_model_show_snackbar(m, "仅支持复制普通文件", now_ms);
        } else if (rc == -EEXIST) {
            files_model_show_snackbar(m, "目标文件已存在", now_ms);
        } else {
            files_model_show_snackbar(m, "复制失败", now_ms);
        }
    } else {
        rc = files_fs_move_entry(m->clip_src_path, m->cwd, m->clip_src_name);
        if (rc == 0) {
            m->clip_mode = FILES_CLIP_NONE;
            m->clip_src_path[0] = '\0';
            m->clip_src_name[0] = '\0';
            (void)files_model_refresh(m);
            files_model_show_snackbar(m, "已移动", now_ms);
        } else if (rc == -EEXIST) {
            files_model_show_snackbar(m, "目标名称已存在", now_ms);
        } else {
            files_model_show_snackbar(m, "移动失败", now_ms);
        }
    }
    return rc;
}

void files_model_request_copy_path(files_model_t *m, uint64_t now_ms)
{
    if (!m) {
        return;
    }
    const files_entry_t *ent = files_model_selected_entry(m);
    if (ent) {
        if (files_path_join(m->cwd, ent->name, m->wm_clip_text, sizeof(m->wm_clip_text)) != 0) {
            files_model_show_snackbar(m, "路径过长", now_ms);
            return;
        }
    } else {
        snprintf(m->wm_clip_text, sizeof(m->wm_clip_text), "%s", m->cwd);
    }
    m->want_wm_clip_copy = true;
    files_model_show_snackbar(m, "已复制路径", now_ms);
}

void files_model_request_open_terminal(files_model_t *m)
{
    if (!m) {
        return;
    }
    m->want_open_terminal = true;
    m->dirty = true;
}

bool files_model_cwd_under(const char *cwd, const char *mountpoint)
{
    if (!cwd || !mountpoint || mountpoint[0] == '\0') {
        return false;
    }
    if (strcmp(mountpoint, "/") == 0) {
        return cwd[0] == '/';
    }
    size_t tlen = strlen(mountpoint);
    return strcmp(cwd, mountpoint) == 0 ||
           (strncmp(cwd, mountpoint, tlen) == 0 && cwd[tlen] == '/');
}

int files_model_unmount(files_model_t *m, size_t mount_idx, uint64_t now_ms)
{
    if (!m || mount_idx >= m->mount_count) {
        return -EINVAL;
    }
    char target[FILES_PATH_MAX];
    snprintf(target, sizeof(target), "%s", m->mounts[mount_idx].mountpoint);
    int rc = files_fs_unmount(target);
    if (rc == 0) {
        if (files_model_cwd_under(m->cwd, target)) {
            (void)files_model_open_dir(m, "/", true);
        }
        files_model_refresh_mounts(m);
        files_model_show_snackbar(m, "已卸载设备", now_ms);
    } else {
        char msg[FILES_SNACKBAR_MAX];
        snprintf(msg, sizeof(msg), "卸载失败: %s", strerror(-rc));
        files_model_show_snackbar(m, msg, now_ms);
    }
    return rc;
}

static bool edit_ascii_line(char *buf, size_t cap, uint32_t keycode,
                            uint32_t modifiers, uint32_t codepoint)
{
    if (keycode == FILES_KEY_BACKSPACE) {
        size_t len = strlen(buf);
        if (len > 0u) {
            buf[len - 1u] = '\0';
            return true;
        }
        return false;
    }
    if ((modifiers & (FILES_MOD_CTRL_MASK | FILES_MOD_ALT_MASK)) != 0u) {
        return false;
    }
    if (codepoint >= 0x20u && codepoint <= 0x7Eu) {
        size_t len = strlen(buf);
        if (len + 1u < cap) {
            buf[len] = (char)codepoint;
            buf[len + 1u] = '\0';
            return true;
        }
    }
    return false;
}

bool files_model_handle_key(files_model_t *m, uint32_t keycode,
                            uint32_t modifiers, uint32_t codepoint,
                            bool pressed, uint64_t now_ms)
{
    if (!m || !pressed) {
        return false;
    }

    /* 1. Modal dialog captures all keyboard input. */
    if (m->dialog_kind != FILES_DIALOG_NONE) {
        if (keycode == FILES_KEY_ESC) {
            files_model_close_dialog(m);
            return true;
        }
        if (keycode == FILES_KEY_ENTER) {
            (void)files_model_confirm_dialog(m, now_ms);
            return true;
        }
        if (m->dialog_kind == FILES_DIALOG_MKDIR || m->dialog_kind == FILES_DIALOG_RENAME) {
            if (edit_ascii_line(m->dialog_input, sizeof(m->dialog_input),
                                keycode, modifiers, codepoint)) {
                m->dirty = true;
                return true;
            }
        }
        return false;
    }

    /* 2. Search bar focused captures typing, Backspace, Esc, Enter. */
    if (m->search_focused) {
        if (keycode == FILES_KEY_ESC) {
            if (m->search_query[0] != '\0') {
                m->search_query[0] = '\0';
                files_model_rebuild_view(m);
            } else {
                m->search_focused = false;
                m->dirty = true;
            }
            return true;
        }
        if (keycode == FILES_KEY_ENTER) {
            m->search_focused = false;
            m->dirty = true;
            return true;
        }
        if (edit_ascii_line(m->search_query, sizeof(m->search_query),
                            keycode, modifiers, codepoint)) {
            files_model_rebuild_view(m);
            return true;
        }
        return false;
    }

    bool ctrl  = (modifiers & FILES_MOD_CTRL_MASK) != 0u;
    bool shift = (modifiers & FILES_MOD_SHIFT_MASK) != 0u;

    /* 3. Shortcuts */
    if (ctrl && shift && keycode == FILES_KEY_N) {
        files_model_open_dialog(m, FILES_DIALOG_MKDIR);
        return true;
    }
    if (ctrl && shift && keycode == FILES_KEY_C) {
        files_model_request_copy_path(m, now_ms);
        return true;
    }
    if (ctrl && !shift && keycode == FILES_KEY_C) {
        files_model_stage_clipboard(m, FILES_CLIP_COPY, now_ms);
        return true;
    }
    if (ctrl && !shift && keycode == FILES_KEY_X) {
        files_model_stage_clipboard(m, FILES_CLIP_CUT, now_ms);
        return true;
    }
    if (ctrl && !shift && keycode == FILES_KEY_V) {
        (void)files_model_paste(m, now_ms);
        return true;
    }
    if (ctrl && !shift && keycode == FILES_KEY_H) {
        m->show_hidden = !m->show_hidden;
        (void)files_model_refresh(m);
        return true;
    }
    if (ctrl && !shift && keycode == FILES_KEY_T) {
        files_model_request_open_terminal(m);
        return true;
    }
    if (keycode == FILES_KEY_F2) {
        files_model_open_dialog(m, FILES_DIALOG_RENAME);
        return true;
    }
    if (keycode == FILES_KEY_DELETE) {
        files_model_open_dialog(m, FILES_DIALOG_DELETE);
        return true;
    }

    /* 4. List navigation */
    if (keycode == FILES_KEY_ESC && m->preview_open) {
        m->preview_open = false;
        m->dirty = true;
        return true;
    }
    if (keycode == FILES_KEY_BACKSPACE && !m->search_focused) {
        return files_model_go_up(m);
    }
    if (keycode == FILES_KEY_ENTER) {
        files_model_activate_selected(m, now_ms);
        return true;
    }
    if (keycode == FILES_KEY_UP && m->visible_count > 0u) {
        files_model_select(m, m->selected - 1);
        return true;
    }
    if (keycode == FILES_KEY_DOWN && m->visible_count > 0u) {
        files_model_select(m, m->selected + 1);
        return true;
    }
    if (keycode == FILES_KEY_PAGEUP && m->visible_count > 0u) {
        files_model_select(m, m->selected - 8);
        return true;
    }
    if (keycode == FILES_KEY_PAGEDOWN && m->visible_count > 0u) {
        files_model_select(m, m->selected + 8);
        return true;
    }

    return false;
}
