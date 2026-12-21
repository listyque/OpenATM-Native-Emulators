#define _GNU_SOURCE
#include "libretro.h"
#include "retro_audio.h"
#include "retro_gl.h"
#include "retro_input.h"
#include "retro_menu.h"
#include "retro_opts.h"

#include <dlfcn.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_quit = 0;
static void on_signal(int sig) { (void)sig; g_quit = 1; }

struct host_state {
    struct retro_opt_store opts;
    struct retro_gl gl;
    struct retro_audio audio;
    struct retro_input input;
    struct retro_menu menu;
    struct retro_hw_render_callback hw_cb;

    bool verbose;
    bool gl_ready;
    bool stretch_full;
    int turn;
    int pix_fmt;
    float aspect_ratio;
    double fps;
    unsigned max_frames;
    unsigned rendered;

    char profile_dir[512];
    char system_dir[512];
    char save_dir[512];
    char state_dir[512];
    char rom_path[512];
    char rom_stem[256];
    char core_title[96];

    void *core_so;
    void (*p_retro_init)(void);
    void (*p_retro_deinit)(void);
    unsigned (*p_retro_api_version)(void);
    void (*p_retro_get_system_info)(struct retro_system_info *);
    void (*p_retro_get_system_av_info)(struct retro_system_av_info *);
    void (*p_retro_set_environment)(retro_environment_t);
    void (*p_retro_set_video_refresh)(retro_video_refresh_t);
    void (*p_retro_set_audio_sample)(retro_audio_sample_t);
    void (*p_retro_set_audio_sample_batch)(retro_audio_sample_batch_t);
    void (*p_retro_set_input_poll)(retro_input_poll_t);
    void (*p_retro_set_input_state)(retro_input_state_t);
    void (*p_retro_set_controller_port_device)(unsigned, unsigned);
    void (*p_retro_reset)(void);
    void (*p_retro_run)(void);
    size_t (*p_retro_serialize_size)(void);
    bool (*p_retro_serialize)(void *, size_t);
    bool (*p_retro_unserialize)(const void *, size_t);
    bool (*p_retro_load_game)(const struct retro_game_info *);
    void (*p_retro_unload_game)(void);
    void *(*p_retro_get_memory_data)(unsigned);
    size_t (*p_retro_get_memory_size)(unsigned);
};

static struct host_state G;
#include "retro_test.h"

static void mkdir_p(const char *path)
{
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", path);
    for (char *p = buf + 1; *p; ++p) {
        if (*p == '/') { *p = '\0'; mkdir(buf, 0755); *p = '/'; }
    }
    mkdir(buf, 0755);
}

