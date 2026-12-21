#ifndef OPENATM_RETRO_AUDIO_H
#define OPENATM_RETRO_AUDIO_H

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    RETRO_AUDIO_RING_FRAMES = 8192,
    RETRO_ALSA_FMT_S16_LE = 2,
    RETRO_ALSA_FMT_S32_LE = 10,
    RETRO_ALSA_RW_INTERLEAVED = 3,
    RETRO_ALSA_PLAYBACK = 0
};

struct retro_audio_ring {
    int16_t samples[RETRO_AUDIO_RING_FRAMES * 2];
    size_t read_pos;
    size_t pending;
};

static inline size_t retro_audio_ring_push(struct retro_audio_ring *r, const int16_t *data, size_t frames)
{
    size_t space = RETRO_AUDIO_RING_FRAMES - r->pending;
    size_t take = frames < space ? frames : space;
    size_t left = take;
    size_t wp = (r->read_pos + r->pending) % RETRO_AUDIO_RING_FRAMES;
    while (left) {
        size_t contig = RETRO_AUDIO_RING_FRAMES - wp;
        size_t chunk = left < contig ? left : contig;
        memcpy(r->samples + wp * 2, data, chunk * 2 * sizeof(int16_t));
        data += chunk * 2;
        left -= chunk;
        wp = 0;
    }
    r->pending += take;
    return take;
}

static inline size_t retro_audio_ring_pop(struct retro_audio_ring *r, int16_t *dst, size_t max_frames)
{
    size_t take = r->pending < max_frames ? r->pending : max_frames;
    size_t left = take;
    while (left) {
        size_t contig = RETRO_AUDIO_RING_FRAMES - r->read_pos;
        size_t chunk = left < contig ? left : contig;
        memcpy(dst, r->samples + r->read_pos * 2, chunk * 2 * sizeof(int16_t));
        dst += chunk * 2;
        r->read_pos = (r->read_pos + chunk) % RETRO_AUDIO_RING_FRAMES;
        r->pending -= chunk;
        left -= chunk;
    }
    return take;
}

#ifndef OPENATM_RETRO_HOST_ONLY

struct retro_audio {
    struct retro_audio_ring ring;
    pthread_mutex_t lock;
    pthread_cond_t ready;
    pthread_t thread;
    bool running, stop, paused, is_s32;
    unsigned rate;
    bool trace;
    unsigned peak;
    _Atomic unsigned written, dropped, active, errors, underruns;
    void *lib;
    void *pcm;
    int (*fn_close)(void *);
    int (*fn_prepare)(void *);
    int (*fn_recover)(void *, int, int);
    int (*fn_drop)(void *);
    long (*fn_writei)(void *, const void *, unsigned long);
};

static void *retro_audio_thread(void *arg)
{
    struct retro_audio *a = (struct retro_audio *)arg;
    int16_t tmp16[1024 * 2];
    int32_t tmp32[1024 * 2];

    for (;;) {
        pthread_mutex_lock(&a->lock);
        while (!a->stop && (a->paused || a->ring.pending == 0))
            pthread_cond_wait(&a->ready, &a->lock);
        if (a->stop && a->ring.pending == 0) {
            pthread_mutex_unlock(&a->lock);
            break;
        }
        size_t got = retro_audio_ring_pop(&a->ring, tmp16, 1024);
        pthread_mutex_unlock(&a->lock);

        if (!got || !a->pcm) continue;
        const void *ptr = tmp16;
        if (a->is_s32) {
            /* -8.5 dB headroom matches ATC2603C DAC / 1W speaker calibration */
            for (size_t i = 0; i < got * 2; ++i)
                tmp32[i] = (int32_t)tmp16[i] * 24576;
            ptr = tmp32;
        }
        size_t off = 0;
        while (off < got) {
            const char *byte_ptr = (const char *)ptr + off * (a->is_s32 ? 8u : 4u);
            long wrote = a->fn_writei(a->pcm, byte_ptr, (unsigned long)(got - off));
            if (wrote < 0) {
                ++a->errors;
                if (wrote == -EPIPE) ++a->underruns;
                if (a->fn_recover(a->pcm, (int)wrote, 1) < 0) {
                    a->fn_prepare(a->pcm);
                    break;
                }
            } else if (wrote == 0) {
                break;
            } else {
                if (a->trace) {
                    unsigned active = 0;
                    for (size_t i = off * 2; i < (off + wrote) * 2; ++i) {
                        unsigned mag = (unsigned)abs(tmp16[i]);
                        if (mag > a->peak) a->peak = mag;
                        if (mag > 32) ++active;
                    }
                    a->active += active;
                    a->written += (unsigned)wrote;
                }
                off += (size_t)wrote;
            }
        }
    }
    return NULL;
}

