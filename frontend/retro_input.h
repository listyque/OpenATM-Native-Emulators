#ifndef OPENATM_RETRO_INPUT_H
#define OPENATM_RETRO_INPUT_H

#include "libretro.h"
#include "openatm-adc.h"
#include "openatm-buttons.h"
#include "openatm-port-device.h"
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

enum {
    MENU_KEY_UP = 1u << 0,
    MENU_KEY_DOWN = 1u << 1,
    MENU_KEY_LEFT = 1u << 2,
    MENU_KEY_RIGHT = 1u << 3,
    MENU_KEY_CONFIRM = 1u << 4,
    MENU_KEY_CANCEL = 1u << 5,
    MENU_KEY_TOGGLE = 1u << 6
};

struct retro_input {
    int fds[8];
    int joy[16];
    int dpad[4];
    int16_t analog[2][2];
    char adc_path[64];
    int adc_center[4];
    int adc_sign[4];
    bool adc_ready;
    unsigned confirm_code;
    unsigned cancel_code;
    bool start_down, start_consumed;
    uint64_t start_ms;
    unsigned menu_held;
    unsigned menu_prev;
    unsigned menu_edge;
    bool analog_to_dpad;
};

static inline int16_t retro_adc_to_s16(int delta)
{
    const int dz = 36, span = 350;
    int mag = delta < 0 ? -delta : delta;
    if (mag <= dz) return 0;
    int scaled = ((mag - dz) * 32767) / (span - dz);
    if (scaled > 32767) scaled = 32767;
    return (int16_t)(delta < 0 ? -scaled : scaled);
}

static inline void retro_input_init(struct retro_input *in)
{
    memset(in, 0, sizeof(*in));
    for (int i = 0; i < 8; ++i) in->fds[i] = -1;
    for (int i = 0; i < 4; ++i) { in->adc_center[i] = 515; in->adc_sign[i] = 1; }
    in->confirm_code = openatm_port_number("OPENATM_PORT_KEY_CONFIRM", OPENATM_BUTTON_A, 767);
    in->cancel_code = openatm_port_number("OPENATM_PORT_KEY_CANCEL", OPENATM_BUTTON_B, 767);
    in->analog_to_dpad = true;

    int count = 0;
    for (int i = 0; i < 16 && count < 8; ++i) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd >= 0) in->fds[count++] = fd;
    }
    int adc_ev = openatm_adc_find(in->adc_path, 16);
    if (adc_ev >= 0) {
        openatm_adc_enable(adc_ev);
        openatm_adc_polarities(adc_ev, in->adc_sign);
    } else {
        in->adc_path[0] = '\0';
    }
}

static inline void retro_input_close(struct retro_input *in)
{
    for (int i = 0; i < 8; ++i) {
        if (in->fds[i] >= 0) { close(in->fds[i]); in->fds[i] = -1; }
    }
}

static inline void retro_input_poll_adc(struct retro_input *in, int *ax_u, int *ax_d, int *ax_l, int *ax_r)
{
    char buf[64];
    *ax_u = *ax_d = *ax_l = *ax_r = 0;
    if (!in->adc_path[0]) return;
    int fd = open(in->adc_path, O_RDONLY);
    if (fd < 0) return;
    int n = (int)read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return;
    buf[n] = '\0';
    char *p = buf;
    int v[4];
    for (int i = 0; i < 4; ++i) {
        char *end = NULL;
        v[i] = (int)strtol(p, &end, 10);
        if (end == p) return;
        p = end;
    }
    if (!in->adc_ready) {
        for (int i = 0; i < 4; ++i)
            in->adc_center[i] = (v[i] > 250 && v[i] < 780) ? v[i] : 515;
        in->adc_ready = true;
    }
    int dx_l = in->adc_sign[2] * (in->adc_center[2] - v[2]);
    int dy_l = in->adc_sign[3] * (in->adc_center[3] - v[3]);
    int dx_r = in->adc_sign[0] * (in->adc_center[0] - v[0]);
    int dy_r = in->adc_sign[1] * (in->adc_center[1] - v[1]);
    in->analog[0][0] = retro_adc_to_s16(dx_l);
    in->analog[0][1] = retro_adc_to_s16(dy_l);
    in->analog[1][0] = retro_adc_to_s16(dx_r);
    in->analog[1][1] = retro_adc_to_s16(dy_r);
    if (in->analog_to_dpad) {
        *ax_r = dx_l > 140;
        *ax_l = dx_l < -140;
        *ax_d = dy_l > 140;
        *ax_u = dy_l < -140;
    }
}

/* Only release a tap to the core. A consumed hold cannot pause the game
 * before opening the overlay or retrigger it on resume. */
static inline bool retro_start(struct retro_input *in, bool down, uint64_t now)
{
    if (down && !in->start_down) {
        in->start_ms = now;
        in->start_consumed = false;
    }
    bool toggle = false;
    if ((in->start_down || down) && !in->start_consumed) {
        if (in->joy[RETRO_DEVICE_ID_JOYPAD_SELECT] || now - in->start_ms >= 700) {
            toggle = true;
            in->start_consumed = true;
        } else if (!down) {
            in->joy[RETRO_DEVICE_ID_JOYPAD_START] = 1;
        }
    }
    in->start_down = down;
    return toggle;
}