static void log_cb(enum retro_log_level level, const char *fmt, ...)
{
    if (level == RETRO_LOG_DEBUG && !G.verbose) return;
    if (level == RETRO_LOG_INFO && !G.verbose && !getenv("OPENATM_RETRO_LOG")) return;
    const char *tag = level == RETRO_LOG_ERROR ? "ERROR" :
                      level == RETRO_LOG_WARN  ? "WARN" :
                      level == RETRO_LOG_INFO  ? "INFO" : "DEBUG";
    fprintf(stderr, "[core %s] ", tag);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

static retro_time_t perf_get_time_usec(void) { return (retro_time_t)retro_gl_now_us(); }
static uint64_t perf_get_cpu_features(void) { return RETRO_SIMD_NEON | RETRO_SIMD_VFPV4 | RETRO_SIMD_VFPV3; }
static retro_perf_tick_t perf_get_counter(void) { return (retro_perf_tick_t)retro_gl_now_us(); }
static void perf_register(struct retro_perf_counter *c) { (void)c; }
static void perf_start(struct retro_perf_counter *c) { if (c) c->start = retro_gl_now_us(); }
static void perf_stop(struct retro_perf_counter *c) { if (c) c->total += retro_gl_now_us() - c->start; }
static void perf_log(void) {}

static uintptr_t hw_get_current_framebuffer(void) { return (uintptr_t)G.gl.hw_fbo; }

static retro_proc_address_t hw_get_proc_address(const char *sym)
{
    if (!sym) return NULL;
    retro_proc_address_t p = (retro_proc_address_t)eglGetProcAddress(sym);
    if (!p && G.gl.gles_lib) p = (retro_proc_address_t)dlsym(G.gl.gles_lib, sym);
    if (!p) p = (retro_proc_address_t)dlsym(RTLD_DEFAULT, sym);
    return p;
}

#define OPENATM_ENV_CLEAR_THREAD_WAITS (3u | 0x800000u)

static bool clear_thread_waits_cb(unsigned clear, void *data)
{
    /* Mupen requests nonblocking callbacks while loading a state and
     * need not issue a matching reset. Our audio producer never waits
     * for PCM space. Only the menu owns the pause/resume transition. */
    (void)clear;
    (void)data;
    return true;
}

static bool environ_cb(unsigned cmd, void *data)
{
    if (cmd == OPENATM_ENV_CLEAR_THREAD_WAITS) {
        if (data) *(retro_environment_t *)data = clear_thread_waits_cb;
        return true;
    }
    unsigned base_cmd = cmd & ~RETRO_ENVIRONMENT_EXPERIMENTAL;
    switch (base_cmd) {
    case RETRO_ENVIRONMENT_GET_LANGUAGE:
        if (data) *(unsigned *)data = game_language.count ? RETRO_LANGUAGE_ENGLISH : RETRO_LANGUAGE_RUSSIAN;
        return true;
    case RETRO_ENVIRONMENT_GET_CAN_DUPE:
        if (data) *(bool *)data = true;
        return true;
    case RETRO_ENVIRONMENT_GET_JIT_CAPABLE:
        if (data) *(bool *)data = true;
        return true;
    case RETRO_ENVIRONMENT_SHUTDOWN:
        g_quit = 1;
        return true;
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        if (data) *(const char **)data = G.system_dir;
        return true;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        if (data) *(const char **)data = G.save_dir;
        return true;
    case RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY:
        if (data) *(const char **)data = G.system_dir;
        return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
        if (data) G.pix_fmt = *(const int *)data;
        return G.pix_fmt >= 0 && G.pix_fmt <= 2;
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
        struct retro_variable *rv = (struct retro_variable *)data;
        if (!rv || !rv->key) return false;
        struct retro_core_opt *o = retro_opt_find(&G.opts, rv->key);
        rv->value = o ? o->val : NULL;
        return o != NULL;
    }
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
        if (data) *(bool *)data = G.opts.updated;
        G.opts.updated = false;
        return true;
    case RETRO_ENVIRONMENT_SET_VARIABLES:
        retro_opt_register_v1(&G.opts, (const struct retro_variable *)data);
        return true;
    case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
        if (data) *(unsigned *)data = 2;
        return true;
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS:
        retro_opt_register_definitions(&G.opts, data);
        return data != NULL;
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL: {
        const struct retro_core_options_intl *intl = data;
        if (intl) retro_opt_register_definitions(&G.opts, intl->us);
        return intl && intl->us;
    }
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
        retro_opt_register_v2(&G.opts, (const struct retro_core_options_v2 *)data);
        return true;
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL: {
        const struct retro_core_options_v2_intl *intl = (const struct retro_core_options_v2_intl *)data;
        if (intl && intl->us) retro_opt_register_v2(&G.opts, intl->us);
        return intl && intl->us;
    }
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        if (data) ((struct retro_log_callback *)data)->log = log_cb;
        return true;
    case RETRO_ENVIRONMENT_GET_PERF_INTERFACE:
        if (data) {
            struct retro_perf_callback *p = (struct retro_perf_callback *)data;
            p->get_time_usec = perf_get_time_usec;
            p->get_cpu_features = perf_get_cpu_features;
            p->get_perf_counter = perf_get_counter;
            p->perf_register = perf_register;
            p->perf_start = perf_start;
            p->perf_stop = perf_stop;
            p->perf_log = perf_log;
        }
        return true;
    case RETRO_ENVIRONMENT_SET_HW_RENDER: {
        struct retro_hw_render_callback *cb = (struct retro_hw_render_callback *)data;
        if (!cb) return false;
        if (cb->context_type != RETRO_HW_CONTEXT_OPENGLES2 &&
            cb->context_type != RETRO_HW_CONTEXT_OPENGLES_VERSION)
            return false;
        cb->get_current_framebuffer = hw_get_current_framebuffer;
        cb->get_proc_address = hw_get_proc_address;
        G.hw_cb = *cb;
        G.gl.hw_enabled = true;
        G.gl.hw_depth = cb->depth;
        G.gl.hw_stencil = cb->stencil;
        G.gl.hw_bottom_left = cb->bottom_left_origin;
        return true;
    }
    case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
        if (data) *(unsigned *)data = RETRO_HW_CONTEXT_OPENGLES2;
        return true;
    case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
        if (data) G.fps = ((const struct retro_system_av_info *)data)->timing.fps;
        /* fall through */
    case RETRO_ENVIRONMENT_SET_GEOMETRY: {
        const struct retro_game_geometry *geom = (const struct retro_game_geometry *)data;
        if (geom && geom->aspect_ratio > 0.1f) G.aspect_ratio = geom->aspect_ratio;
        return true;
    }
    case RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO:
    case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
    case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
    case RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS:
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
        return true;
    default:
        return false;
    }
}

