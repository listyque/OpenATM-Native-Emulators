#ifndef OPENATM_RETRO_GL_H
#define OPENATM_RETRO_GL_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline void retro_calc_aspect_rect(
    int turn, bool stretch_full, unsigned surf_w, unsigned surf_h,
    unsigned src_w, unsigned src_h, float aspect_ratio,
    float *out_x0, float *out_y0, float *out_x1, float *out_y1,
    unsigned *out_lw, unsigned *out_lh)
{
    unsigned lw = turn ? surf_h : surf_w;
    unsigned lh = turn ? surf_w : surf_h;
    if (out_lw) *out_lw = lw;
    if (out_lh) *out_lh = lh;
    if (stretch_full || !lw || !lh) {
        *out_x0 = 0.0f; *out_y0 = 0.0f;
        *out_x1 = (float)lw; *out_y1 = (float)lh;
        return;
    }
    float ar = aspect_ratio > 0.1f ? aspect_ratio : (src_h ? (float)src_w / (float)src_h : 4.0f / 3.0f);
    float draw_w = (float)lw, draw_h = (float)lh;
    if ((float)lw / (float)lh > ar)
        draw_w = (float)lh * ar;
    else
        draw_h = (float)lw / ar;
    *out_x0 = ((float)lw - draw_w) * 0.5f;
    *out_y0 = ((float)lh - draw_h) * 0.5f;
    *out_x1 = *out_x0 + draw_w;
    *out_y1 = *out_y0 + draw_h;
}

#ifndef OPENATM_RETRO_HOST_ONLY

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <dlfcn.h>
#include <time.h>
#include "openatm-monitor.h"
#include "retro_x11.h"

struct retro_gl {
    unsigned presented;
    uint64_t video_us, swap_us;
    const char *capture;
    EGLDisplay dpy;
    EGLSurface surf;
    EGLContext ctx;
    void *gles_lib;
    struct retro_x11 x11;
    unsigned surf_w, surf_h, lw, lh;
    int turn; /* 0 = normal, +1 = cw, -1 = ccw */

    GLuint prog;
    GLint loc_proj, loc_turn, loc_tex, loc_alpha;

    /* HW core FBO target */
    bool hw_enabled, hw_bottom_left, hw_depth, hw_stencil, packed_ds;
    GLuint hw_fbo, hw_tex, hw_depth_rbo;
    unsigned hw_w, hw_h, hw_cap_w, hw_cap_h;
    unsigned last_src_w, last_src_h;

    /* Software core upload texture */
    GLuint sw_tex, uploads[3];
    unsigned upload_index;
    unsigned sw_w, sw_h;
    uint16_t *sw_scratch16;
    uint32_t *sw_scratch32;
    size_t sw_scratch_px;

    /* Quick Menu & Monitor overlays */
    GLuint menu_tex, mon_tex;
    unsigned mon_rev;
    uint32_t mon_rgba[OPENATM_MONITOR_W * OPENATM_MONITOR_H];
    struct openatm_monitor mon;
    bool hud_on;
};

static inline uint64_t retro_gl_now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000);
}