static inline void retro_input_poll(struct retro_input *in)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t now = (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    in->joy[RETRO_DEVICE_ID_JOYPAD_START] = 0;
    struct input_event ev[32];
    bool toggle_ev = false;

    for (int i = 0; i < 8; ++i) {
        if (in->fds[i] < 0) continue;
        int n;
        while ((n = (int)read(in->fds[i], ev, sizeof(ev))) > 0) {
            for (int j = 0; j < n / (int)sizeof(ev[0]); ++j) {
                if (ev[j].type != EV_KEY || ev[j].value == 2) continue;
                int c = ev[j].code, v = ev[j].value != 0;
                switch (c) {
                case KEY_UP: in->dpad[0] = v; break;
                case KEY_DOWN: in->dpad[1] = v; break;
                case KEY_LEFT: in->dpad[2] = v; break;
                case KEY_RIGHT: in->dpad[3] = v; break;
                case OPENATM_BUTTON_B: case KEY_X: case BTN_EAST:
                    in->joy[RETRO_DEVICE_ID_JOYPAD_A] = v; break;
                case OPENATM_BUTTON_A: case KEY_Z: case BTN_SOUTH:
                    in->joy[RETRO_DEVICE_ID_JOYPAD_B] = v; break;
                case 308: case KEY_S:
                    in->joy[RETRO_DEVICE_ID_JOYPAD_X] = v; break;
                case 139: case KEY_A:
                    in->joy[RETRO_DEVICE_ID_JOYPAD_Y] = v; break;
                case 314: case KEY_RIGHTSHIFT:
                    in->joy[RETRO_DEVICE_ID_JOYPAD_SELECT] = v;
                    toggle_ev |= retro_start(in, in->start_down, now); break;
                case 315: case KEY_ENTER:
                    toggle_ev |= retro_start(in, v, now); break;
                case 412: case KEY_Q: case BTN_TL:
                    in->joy[RETRO_DEVICE_ID_JOYPAD_L] = v; break;
                case 407: case KEY_W: case BTN_TR:
                    in->joy[RETRO_DEVICE_ID_JOYPAD_R] = v; break;
                case 312:
                    in->joy[RETRO_DEVICE_ID_JOYPAD_L2] = v; break;
                case 313:
                    in->joy[RETRO_DEVICE_ID_JOYPAD_R2] = v; break;
                case 317:
                    in->joy[RETRO_DEVICE_ID_JOYPAD_L3] = v; break;
                case 318:
                    in->joy[RETRO_DEVICE_ID_JOYPAD_R3] = v; break;
                case 174: case KEY_ESC: case BTN_MODE:
                    if (v) toggle_ev = true;
                    break;
                }
                if ((unsigned)c == in->confirm_code || c == KEY_ENTER || c == BTN_SOUTH) {
                    if (v) in->menu_held |= MENU_KEY_CONFIRM;
                    else in->menu_held &= ~MENU_KEY_CONFIRM;
                }
                if ((unsigned)c == in->cancel_code || c == BTN_EAST || c == KEY_BACKSPACE) {
                    if (v) in->menu_held |= MENU_KEY_CANCEL;
                    else in->menu_held &= ~MENU_KEY_CANCEL;
                }
            }
        }
    }

    int ax_u, ax_d, ax_l, ax_r;
    retro_input_poll_adc(in, &ax_u, &ax_d, &ax_l, &ax_r);
    in->joy[RETRO_DEVICE_ID_JOYPAD_UP]    = in->dpad[0] | ax_u;
    in->joy[RETRO_DEVICE_ID_JOYPAD_DOWN]  = in->dpad[1] | ax_d;
    in->joy[RETRO_DEVICE_ID_JOYPAD_LEFT]  = in->dpad[2] | ax_l;
    in->joy[RETRO_DEVICE_ID_JOYPAD_RIGHT] = in->dpad[3] | ax_r;

    if (in->joy[RETRO_DEVICE_ID_JOYPAD_UP])    in->menu_held |= MENU_KEY_UP;    else in->menu_held &= ~MENU_KEY_UP;
    if (in->joy[RETRO_DEVICE_ID_JOYPAD_DOWN])  in->menu_held |= MENU_KEY_DOWN;  else in->menu_held &= ~MENU_KEY_DOWN;
    if (in->joy[RETRO_DEVICE_ID_JOYPAD_LEFT])  in->menu_held |= MENU_KEY_LEFT;  else in->menu_held &= ~MENU_KEY_LEFT;
    if (in->joy[RETRO_DEVICE_ID_JOYPAD_RIGHT]) in->menu_held |= MENU_KEY_RIGHT; else in->menu_held &= ~MENU_KEY_RIGHT;

    toggle_ev |= retro_start(in, in->start_down, now);

    in->menu_edge = (in->menu_held & ~in->menu_prev);
    in->menu_prev = in->menu_held;
    if (toggle_ev) in->menu_edge |= MENU_KEY_TOGGLE;
}

static inline int16_t retro_input_state(const struct retro_input *in, unsigned port, unsigned dev, unsigned idx, unsigned id)
{
    if (port != 0) return 0;
    unsigned base = dev & 0xFFu;
    if (base == RETRO_DEVICE_JOYPAD && id < 16) return (int16_t)in->joy[id];
    if (base == RETRO_DEVICE_MOUSE) {
        if (id == RETRO_DEVICE_ID_MOUSE_LEFT) return in->joy[RETRO_DEVICE_ID_JOYPAD_R2];
        if (id == RETRO_DEVICE_ID_MOUSE_X) return in->analog[1][0] / 4096;
        if (id == RETRO_DEVICE_ID_MOUSE_Y) return in->analog[1][1] / 4096;
    }
    if (base == RETRO_DEVICE_ANALOG && idx < 2 && id < 2) return in->analog[idx][id];
    return 0;
}

#endif