static void video_refresh_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
    if (!G.gl_ready) return;
    if (data && w && h) ++G.rendered;
    if (G.menu.open && G.menu.dirty) retro_menu_render(&G.menu, &G.opts, G.core_title);
    retro_gl_present(&G.gl, data, w, h, pitch, G.pix_fmt, G.menu.stretch_full, G.aspect_ratio,
                     G.menu.open ? G.menu.pixels : NULL, menu_width, menu_height, G.menu.open);
}

static void audio_sample_cb(int16_t left, int16_t right)
{
    int16_t pair[2] = { left, right };
    retro_audio_push(&G.audio, pair, 1);
}

static size_t audio_batch_cb(const int16_t *data, size_t frames)
{
    retro_audio_push(&G.audio, data, frames);
    return frames;
}

/* The frontend latches one input snapshot per retro_run, even for cores
 * that poll several times per frame or skip the callback during intros. */
static void input_poll_cb(void) {}

static int16_t input_state_cb(unsigned port, unsigned dev, unsigned idx, unsigned id)
{
    if (G.menu.open) return 0;
    return retro_input_state(&G.input, port, dev, idx, id);
}

static void sram_path(char *out, size_t cap)
{
    snprintf(out, cap, "%s/%s.srm", G.save_dir, G.rom_stem);
}

static void state_path(char *out, size_t cap, int slot)
{
    snprintf(out, cap, "%s/%s.state%d", G.state_dir, G.rom_stem, slot);
}

static void load_sram(void)
{
    if (!G.p_retro_get_memory_data || !G.p_retro_get_memory_size) return;
    size_t sz = G.p_retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
    void *ptr = G.p_retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    if (!ptr || !sz) return;
    char path[512];
    sram_path(path, sizeof(path));
    const char *card = getenv("OPENATM_SAVES_FALLBACK");
    if (card && access(path, F_OK) != 0)
        snprintf(path, sizeof(path), "%s/%s.srm", card, G.rom_stem);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    size_t got = fread(ptr, 1, sz, f);
    fclose(f);
    if (G.verbose) fprintf(stderr, "openatm-retro: loaded SRAM %zu/%zu bytes\n", got, sz);
}

static bool write_save(const char *path, const void *buf, size_t size)
{
    char tmp[544];
    if (snprintf(tmp, sizeof tmp, "%s.tmp.XXXXXX", path) >= (int)sizeof tmp) return false;
    int fd = mkstemp(tmp);
    if (fd < 0) return false;
    FILE *f = fdopen(fd, "wb");
    if (!f) { close(fd); unlink(tmp); return false; }
    bool ok = fwrite(buf, 1, size, f) == size;
    if (fclose(f) != 0) ok = false;
    if (ok && rename(tmp, path) == 0) return true;
    unlink(tmp);
    return false;
}

static void menu_preferences(bool write)
{
    char path[544], buf[96];
    snprintf(path, sizeof path, "%s/menu.conf", G.profile_dir);
    if (write) {
        int n = snprintf(buf, sizeof buf, "slot=%d\nfull=%d\nhud=%d\n",
                         G.menu.slot, G.menu.stretch_full, G.menu.hud_on);
        if (!write_save(path, buf, (size_t)n))
            snprintf(G.menu.status, sizeof G.menu.status, "%s", game_label("Не удалось сохранить настройки"));
        return;
    }
    FILE *f = fopen(path, "r");
    if (!f) return;
    int slot, full, hud;
    if (fscanf(f, "slot=%d full=%d hud=%d", &slot, &full, &hud) == 3 &&
        slot >= 0 && slot < 10 && (unsigned)full <= 1 && (unsigned)hud <= 1) {
        G.menu.slot = slot;
        G.menu.stretch_full = full;
        if (!getenv("OPENATM_HUD")) G.gl.hud_on = G.menu.hud_on = hud;
    }
    fclose(f);
}

static void save_sram(void)
{
    if (!G.p_retro_get_memory_data || !G.p_retro_get_memory_size) return;
    size_t sz = G.p_retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
    const void *ptr = G.p_retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    if (!ptr || !sz) return;
    char path[512];
    sram_path(path, sizeof(path));
    if (!write_save(path, ptr, sz)) fprintf(stderr, "Unable to write SRAM: %s\n", path);
}