static GLuint retro_gl_compile(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {0};
        glGetShaderInfoLog(s, sizeof(log), NULL, log);
        fprintf(stderr, "openatm-retro: shader error: %s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static bool retro_gl_build_prog(struct retro_gl *g)
{
    static const char *vs_src =
        "attribute vec2 aPos;\n"
        "attribute vec2 aUV;\n"
        "uniform vec2 uProj;\n"
        "uniform float uTurn;\n"
        "varying mediump vec2 vUV;\n"
        "void main() {\n"
        "    vUV = aUV;\n"
        "    vec2 p = aPos * uProj + vec2(-1.0, 1.0);\n"
        "    if (abs(uTurn) > 0.5) p = vec2(p.y, -p.x) * uTurn;\n"
        "    gl_Position = vec4(p, 0.0, 1.0);\n"
        "}\n";
    static const char *fs_src =
        "precision mediump float;\n"
        "varying mediump vec2 vUV;\n"
        "uniform sampler2D uTex;\n"
        "uniform float uAlpha;\n"
        "void main() {\n"
        "    vec4 c = texture2D(uTex, vUV);\n"
        "    gl_FragColor = vec4(c.rgb, c.a * uAlpha);\n"
        "}\n";

    GLuint vs = retro_gl_compile(GL_VERTEX_SHADER, vs_src);
    GLuint fs = retro_gl_compile(GL_FRAGMENT_SHADER, fs_src);
    if (!vs || !fs) return false;
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glBindAttribLocation(p, 0, "aPos");
    glBindAttribLocation(p, 1, "aUV");
    glLinkProgram(p);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { glDeleteProgram(p); return false; }
    g->prog = p;
    g->loc_proj = glGetUniformLocation(p, "uProj");
    g->loc_turn = glGetUniformLocation(p, "uTurn");
    g->loc_tex = glGetUniformLocation(p, "uTex");
    g->loc_alpha = glGetUniformLocation(p, "uAlpha");
    return true;
}

static bool retro_gl_alloc_hw_fbo(struct retro_gl *g, unsigned w, unsigned h)
{
    if (w < 320) w = 320;
    if (h < 240) h = 240;
    if (g->hw_fbo) { glDeleteFramebuffers(1, &g->hw_fbo); g->hw_fbo = 0; }
    if (g->hw_tex) { glDeleteTextures(1, &g->hw_tex); g->hw_tex = 0; }
    if (g->hw_depth_rbo) { glDeleteRenderbuffers(1, &g->hw_depth_rbo); g->hw_depth_rbo = 0; }

    glGenTextures(1, &g->hw_tex);
    glBindTexture(GL_TEXTURE_2D, g->hw_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)w, (GLsizei)h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);

    glGenFramebuffers(1, &g->hw_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g->hw_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g->hw_tex, 0);

    if (g->hw_depth || g->hw_stencil) {
        glGenRenderbuffers(1, &g->hw_depth_rbo);
        glBindRenderbuffer(GL_RENDERBUFFER, g->hw_depth_rbo);
        if (g->packed_ds && g->hw_stencil) {
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8_OES, (GLsizei)w, (GLsizei)h);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g->hw_depth_rbo);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, g->hw_depth_rbo);
        } else {
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, (GLsizei)w, (GLsizei)h);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g->hw_depth_rbo);
        }
        glBindRenderbuffer(GL_RENDERBUFFER, 0);
    }

    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    if (st != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "openatm-retro: hw FBO %ux%u incomplete (0x%x)\n", w, h, st);
        return false;
    }
    g->hw_cap_w = w;
    g->hw_cap_h = h;
    return true;
}

