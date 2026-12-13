/* user/test_gui_fault/test_gui_fault.c — Fault injection tool for GUI QEMU suite */

#include <gui/gui.h>
#include <gui_assert.h>
#include <gui_platform_private.h>
#include <gui_pool_private.h>
#include <gfx.h>

#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef enum {
    FAULT_MODE_NONE = 0,
    FAULT_MODE_HOLD,
    FAULT_MODE_OOM,
} fault_mode_t;

int main(int argc, char *argv[])
{
    fault_mode_t mode = FAULT_MODE_NONE;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--hold") == 0 || strcmp(argv[i], "hold") == 0) {
            mode = FAULT_MODE_HOLD;
        } else if (strcmp(argv[i], "--oom") == 0 || strcmp(argv[i], "oom") == 0) {
            mode = FAULT_MODE_OOM;
        }
    }

    if (mode == FAULT_MODE_NONE) {
        fprintf(stderr, "Usage: %s --hold | --oom\n", argv[0]);
        return 1;
    }

    gui_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.mode = GUI_MODE_ONSCREEN;
    cfg.width = 0;
    cfg.height = 0;
    cfg.buffer_lines = 40;

    gui_platform_t *platform = gui_platform_create(&cfg);
    if (!platform) {
        fprintf(stderr, "[gui-fault] gui_platform_create failed (errno=%d): %s\n",
                errno, strerror(errno));
        return 1;
    }

    /* Initial step to ensure view ownership is acquired */
    uint32_t delay_ms = 0;
    gui_status_t status = gui_platform_step(platform, &delay_ms);
    if (status != GUI_STATUS_OK) {
        fprintf(stderr, "[gui-fault] initial step failed (status=%d, errno=%d)\n",
                (int)status, errno);
        gui_platform_destroy(platform);
        return 1;
    }

    /* Pure solid color UI: Magenta 0x00FF00AA (R=255, G=0, B=170) */
    gfx_handle_t *gfx = gui_platform_gfx_handle(platform);
    if (!gfx) {
        fprintf(stderr, "[gui-fault] failed to obtain gfx handle\n");
        gui_platform_destroy(platform);
        return 1;
    }
    uint32_t w = gui_platform_get_width(platform);
    uint32_t h = gui_platform_get_height(platform);
    gfx_fill_rect(gfx, 0, 0, w, h, 0x00FF00AAu);
    gfx_present(gfx);

    const char *mode_str = (mode == FAULT_MODE_HOLD) ? "hold" : "oom";
    printf("[gui-fault] acquired pid=%d mode=%s\n", (int)getpid(), mode_str);
    fflush(stdout);

    if (mode == FAULT_MODE_HOLD) {
        /* Hold ownership, stepping and polling until terminated */
        while (1) {
            uint32_t next_ms = 100;
            status = gui_platform_step(platform, &next_ms);
            if (status != GUI_STATUS_OK) {
                break;
            }
            struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN, .revents = 0 };
            int pret = poll(&pfd, 1, (int)next_ms);
            if (pret < 0 && errno != EINTR) {
                break;
            }
        }
        gui_platform_destroy(platform);
        return 0;
    }

    if (mode == FAULT_MODE_OOM) {
        /* Brief window to allow screendump before triggering OOM */
        poll(NULL, 0, 500); /* 500 ms */

        /* Exhaust native 1 MiB memory pool using 4096, 256, 16, 1 byte chunks */
        size_t chunk_sizes[] = { 4096, 256, 16, 1 };
        for (int i = 0; i < 4; i++) {
            size_t sz = chunk_sizes[i];
            while (1) {
                void *ptr = gui_platform_pool_alloc(platform, sz);
                if (!ptr) {
                    break;
                }
            }
        }

        /* Verify 1-byte allocation also fails */
        void *probe = gui_platform_pool_alloc(platform, 1);
        if (probe != NULL) {
            fprintf(stderr, "[gui-fault] 1-byte pool alloc unexpectedly succeeded\n");
            return 3;
        }

        /* Trigger native GUI_ASSERT_MALLOC */
        GUI_ASSERT_MALLOC(probe);

        /* Unreachable; exit 2 if assertion unexpectedly returns */
        return 2;
    }

    return 0;
}