static void do_save_state(int slot)
{
    if (!G.p_retro_serialize_size || !G.p_retro_serialize) {
        snprintf(G.menu.status, sizeof(G.menu.status), "%s", game_label("Сохранение недоступно"));
        G.menu.dirty = true;
        return;
    }
    size_t sz = G.p_retro_serialize_size();
    void *buf = sz ? malloc(sz) : NULL;
    char path[512];
    state_path(path, sizeof(path), slot);
    bool ok = buf && G.p_retro_serialize(buf, sz);
    if (ok) ok = write_save(path, buf, sz);
    free(buf);
    snprintf(G.menu.status, sizeof(G.menu.status), "%s %d", game_label(ok ? "Сохранено в слот" : "Ошибка записи в слот"), slot);
    G.menu.dirty = true;
}

static bool load_state_file(const char *path)
{
    if (!G.p_retro_unserialize) return false;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    bool valid = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= 128 * 1024 * 1024;
    void *buf = valid ? mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    close(fd);
    if (buf == MAP_FAILED) return false;
    bool ok = G.p_retro_unserialize(buf, (size_t)st.st_size);
    munmap(buf, (size_t)st.st_size);
    return ok;
}

static void do_load_state(int slot)
{
    if (!G.p_retro_unserialize) {
        snprintf(G.menu.status, sizeof(G.menu.status), "%s", game_label("Загрузка недоступна"));
        G.menu.dirty = true;
        return;
    }
    char path[512];
    state_path(path, sizeof(path), slot);
    const char *card = getenv("OPENATM_SAVES_FALLBACK");
    if (card && access(path, F_OK) != 0)
        snprintf(path, sizeof(path), "%s/states/%s.state%d", card, G.rom_stem, slot);
    if (access(path, R_OK) != 0) {
        snprintf(G.menu.status, sizeof(G.menu.status), "%s %d", game_label("Пустой слот"), slot);
        G.menu.dirty = true;
        return;
    }
    bool ok = load_state_file(path);
    snprintf(G.menu.status, sizeof(G.menu.status), "%s %d", game_label(ok ? "Загружен слот" : "Ошибка загрузки слота"), slot);
    G.menu.dirty = true;
}

static void parse_cfg_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = retro_trim(line);
        char *v = retro_trim(eq + 1);
        if (strcmp(k, "core_options_path") == 0) retro_opt_load_file(&G.opts, v);
        else if (strcmp(k, "savefile_directory") == 0) snprintf(G.save_dir, sizeof(G.save_dir), "%s", v);
        else if (strcmp(k, "savestate_directory") == 0) snprintf(G.state_dir, sizeof(G.state_dir), "%s", v);
        else if (strcmp(k, "system_directory") == 0) snprintf(G.system_dir, sizeof(G.system_dir), "%s", v);
        else if (strcmp(k, "video_rotation") == 0) {
            int r = atoi(v);
            G.turn = (r == 3) ? 1 : (r == 1) ? -1 : 0;
        }
    }
    fclose(f);
}

static int resolve_turn_env(void)
{
    const char *r = getenv("OPENATM_PORT_ROTATION");
    if (r) {
        if (strcmp(r, "cw") == 0) return 1;
        if (strcmp(r, "ccw") == 0) return -1;
        if (strcmp(r, "normal") == 0) return 0;
    }
    return 0;
}

static void derive_rom_stem(const char *path)
{
    const char *slash = strrchr(path, '/');
    const char *base = slash ? slash + 1 : path;
    snprintf(G.rom_stem, sizeof(G.rom_stem), "%s", base);
    char *dot = strrchr(G.rom_stem, '.');
    if (dot) *dot = '\0';
}

static bool supported_rom(const char *name, const char *extensions)
{
    const char *ext = strrchr(name, '.');
    if (!ext || !extensions) return false;
    ++ext;
    for (const char *candidate = extensions; *candidate;) {
        size_t length = strcspn(candidate, "|");
        if (strlen(ext) == length && strncasecmp(ext, candidate, length) == 0) return true;
        candidate += length;
        if (*candidate) ++candidate;
    }
    return false;
}