static bool retro_gl_init(struct retro_gl *g, int turn, unsigned init_w, unsigned init_h, bool desktop)
{
    /* SET_HW_RENDER has already filled the core's framebuffer requirements. */
    g->turn = turn;
    openatm_monitor_init(&g->mon);
    const char *hud = getenv("OPENATM_HUD");
    g->hud_on = (hud && strcmp(hud, "1") == 0);
    g->gles_lib = dlopen("libGLESv2.so.2", RTLD_LOCAL | RTLD_NOW);
    if (!g->gles_lib) g->gles_lib = dlopen("libGLESv2.so", RTLD_LOCAL | RTLD_NOW);

    if (desktop && !retro_x11_open(&g->x11)) {
        fprintf(stderr, "openatm-retro: cannot open the X11 display\n");
        return false;
    }
    g->dpy = eglGetDisplay(desktop ? (EGLNativeDisplayType)g->x11.display : EGL_DEFAULT_DISPLAY);
    if (!g->dpy || !eglInitialize(g->dpy, NULL, NULL) || !eglBindAPI(EGL_OPENGL_ES_API)) {
        fprintf(stderr, "openatm-retro: EGL init failed (0x%x)\n", eglGetError());
        return false;
    }
    const EGLint req16[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 5, EGL_GREEN_SIZE, 6, EGL_BLUE_SIZE, 5, EGL_ALPHA_SIZE, 0, EGL_BUFFER_SIZE, 16, EGL_NONE
    };
    const EGLint req_any[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE
    };
    const EGLint es2[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLConfig cfg;
    EGLint n = 0;
    if ((!eglChooseConfig(g->dpy, req16, &cfg, 1, &n) || !n) &&
        (!eglChooseConfig(g->dpy, req_any, &cfg, 1, &n) || !n)) {
        fprintf(stderr, "openatm-retro: eglChooseConfig failed\n");
        return false;
    }
    if (desktop) {
        EGLint visual = 0;
        eglGetConfigAttrib(g->dpy, cfg, EGL_NATIVE_VISUAL_ID, &visual);
        if (!retro_x11_window(&g->x11, visual, 640, 360)) return false;
        g->surf = eglCreateWindowSurface(g->dpy, cfg, (EGLNativeWindowType)g->x11.window, NULL);
    } else {
        g->surf = eglCreateWindowSurface(g->dpy, cfg, (EGLNativeWindowType)(uintptr_t)1, NULL);
        if (!g->surf) g->surf = eglCreateWindowSurface(g->dpy, cfg, (EGLNativeWindowType)(uintptr_t)0, NULL);
    }
    g->ctx = eglCreateContext(g->dpy, cfg, EGL_NO_CONTEXT, es2);
    if (!g->surf || !g->ctx || !eglMakeCurrent(g->dpy, g->surf, g->surf, g->ctx)) {
        fprintf(stderr, "openatm-retro: eglMakeCurrent failed (0x%x)\n", eglGetError());
        return false;
    }
    EGLint sw = 0, sh = 0;
    eglQuerySurface(g->dpy, g->surf, EGL_WIDTH, &sw);
    eglQuerySurface(g->dpy, g->surf, EGL_HEIGHT, &sh);
    g->surf_w = (unsigned)sw;
    g->surf_h = (unsigned)sh;
    g->lw = g->turn ? g->surf_h : g->surf_w;
    g->lh = g->turn ? g->surf_w : g->surf_h;
    eglSwapInterval(g->dpy, 1);

    const char *ext = (const char *)glGetString(GL_EXTENSIONS);
    g->packed_ds = ext && strstr(ext, "GL_OES_packed_depth_stencil") != NULL;
    fprintf(stderr, "openatm-retro: Renderer: %s (%s) surf=%ux%u turn=%d packed_ds=%d\n",
            glGetString(GL_RENDERER), glGetString(GL_VERSION), g->surf_w, g->surf_h, g->turn, g->packed_ds);

    if (!retro_gl_build_prog(g)) return false;

    glGenTextures(3, g->uploads);
    glGenTextures(1, &g->menu_tex);
    glGenTextures(1, &g->mon_tex);
    GLuint texs[5] = { g->uploads[0], g->uploads[1], g->uploads[2], g->menu_tex, g->mon_tex };
    for (int i = 0; i < 5; ++i) {
        glBindTexture(GL_TEXTURE_2D, texs[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, i < 3 ? GL_LINEAR : GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, i < 3 ? GL_LINEAR : GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    glBindTexture(GL_TEXTURE_2D, 0);

    if (g->hw_enabled && !retro_gl_alloc_hw_fbo(g, init_w, init_h)) return false;
    return true;
}

static inline void retro_gl_draw_quad(struct retro_gl *g, GLuint tex,
                                      float x0, float y0, float x1, float y1,
                                      float u0, float v0, float u1, float v1, float alpha)
{
    const float pos[8] = { x0, y0, x1, y0, x0, y1, x1, y1 };
    const float uv[8]  = { u0, v0, u1, v0, u0, v1, u1, v1 };
    glBindTexture(GL_TEXTURE_2D, tex);
    glUniform1f(g->loc_alpha, alpha);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, pos);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, uv);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static void retro_gl_upload_sw(struct retro_gl *g, const void *data, unsigned w, unsigned h, size_t pitch, int pix_fmt)
{
    size_t px = (size_t)w * h;
    if (pix_fmt == 2 /* RGB565 */) {
        if (pitch == w * 2) {
            glBindTexture(GL_TEXTURE_2D, g->sw_tex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, (GLsizei)w, (GLsizei)h, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, data);
        } else {
            if (px > g->sw_scratch_px) {
                free(g->sw_scratch16); free(g->sw_scratch32);
                g->sw_scratch16 = (uint16_t *)malloc(px * 2);
                g->sw_scratch32 = (uint32_t *)malloc(px * 4);
                g->sw_scratch_px = px;
            }
            const uint8_t *src = (const uint8_t *)data;
            for (unsigned y = 0; y < h; ++y)
                memcpy(g->sw_scratch16 + (size_t)y * w, src + (size_t)y * pitch, w * 2);
            glBindTexture(GL_TEXTURE_2D, g->sw_tex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, (GLsizei)w, (GLsizei)h, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, g->sw_scratch16);
        }
    } else if (pix_fmt == 1 /* XRGB8888 */) {
        if (px > g->sw_scratch_px) {
            free(g->sw_scratch16); free(g->sw_scratch32);
            g->sw_scratch16 = (uint16_t *)malloc(px * 2);
            g->sw_scratch32 = (uint32_t *)malloc(px * 4);
            g->sw_scratch_px = px;
        }
        const uint8_t *src = (const uint8_t *)data;
        for (unsigned y = 0; y < h; ++y) {
            const uint32_t *row = (const uint32_t *)(src + (size_t)y * pitch);
            uint32_t *dst = g->sw_scratch32 + (size_t)y * w;
            for (unsigned x = 0; x < w; ++x) {
                uint32_t c = row[x];
                dst[x] = 0xFF000000u | ((c & 0xFFu) << 16) | (c & 0xFF00u) | ((c >> 16) & 0xFFu);
            }
        }
        glBindTexture(GL_TEXTURE_2D, g->sw_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)w, (GLsizei)h, 0, GL_RGBA, GL_UNSIGNED_BYTE, g->sw_scratch32);
    } else { /* 0RGB1555 -> RGB565 */
        if (px > g->sw_scratch_px) {
            free(g->sw_scratch16); free(g->sw_scratch32);
            g->sw_scratch16 = (uint16_t *)malloc(px * 2);
            g->sw_scratch32 = (uint32_t *)malloc(px * 4);
            g->sw_scratch_px = px;
        }
        const uint8_t *src = (const uint8_t *)data;
        for (unsigned y = 0; y < h; ++y) {
            const uint16_t *row = (const uint16_t *)(src + (size_t)y * pitch);
            uint16_t *dst = g->sw_scratch16 + (size_t)y * w;
            for (unsigned x = 0; x < w; ++x) {
                uint16_t c = row[x];
                uint16_t g6 = (uint16_t)(((c >> 5) & 0x1Fu) << 1);
                dst[x] = (uint16_t)(((c & 0x7C00u) << 1) | (g6 << 5) | (c & 0x1Fu));
            }
        }
        glBindTexture(GL_TEXTURE_2D, g->sw_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, (GLsizei)w, (GLsizei)h, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, g->sw_scratch16);
    }
    g->sw_w = w;
    g->sw_h = h;
}

static void retro_gl_present(struct retro_gl *g, const void *data, unsigned w, unsigned h,
                             size_t pitch, int pix_fmt, bool stretch_full, float aspect_ratio,
                             const uint32_t *menu_rgba, unsigned menu_w, unsigned menu_h, bool menu_dirty)
{
    bool is_hw = (data == (const void *)(intptr_t)-1);
    bool is_dupe = (data == NULL);

    if (is_dupe && !menu_rgba && !g->hud_on && !g->capture) {
        /* Skip redundant swaps on duplicate frames unless HUD/menu needs redrawing */
        openatm_monitor_update(&g->mon, retro_gl_now_us() / 1000, true);
        return;
    }

    uint64_t t0 = retro_gl_now_us();

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glViewport(0, 0, (GLsizei)g->surf_w, (GLsizei)g->surf_h);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glUseProgram(g->prog);
    glUniform2f(g->loc_proj, 2.0f / (float)g->lw, -2.0f / (float)g->lh);
    glUniform1f(g->loc_turn, (float)g->turn);
    glActiveTexture(GL_TEXTURE0);
    glUniform1i(g->loc_tex, 0);

    if (is_hw && w > 0 && h > 0) {
        g->last_src_w = w;
        g->last_src_h = h;
    } else if (!is_dupe && data && w > 0 && h > 0) {
        /* Leave in-flight SGX uploads alone while preparing the next frame. */
        g->upload_index = (g->upload_index + 1) % 3;
        g->sw_tex = g->uploads[g->upload_index];
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        retro_gl_upload_sw(g, data, w, h, pitch, pix_fmt);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        g->last_src_w = w;
        g->last_src_h = h;
    }

    unsigned disp_w = g->last_src_w ? g->last_src_w : 320;
    unsigned disp_h = g->last_src_h ? g->last_src_h : 240;
    float x0, y0, x1, y1;
    retro_calc_aspect_rect(g->turn, stretch_full, g->surf_w, g->surf_h, disp_w, disp_h, aspect_ratio,
                           &x0, &y0, &x1, &y1, NULL, NULL);

    if (g->hw_enabled && g->hw_tex) {
        float u1 = (float)disp_w / (float)g->hw_cap_w;
        float v_top = g->hw_bottom_left ? ((float)disp_h / (float)g->hw_cap_h) : 0.0f;
        float v_bot = g->hw_bottom_left ? 0.0f : ((float)disp_h / (float)g->hw_cap_h);
        if (u1 > 1.0f) u1 = 1.0f;
        if (v_top > 1.0f) v_top = 1.0f;
        if (v_bot > 1.0f) v_bot = 1.0f;
        retro_gl_draw_quad(g, g->hw_tex, x0, y0, x1, y1, 0.0f, v_top, u1, v_bot, menu_rgba ? 0.45f : 1.0f);
    } else if (g->sw_w && g->sw_h) {
        retro_gl_draw_quad(g, g->sw_tex, x0, y0, x1, y1, 0.0f, 0.0f, 1.0f, 1.0f, menu_rgba ? 0.45f : 1.0f);
    }

    if (menu_rgba && menu_w && menu_h) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glBindTexture(GL_TEXTURE_2D, g->menu_tex);
        if (menu_dirty)
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)menu_w, (GLsizei)menu_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, menu_rgba);
        float mw = (float)menu_w, mh = (float)menu_h;
        if (mw > (float)g->lw * 0.9f) { float s = ((float)g->lw * 0.9f) / mw; mw *= s; mh *= s; }
        float mx = ((float)g->lw - mw) * 0.5f, my = ((float)g->lh - mh) * 0.5f;
        retro_gl_draw_quad(g, g->menu_tex, mx, my, mx + mw, my + mh, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f);
        glDisable(GL_BLEND);
    }

    uint64_t now_ms = retro_gl_now_us() / 1000;
    openatm_monitor_update(&g->mon, now_ms, true);
    if (!menu_rgba && g->hud_on && g->mon.enabled && g->mon.revision) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glBindTexture(GL_TEXTURE_2D, g->mon_tex);
        if (g->mon.revision != g->mon_rev) {
            for (int i = 0; i < OPENATM_MONITOR_W * OPENATM_MONITOR_H; ++i)
                g->mon_rgba[i] = g->mon.pixels[i] ? 0xFFFFFFFFu : 0xA8000000u;
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, OPENATM_MONITOR_W, OPENATM_MONITOR_H, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, g->mon_rgba);
            g->mon_rev = g->mon.revision;
        }
        retro_gl_draw_quad(g, g->mon_tex, 8.0f, 8.0f, 8.0f + OPENATM_MONITOR_W * 2.0f,
                           8.0f + OPENATM_MONITOR_H * 2.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f);
        glDisable(GL_BLEND);
    }

    if (g->capture) {
        size_t bytes = (size_t)g->surf_w * g->surf_h * 4;
        void *pixels = malloc(bytes);
        if (pixels) {
            glReadPixels(0, 0, g->surf_w, g->surf_h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            FILE *file = fopen(g->capture, "wbx");
            if (file) { fwrite(pixels, 1, bytes, file); fclose(file); }
            free(pixels);
        }
        g->capture = NULL;
    }
    uint64_t swap_start = retro_gl_now_us();
    if (eglSwapBuffers(g->dpy, g->surf)) ++g->presented;
    uint64_t swap_end = retro_gl_now_us();
    g->video_us += swap_end - t0;
    g->swap_us += swap_end - swap_start;
    openatm_monitor_present(&g->mon, (unsigned)(swap_end - t0));

    /* Grow HW FBO after presenting if core increased render dimensions */
    if (g->hw_enabled && is_hw && (w > g->hw_cap_w || h > g->hw_cap_h)) {
        unsigned nw = w > g->hw_cap_w ? w : g->hw_cap_w;
        unsigned nh = h > g->hw_cap_h ? h : g->hw_cap_h;
        retro_gl_alloc_hw_fbo(g, nw, nh);
    }

    glBindTexture(GL_TEXTURE_2D, 0);
    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glUseProgram(0);
    if (g->hw_enabled && g->hw_fbo) glBindFramebuffer(GL_FRAMEBUFFER, g->hw_fbo);
}

static void retro_gl_close(struct retro_gl *g)
{
    if (g->dpy && g->ctx) eglMakeCurrent(g->dpy, g->surf, g->surf, g->ctx);
    if (g->hw_fbo) glDeleteFramebuffers(1, &g->hw_fbo);
    if (g->hw_tex) glDeleteTextures(1, &g->hw_tex);
    if (g->hw_depth_rbo) glDeleteRenderbuffers(1, &g->hw_depth_rbo);
    glDeleteTextures(3, g->uploads);
    if (g->menu_tex) glDeleteTextures(1, &g->menu_tex);
    if (g->mon_tex) glDeleteTextures(1, &g->mon_tex);
    if (g->prog) glDeleteProgram(g->prog);
    free(g->sw_scratch16);
    free(g->sw_scratch32);
    if (g->dpy) {
        eglMakeCurrent(g->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (g->ctx) eglDestroyContext(g->dpy, g->ctx);
        if (g->surf) eglDestroySurface(g->dpy, g->surf);
        eglTerminate(g->dpy);
    }
    if (g->gles_lib) dlclose(g->gles_lib);
    retro_x11_close(&g->x11);
}

#endif
#endif
