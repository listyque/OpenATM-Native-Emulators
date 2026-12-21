#define _GNU_SOURCE
#define OPENATM_RETRO_HOST_ONLY
#include "retro_audio.h"
#include "retro_gl.h"
#include "retro_opts.h"
#include "retro_menu.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <unistd.h>

static void check_menu(struct retro_opt_store *opts, const char *path)
{
    static struct retro_menu m;
    struct retro_input in = {.confirm_code=158, .cancel_code=352};
    int events[2];
    assert(pipe(events) == 0);
    for (unsigned i = 0; i < 8; ++i) in.fds[i] = -1;
    in.fds[0] = events[0];
    assert(fcntl(events[0], F_SETFL, O_NONBLOCK) == 0);
    const unsigned keys[] = {174, OPENATM_BUTTON_A, OPENATM_BUTTON_B, OPENATM_BUTTON_B};
    for (unsigned i = 0; i < 4; ++i) {
        struct input_event ev = {.type=EV_KEY, .code=keys[i], .value=1};
        assert(write(events[1], &ev, sizeof ev) == sizeof ev);
        retro_input_poll(&in);
        if (i == 1) m.cursor = 6;
        enum retro_menu_action action = retro_menu_step(&m, in.menu_edge, opts, path);
        if (i == 0) assert(m.open);
        if (i == 1) assert(m.open && m.page == 1);
        if (i == 2) assert(m.open && m.page == 0);
        if (i == 3) assert(!m.open && action == MENU_ACT_RESUME);
        retro_menu_render(&m, opts, "Test");
        ev.value = 0;
        assert(write(events[1], &ev, sizeof ev) == sizeof ev);
        retro_input_poll(&in);
    }
    struct input_event start = {.type=EV_KEY, .code=BTN_START, .value=1};
    assert(write(events[1], &start, sizeof start) == sizeof start);
    retro_input_poll(&in);
    assert(in.start_down && !in.joy[3] && !in.menu_edge);
    start.value = 0;
    assert(write(events[1], &start, sizeof start) == sizeof start);
    retro_input_poll(&in);
    assert(in.joy[3] && !in.menu_edge);
    retro_input_poll(&in);
    assert(!in.joy[3]);
    assert(!retro_start(&in, true, 1000));
    assert(!retro_start(&in, true, 1699));
    assert(retro_start(&in, true, 1700));
    assert(!retro_start(&in, true, 3000));
    assert(!retro_start(&in, false, 3100) && !in.joy[3]);
    in.joy[RETRO_DEVICE_ID_JOYPAD_SELECT] = true;
    assert(retro_start(&in, true, 3200));
    assert(!retro_start(&in, false, 3300) && !in.joy[3]);
    in.joy[RETRO_DEVICE_ID_JOYPAD_SELECT] = false;
    close(events[0]);
    close(events[1]);
    in.analog[1][0] = 16384;
    in.joy[RETRO_DEVICE_ID_JOYPAD_R2] = 1;
    assert(retro_input_state(&in, 0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X) == 4);
    assert(retro_input_state(&in, 0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT) == 1);
    m.open = true;
    m.cursor = 3;
    retro_menu_step(&m, MENU_KEY_LEFT, opts, path);
    assert(m.slot == 9);
    m.cursor = 1;
    assert(retro_menu_step(&m, MENU_KEY_CONFIRM, opts, path) == MENU_ACT_SAVE_STATE);
    m.cursor = 2;
    assert(retro_menu_step(&m, MENU_KEY_CONFIRM, opts, path) == MENU_ACT_LOAD_STATE);
    m.cursor = 8;
    assert(retro_menu_step(&m, MENU_KEY_CONFIRM, opts, path) == MENU_ACT_EXIT);
    if (getenv("OPENATM_SD_ROOT")) {
        assert(openatm_language_load(&game_language, "emulators"));
        assert(!strcmp(game_label("Продолжить игру"), "Resume game"));
        retro_menu_render(&m, opts, "Test");
    }
}