static bool browse_roms(const char *directory, const char *extensions, bool desktop)
{
    struct dirent **files = NULL;
    int total = scandir(directory, &files, NULL, alphasort);
    int count = 0;
    for (int i = 0; i < total; ++i) {
        const char *name = files[i]->d_name;
        char path[sizeof(G.rom_path)];
        struct stat st;
        int length = snprintf(path, sizeof(path), "%s/%s", directory, name);
        if (length >= 0 && (size_t)length < sizeof(path) && supported_rom(name, extensions) &&
            stat(path, &st) == 0 && S_ISREG(st.st_mode))
            files[count++] = files[i];
        else
            free(files[i]);
    }
    if (!retro_gl_init(&G.gl, G.turn, 480, 272, desktop)) {
        for (int i = 0; i < count; ++i) free(files[i]);
        free(files);
        return false;
    }
    G.gl_ready = true;
    retro_input_init(&G.input);
    int selected = 0;
    bool picked = false, dirty = true;
    while (!g_quit) {
        if (!retro_x11_poll(&G.gl.x11, &G.gl.surf_w, &G.gl.surf_h)) break;
        if (desktop) {
            G.gl.lw = G.gl.surf_w;
            G.gl.lh = G.gl.surf_h;
        }
        retro_input_poll(&G.input);
        unsigned edge = G.input.menu_edge;
        if (edge & (MENU_KEY_CANCEL | MENU_KEY_TOGGLE)) break;
        if ((edge & MENU_KEY_CONFIRM) && count) {
            snprintf(G.rom_path, sizeof(G.rom_path), "%s/%s", directory, files[selected]->d_name);
            picked = true;
            break;
        }
        if ((edge & MENU_KEY_UP) && selected > 0) { --selected; dirty = true; }
        if ((edge & MENU_KEY_DOWN) && selected + 1 < count) { ++selected; dirty = true; }
        if (dirty) {
            int first = selected > 8 ? selected - 8 : 0;
            menu_begin(game_label("Выбор игры"),"PSP");
            if (!count) menu_row(0,game_label("Нет игр PSP"),"",false);
            for (int i=first;i<count && i<first+9;i++)
                menu_row(i-first,files[i]->d_name,"",i==selected);
            menu_finish(&G.menu);
        }
        retro_gl_present(&G.gl, NULL, 0, 0, 0, G.pix_fmt, false, 0.0f,
                         G.menu.pixels, menu_width, menu_height, dirty);
        dirty = false;
        struct timespec delay = { 0, 16000000L };
        nanosleep(&delay, NULL);
    }
    retro_input_close(&G.input);
    for (int i = 0; i < count; ++i) free(files[i]);
    free(files);
    return picked;
}