static inline bool retro_audio_init(struct retro_audio *a, unsigned rate)
{
    memset(a, 0, sizeof(*a));
    pthread_mutex_init(&a->lock, NULL);
    pthread_cond_init(&a->ready, NULL);
    a->trace = getenv("OPENATM_RETRO_TEST_SECONDS") != NULL;
    a->rate = rate ? rate : 44100;

    a->lib = dlopen("libasound.so.2", RTLD_LOCAL | RTLD_NOW);
    if (!a->lib) {
        fprintf(stderr, "openatm-retro: audio disabled (libasound.so.2: %s)\n", dlerror());
        return false;
    }
    typedef int (*open_fn)(void **, const char *, int, int);
    typedef int (*params_fn)(void *, int, int, unsigned, unsigned, int, unsigned);
    open_fn fn_open = (open_fn)dlsym(a->lib, "snd_pcm_open");
    params_fn fn_params = (params_fn)dlsym(a->lib, "snd_pcm_set_params");
    a->fn_close = (int (*)(void *))dlsym(a->lib, "snd_pcm_close");
    a->fn_prepare = (int (*)(void *))dlsym(a->lib, "snd_pcm_prepare");
    a->fn_recover = (int (*)(void *, int, int))dlsym(a->lib, "snd_pcm_recover");
    a->fn_drop = (int (*)(void *))dlsym(a->lib, "snd_pcm_drop");
    a->fn_writei = (long (*)(void *, const void *, unsigned long))dlsym(a->lib, "snd_pcm_writei");
    if (!fn_open || !fn_params || !a->fn_close || !a->fn_prepare || !a->fn_recover || !a->fn_writei) {
        dlclose(a->lib); a->lib = NULL; return false;
    }
    if (fn_open(&a->pcm, "default", RETRO_ALSA_PLAYBACK, 0) != 0) {
        fprintf(stderr, "openatm-retro: snd_pcm_open(default) failed\n");
        dlclose(a->lib); a->lib = NULL; a->pcm = NULL; return false;
    }
    if (fn_params(a->pcm, RETRO_ALSA_FMT_S32_LE, RETRO_ALSA_RW_INTERLEAVED, 2, a->rate, 1, 80000) == 0) {
        a->is_s32 = true;
    } else if (fn_params(a->pcm, RETRO_ALSA_FMT_S16_LE, RETRO_ALSA_RW_INTERLEAVED, 2, a->rate, 1, 80000) == 0) {
        a->is_s32 = false;
    } else {
        fprintf(stderr, "openatm-retro: snd_pcm_set_params failed for rate %u\n", a->rate);
        a->fn_close(a->pcm); a->pcm = NULL; dlclose(a->lib); a->lib = NULL; return false;
    }
    a->running = pthread_create(&a->thread, NULL, retro_audio_thread, a) == 0;
    fprintf(stderr, "openatm-retro: ALSA %u Hz %s\n", a->rate, a->is_s32 ? "S32_LE" : "S16_LE");
    return a->running;
}

static inline void retro_audio_push(struct retro_audio *a, const int16_t *data, size_t frames)
{
    if (!a->running || !frames || a->paused) return;
    pthread_mutex_lock(&a->lock);
    a->dropped += frames - retro_audio_ring_push(&a->ring, data, frames);
    pthread_cond_signal(&a->ready);
    pthread_mutex_unlock(&a->lock);
}

static inline void retro_audio_set_paused(struct retro_audio *a, bool paused)
{
    if (!a->running) return;
    pthread_mutex_lock(&a->lock);
    a->paused = paused;
    if (paused) {
        a->ring.read_pos = 0;
        a->ring.pending = 0;
        if (a->pcm && a->fn_drop) { a->fn_drop(a->pcm); a->fn_prepare(a->pcm); }
    } else {
        pthread_cond_signal(&a->ready);
    }
    pthread_mutex_unlock(&a->lock);
}

static inline void retro_audio_close(struct retro_audio *a)
{
    if (a->running) {
        pthread_mutex_lock(&a->lock);
        a->stop = true;
        a->paused = false;
        pthread_cond_broadcast(&a->ready);
        pthread_mutex_unlock(&a->lock);
        pthread_join(a->thread, NULL);
        a->running = false;
    }
    if (a->pcm && a->fn_close) a->fn_close(a->pcm);
    if (a->lib) dlclose(a->lib);
    a->pcm = NULL;
    a->lib = NULL;
}

#endif
#endif