int main(void)
{
    /* 1. Verify aspect + rotation rect geometry */
    float x0, y0, x1, y1;
    unsigned lw = 0, lh = 0;
    retro_calc_aspect_rect(-1, false, 480, 800, 320, 240, 4.0f / 3.0f, &x0, &y0, &x1, &y1, &lw, &lh);
    assert(lw == 800 && lh == 480);
    assert(fabsf(x0 - 80.0f) < 0.1f && fabsf(x1 - 720.0f) < 0.1f);
    assert(fabsf(y0 - 0.0f) < 0.1f && fabsf(y1 - 480.0f) < 0.1f);

    retro_calc_aspect_rect(1, true, 320, 480, 320, 240, 4.0f / 3.0f, &x0, &y0, &x1, &y1, &lw, &lh);
    assert(lw == 480 && lh == 320);
    assert(fabsf(x0 - 0.0f) < 0.1f && fabsf(x1 - 480.0f) < 0.1f);

    /* 2. Verify audio ring buffer wrap-around */
    struct retro_audio_ring r = {0};
    int16_t src[5000 * 2], dst[5000 * 2];
    for (int i = 0; i < 5000 * 2; ++i) src[i] = (int16_t)(i - 1000);
    assert(retro_audio_ring_push(&r, src, 5000) == 5000);
    assert(retro_audio_ring_pop(&r, dst, 3000) == 3000);
    assert(retro_audio_ring_push(&r, src, 5000) == 5000);
    assert(r.pending == 7000);
    assert(retro_audio_ring_pop(&r, dst, 2000) == 2000);
    assert(dst[0] == src[3000 * 2]);
    assert(retro_audio_ring_pop(&r, dst, 5000) == 5000);
    assert(dst[4999 * 2 + 1] == src[4999 * 2 + 1]);
    assert(r.pending == 0);

    /* 3. Verify core options parse, update, and atomic save */
    char path[] = "/tmp/openatm-retro-opt-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w");
    fprintf(f, "mupen64plus-43screensize = \"320x240\"\n");
    fclose(f);

    struct retro_opt_store s = {0};
    retro_opt_load_file(&s, path);
    const struct retro_variable vars[] = {
        { "mupen64plus-43screensize", "Resolution; 320x240|640x480" },
        { "mupen64plus-HybridFilter", "Hybrid Filter; True|False" },
        { NULL, NULL }
    };
    retro_opt_register_v1(&s, vars);
    struct retro_core_opt *o1 = retro_opt_find(&s, "mupen64plus-43screensize");
    struct retro_core_opt *o2 = retro_opt_find(&s, "mupen64plus-HybridFilter");
    assert(o1 && strcmp(o1->val, "320x240") == 0);
    assert(o2 && strcmp(o2->val, "True") == 0);
    retro_opt_cycle(&s, o1, 1);
    assert(strcmp(o1->val, "640x480") == 0 && s.updated);
    assert(retro_opt_save_file(&s, path));

    struct retro_opt_store s2 = {0};
    retro_opt_load_file(&s2, path);
    assert(strcmp(retro_opt_find(&s2, "mupen64plus-43screensize")->val, "640x480") == 0);
    check_menu(&s, path);
    static struct retro_menu preview;
    for (int hd=0;hd<2;++hd) {
        menu_geometry(hd?480:320);
        assert(menu_width==(hd?648:432) && menu_height==(hd?456:304));
        for (int i=0;i<OPENATM_PALETTE_COUNT;++i) {
            game_palette=openatm_default_palettes[i];
            for (int page=0;page<2;++page) {
                preview.page=page;
                retro_menu_render(&preview,&s,"OpenATM   /   PicoDrive");
                assert(!preview.pixels[0] || !(preview.pixels[0]>>24));
                assert((preview.pixels[menu_width*12+100]>>24)==248);
                if (getenv("OPENATM_PREVIEW") && (i==0 || i==7)) {
                    char name[256];
                    snprintf(name,sizeof name,"%s/%d-%d-%d.rgba",getenv("OPENATM_PREVIEW"),hd,i,page);
                    FILE *f=fopen(name,"wb");
                    assert(f && fwrite(preview.pixels,4,menu_width*menu_height,f)==(unsigned)(menu_width*menu_height));
                    fclose(f);
                }
            }
        }
    }
    unlink(path);

    printf("check-host: all openatm-retro unit tests passed\n");
    return 0;
}
