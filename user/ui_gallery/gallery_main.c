/* user/ui_gallery/gallery_main.c — Thin libui WM bridge entry point for /bin/ui_gallery. */
#include "gallery_model.h"

#include <stdio.h>
#include <string.h>
#include <ui/wm_bridge.h>

static void on_build_frame(ui_ctx_t *ctx, void *user_data)
{
    ui_gallery_build(ctx, (gallery_model_t *)user_data);
}

int main(int argc, char **argv)
{
    gallery_model_t model;
    gallery_model_init(&model);
    gallery_model_parse_args(&model, argc, argv);

    ui_wm_app_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.title = "OS01 UI Gallery";
    cfg.width = 960u;
    cfg.height = 640u;

    ui_wm_app_t *app = ui_wm_app_create(&cfg);
    if (!app) {
        fprintf(stderr, "ui_gallery: failed to connect to wm\n");
        return 1;
    }

    ui_ctx_t *ctx = ui_wm_app_ctx(app);
    ui_set_theme(ctx, model.seed, model.dark);
    if (model.scale_pct != 100u) {
        ui_set_scale_pct(ctx, model.scale_pct);
    }

    int rc = ui_wm_app_run(app, on_build_frame, &model);
    ui_wm_app_destroy(app);
    return rc;
}