int main(int argc, char **argv)
{
    const char *core_path = NULL;
    const char *rom_arg = NULL;
    const char *state_arg = NULL;
    const char *rom_dir = NULL;
    bool probe_core = false, probe_content = false;
    bool desktop = false;
    openatm_language_load(&game_language, "emulators");
    menu_geometry(openatm_port_number("OPENATM_PORT_WIDTH",320,4096)==480 ? 480 : 320);
    G.turn = resolve_turn_env();
    snprintf(G.profile_dir, sizeof(G.profile_dir), "%s", "/tmp/openatm-retro");
    G.menu.hud_on = getenv("OPENATM_HUD") && strcmp(getenv("OPENATM_HUD"), "1") == 0;

    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--check-core")) {
            probe_core = true;
        } else if (!strcmp(argv[i], "--check-content")) {
            probe_content = true;
        } else if (strcmp(argv[i], "--version") == 0) {
            printf("OpenATM-Retro 1.0 (lightweight libretro SGX runner)\n");
            return 0;
        } else if (strcmp(argv[i], "-L") == 0 && i + 1 < argc) {
            core_path = argv[++i];
        } else if (strcmp(argv[i], "--profile") == 0 && i + 1 < argc) {
            snprintf(G.profile_dir, sizeof(G.profile_dir), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--load-state") == 0 && i + 1 < argc) {
            state_arg = argv[++i];
        } else if (strcmp(argv[i], "--desktop") == 0) {
            desktop = true;
        } else if (strcmp(argv[i], "--browse") == 0 && i + 1 < argc) {
            rom_dir = argv[++i];
        } else if ((strcmp(argv[i], "--config") == 0 || strcmp(argv[i], "--appendconfig") == 0) && i + 1 < argc) {
            parse_cfg_file(argv[++i]);
        } else if (strncmp(argv[i], "--max-frames=", 13) == 0) {
            G.max_frames = (unsigned)atoi(argv[i] + 13);
        } else if (strcmp(argv[i], "--max-frames") == 0 && i + 1 < argc) {
            G.max_frames = (unsigned)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--verbose") == 0) {
            G.verbose = true;
        } else if (argv[i][0] != '-') {
            rom_arg = argv[i];
        }
    }
    if (!core_path || (!probe_core && !rom_arg && !rom_dir) || (probe_content && !rom_arg)) {
        fprintf(stderr, "Usage: %s -L <core.so> [--profile <dir>] <rom> or --browse <dir>\n", argv[0]);
        return 2;
    }

    if (!G.save_dir[0]) snprintf(G.save_dir, sizeof(G.save_dir), "%s", G.profile_dir);
    if (!G.state_dir[0]) snprintf(G.state_dir, sizeof(G.state_dir), "%s", G.profile_dir);
    if (!G.system_dir[0]) snprintf(G.system_dir, sizeof(G.system_dir), "%s/system", G.profile_dir);
    if (!G.opts.path[0]) {
        char opt_p[512];
        snprintf(opt_p, sizeof(opt_p), "%s/core.opt", G.profile_dir);
        retro_opt_load_file(&G.opts, opt_p);
    }
    mkdir_p(G.profile_dir);
    mkdir_p(G.save_dir);
    mkdir_p(G.state_dir);
    mkdir_p(G.system_dir);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    const char *compat = getenv("OPENATM_CORE_COMPAT");
    if (compat && *compat && !dlopen(compat, RTLD_NOW | RTLD_GLOBAL)) {
        fprintf(stderr, "openatm-retro: %s\n", dlerror());
        return 1;
    }
    if (G.verbose) fprintf(stderr, "Loading %s\n", core_path);
    G.core_so = dlopen(core_path, RTLD_NOW | RTLD_LOCAL);
    if (!G.core_so) {
        fprintf(stderr, "openatm-retro: dlopen(%s): %s\n", core_path, dlerror());
        return 1;
    }
    *(void **)(&G.p_retro_init) = dlsym(G.core_so, "retro_init");
    *(void **)(&G.p_retro_deinit) = dlsym(G.core_so, "retro_deinit");
    *(void **)(&G.p_retro_api_version) = dlsym(G.core_so, "retro_api_version");
    *(void **)(&G.p_retro_get_system_info) = dlsym(G.core_so, "retro_get_system_info");
    *(void **)(&G.p_retro_get_system_av_info) = dlsym(G.core_so, "retro_get_system_av_info");
    *(void **)(&G.p_retro_set_environment) = dlsym(G.core_so, "retro_set_environment");
    *(void **)(&G.p_retro_set_video_refresh) = dlsym(G.core_so, "retro_set_video_refresh");
    *(void **)(&G.p_retro_set_audio_sample) = dlsym(G.core_so, "retro_set_audio_sample");
    *(void **)(&G.p_retro_set_audio_sample_batch) = dlsym(G.core_so, "retro_set_audio_sample_batch");
    *(void **)(&G.p_retro_set_input_poll) = dlsym(G.core_so, "retro_set_input_poll");
    *(void **)(&G.p_retro_set_input_state) = dlsym(G.core_so, "retro_set_input_state");
    *(void **)(&G.p_retro_set_controller_port_device) = dlsym(G.core_so, "retro_set_controller_port_device");
    *(void **)(&G.p_retro_reset) = dlsym(G.core_so, "retro_reset");
    *(void **)(&G.p_retro_run) = dlsym(G.core_so, "retro_run");
    *(void **)(&G.p_retro_serialize_size) = dlsym(G.core_so, "retro_serialize_size");
    *(void **)(&G.p_retro_serialize) = dlsym(G.core_so, "retro_serialize");
    *(void **)(&G.p_retro_unserialize) = dlsym(G.core_so, "retro_unserialize");
    *(void **)(&G.p_retro_load_game) = dlsym(G.core_so, "retro_load_game");
    *(void **)(&G.p_retro_unload_game) = dlsym(G.core_so, "retro_unload_game");
    *(void **)(&G.p_retro_get_memory_data) = dlsym(G.core_so, "retro_get_memory_data");
    *(void **)(&G.p_retro_get_memory_size) = dlsym(G.core_so, "retro_get_memory_size");

    if (!G.p_retro_init || !G.p_retro_load_game || !G.p_retro_run ||
        !G.p_retro_get_system_info || !G.p_retro_get_system_av_info ||
        !G.p_retro_set_environment || !G.p_retro_set_video_refresh ||
        !G.p_retro_set_audio_sample || !G.p_retro_set_audio_sample_batch ||
        !G.p_retro_set_input_poll || !G.p_retro_set_input_state ||
        !G.p_retro_deinit || !G.p_retro_unload_game) {
        fprintf(stderr, "openatm-retro: missing libretro entry points in %s\n", core_path);
        return 1;
    }

    if (G.verbose) fprintf(stderr, "Reading system info\n");
    struct retro_system_info sys_info = {0};
    G.p_retro_get_system_info(&sys_info);
    if (probe_core) {
        printf("%s %s extensions=%s fullpath=%d block_extract=%d\n",
               sys_info.library_name ? sys_info.library_name : "?",
               sys_info.library_version ? sys_info.library_version : "?",
               sys_info.valid_extensions ? sys_info.valid_extensions : "",
               sys_info.need_fullpath, sys_info.block_extract);
        return sys_info.library_name ? 0 : 1;
    }
    snprintf(G.core_title, sizeof(G.core_title), "%s", sys_info.library_name ? sys_info.library_name : "OpenATM");
    if (rom_arg) snprintf(G.rom_path, sizeof(G.rom_path), "%s", rom_arg);
    else if (!browse_roms(rom_dir, sys_info.valid_extensions, desktop)) {
        retro_gl_close(&G.gl);
        dlclose(G.core_so);
        return G.gl_ready ? 0 : 1;
    }
    const char *cart = getenv("OPENATM_CART_SOURCE");
    derive_rom_stem(cart && *cart ? cart : G.rom_path);

    G.p_retro_set_environment(environ_cb);
    G.p_retro_set_video_refresh(video_refresh_cb);
    G.p_retro_set_audio_sample(audio_sample_cb);
    G.p_retro_set_audio_sample_batch(audio_batch_cb);
    G.p_retro_set_input_poll(input_poll_cb);
    G.p_retro_set_input_state(input_state_cb);

    G.p_retro_init();

    void *rom_buf = NULL;
    struct retro_game_info game = { .path = G.rom_path };
    if (!sys_info.need_fullpath) {
        FILE *f = fopen(G.rom_path, "rb");
        if (!f) {
            fprintf(stderr, "openatm-retro: failed to open ROM %s: %s\n", G.rom_path, strerror(errno));
            return 1;
        }
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        rom_buf = sz > 0 ? malloc((size_t)sz) : NULL;
        if (!rom_buf || fread(rom_buf, 1, (size_t)sz, f) != (size_t)sz) {
            fclose(f); free(rom_buf); return 1;
        }
        fclose(f);
        game.data = rom_buf;
        game.size = (size_t)sz;
    }

    if (!G.p_retro_load_game(&game)) {
        fprintf(stderr, "openatm-retro: retro_load_game failed for %s\n", G.rom_path);
        free(rom_buf);
        return 1;
    }
    free(rom_buf);
    if (probe_content) {
        if (getenv("OPENATM_TEST_STATE")) {
            size_t n = G.p_retro_serialize_size ? G.p_retro_serialize_size() : 0;
            if (!n || !G.p_retro_serialize || !G.p_retro_unserialize) return 1;
            char path[] = "/tmp/openatm-test-save.XXXXXX";
            int fd = mkstemp(path);
            if (fd < 0) return 1;
            close(fd);
            void *state = malloc(n);
            bool ok = state && G.p_retro_serialize(state, n) && write_save(path, state, n)
                      && load_state_file(path);
            free(state);
            unlink(path);
            if (!ok) return 1;
            printf("STATE_OK %s\n", G.core_title);
        }
        G.p_retro_unload_game();
        G.p_retro_deinit();
        printf("CONTENT_OK %s\n", G.core_title);
        return 0;
    }

    struct retro_system_av_info av = {0};
    G.p_retro_get_system_av_info(&av);
    G.aspect_ratio = av.geometry.aspect_ratio;
    G.fps = av.timing.fps;

    unsigned width = av.geometry.max_width ? av.geometry.max_width : 640;
    unsigned height = av.geometry.max_height ? av.geometry.max_height : 480;
    if (G.gl_ready ? (G.gl.hw_enabled && !retro_gl_alloc_hw_fbo(&G.gl, width, height))
                   : !retro_gl_init(&G.gl, G.turn, width, height, desktop)) {
        fprintf(stderr, "openatm-retro: GL init failed\n");
        return 1;
    }
    G.gl_ready = true;
    G.menu.hud_on = G.gl.hud_on;
    menu_preferences(false);

    if (G.hw_cb.context_reset) {
        if (G.gl.hw_fbo) glBindFramebuffer(GL_FRAMEBUFFER, G.gl.hw_fbo);
        G.hw_cb.context_reset();
    }

    retro_input_init(&G.input);
    retro_audio_init(&G.audio, (unsigned)(av.timing.sample_rate > 100.0 ? av.timing.sample_rate : 44100.0));
    load_sram();
    if (G.p_retro_set_controller_port_device)
        G.p_retro_set_controller_port_device(0, RETRO_DEVICE_JOYPAD);

    bool state_ok = !state_arg || load_state_file(state_arg);
    if (state_arg) fprintf(stderr, "openatm-retro: Loading initial state %s\n", state_ok ? "succeeded" : "failed");
    unsigned frames = 0;
    uint64_t deadline = 0;
    struct retro_test test = {0};
    if (getenv("OPENATM_RETRO_TEST_SECONDS")) retro_test_init(&test);
    if (test.seconds && getenv("OPENATM_RETRO_TEST_SCENE")) {
        /* Mupen initializes its emulated memory during the first retro_run. */
        for (unsigned i = 0; i < 20 && !g_quit; ++i) G.p_retro_run();
        test.replay = fopen("scene.pad", "rb");
        state_ok = test.replay && load_state_file("scene.state");
        fprintf(stderr, "TEST scene_loaded=%d\n", state_ok);
    }
    while (state_ok && !g_quit) {
        if (G.max_frames && frames >= G.max_frames) break;
        if (desktop) {
            if (!retro_x11_poll(&G.gl.x11, &G.gl.surf_w, &G.gl.surf_h)) break;
            G.gl.lw = G.gl.surf_w;
            G.gl.lh = G.gl.surf_h;
        }

        /* Some fbdev WSEGL drivers return before vblank. Follow the
         * core's clock, including PAL and duplicate frames, without
         * accumulating sleep jitter or a backlog across a pause. */
        if (!G.menu.open && G.fps >= 1 && G.fps <= 240) {
            uint64_t now = retro_gl_now_us();
            unsigned period = (unsigned)(1000000.0 / G.fps + 0.5);
            if (now > deadline + 2 * period) deadline = now;
            if (deadline > now) {
                uint64_t wait = deadline - now;
                struct timespec left = { wait / 1000000, (wait % 1000000) * 1000 };
                while (nanosleep(&left, &left) && errno == EINTR && !g_quit) {}
            }
            deadline += period;
        } else deadline = 0;
        if (test.seconds && !retro_test_step(&test, frames, G.fps)) break;
        retro_input_poll(&G.input);
        if (test.replay) retro_test_input(&test, frames);
        if (!G.menu.open) {
            G.p_retro_run();
            ++frames;
            if (G.input.menu_edge & MENU_KEY_TOGGLE) {
                if (test.stage == 2) G.gl.capture = "menu.rgba";
                G.menu.open = true;
                G.menu.page = 0;
                G.menu.status[0] = '\0';
                G.menu.dirty = true;
                retro_audio_set_paused(&G.audio, true);
                retro_menu_render(&G.menu, &G.opts, G.core_title);
                retro_gl_present(&G.gl, NULL, 0, 0, 0, G.pix_fmt, G.menu.stretch_full, G.aspect_ratio,
                                 G.menu.pixels, menu_width, menu_height, true);
            }
        } else {
            int slot = G.menu.slot;
            bool full = G.menu.stretch_full, hud = G.menu.hud_on;
            enum retro_menu_action act = retro_menu_step(&G.menu, G.input.menu_edge, &G.opts, G.opts.path);
            if (slot != G.menu.slot || full != G.menu.stretch_full || hud != G.menu.hud_on)
                menu_preferences(true);
            if (act == MENU_ACT_SAVE_STATE) do_save_state(G.menu.slot);
            else if (act == MENU_ACT_LOAD_STATE) do_load_state(G.menu.slot);
            else if (act == MENU_ACT_RESET && G.p_retro_reset) G.p_retro_reset();
            else if (act == MENU_ACT_EXIT) { g_quit = 1; break; }

            G.gl.hud_on = G.menu.hud_on;
            if (act == MENU_ACT_RESUME || act == MENU_ACT_RESET) {
                retro_audio_set_paused(&G.audio, false);
            } else {
                bool dirty = G.menu.dirty;
                if (dirty) retro_menu_render(&G.menu, &G.opts, G.core_title);
                retro_gl_present(&G.gl, NULL, 0, 0, 0, G.pix_fmt, G.menu.stretch_full, G.aspect_ratio,
                                 G.menu.pixels, menu_width, menu_height, dirty);
                struct timespec ts = { 0, 16000000L };
                nanosleep(&ts, NULL);
            }
        }
    }

    if (G.opts.updated) retro_opt_save_file(&G.opts, G.opts.path);
    save_sram();
    retro_audio_close(&G.audio);
    if (test.seconds) retro_test_close(&test);
    retro_input_close(&G.input);
    if (G.hw_cb.context_destroy) G.hw_cb.context_destroy();
    G.p_retro_unload_game();
    G.p_retro_deinit();
    retro_gl_close(&G.gl);
    dlclose(G.core_so);
    return state_ok ? 0 : 1;
}
