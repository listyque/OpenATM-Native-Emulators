/* Run under qemu-arm with the board's libasound and qa-silent.conf. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "retro_audio.h"

int main(void)
{
    if (!getenv("ALSA_CONFIG_PATH") || !access("/dev/snd", F_OK)) return 2;
    setenv("OPENATM_RETRO_TEST_SECONDS", "1", 1);
    for (unsigned rate = 44100; rate <= 48000; rate += 3900) {
        struct retro_audio a;
        if (!retro_audio_init(&a, rate)) return 3;
        int16_t samples[2048];
        for (unsigned i = 0; i < 2048; ++i) samples[i] = i & 1 ? 128 : -128;
        retro_audio_push(&a, samples, 1024);
        for (int i = 0; i < 1000 && a.written < 1024; ++i) usleep(1000);
        retro_audio_close(&a);
        if (a.active != 2048 || a.written != 1024 || a.errors || a.dropped) return 4;
        printf("Silent PCM at %u Hz accepted %u active samples\n", rate, a.active);
    }
    return 0;
}
