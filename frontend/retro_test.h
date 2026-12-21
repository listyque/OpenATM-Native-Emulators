/* Opt-in SGX test. Use an empty working directory on tmpfs. Replay
 * through the production evdev adapter. Both captures follow timing. */
struct retro_test {
    unsigned seconds, frames, swaps, stage, index, slow;
    uint64_t origin, start, previous, deadline;
    uint64_t video_us, swap_us;
    unsigned errors, dropped, warmup;
    unsigned written, active, underruns, rendered;
    FILE *replay;
    unsigned intervals[180];
    int writer;
};

/* Fixture states are captured after entering gameplay. Replay one RetroPad
 * snapshot per emulated tick, regardless of the host's rendering rate. */
static void retro_test_input(struct retro_test *t, unsigned frames)
{
    if (!t->replay || t->stage) return;
    int16_t pad[3];
    if (fread(pad, sizeof pad, 1, t->replay) != 1) {
        fprintf(stderr, "TEST invalid replay at %u\n", frames);
        g_quit = 1;
        return;
    }
    for (unsigned i = 0; i < 16; ++i) G.input.joy[i] = ((uint16_t)pad[0] >> i) & 1;
    G.input.analog[0][0] = pad[1];
    G.input.analog[0][1] = pad[2];
}

static int compare_interval(const void *a, const void *b)
{
    unsigned x = *(const unsigned *)a, y = *(const unsigned *)b;
    return (x > y) - (x < y);
}

static void retro_test_init(struct retro_test *t)
{
    int p[2];
    unsigned seconds = (unsigned)atoi(getenv("OPENATM_RETRO_TEST_SECONDS"));
    if (!seconds || seconds > 120 || pipe(p)) return;
    if (fcntl(p[0], F_SETFL, O_NONBLOCK) < 0) {
        close(p[0]); close(p[1]); return;
    }
    retro_input_close(&G.input);
    G.input.fds[0] = p[0];
    G.input.adc_path[0] = 0;
    t->writer = p[1];
    t->seconds = seconds;
    const char *delay = getenv("OPENATM_RETRO_WARMUP_MS");
    t->warmup = delay ? (unsigned)atoi(delay) : 6000;
    if (t->warmup < 6000 || t->warmup > 60000) t->warmup = 6000;
    t->origin = retro_gl_now_us();
    fprintf(stderr, "TEST begin\n");
}

static void retro_test_key(struct retro_test *t, unsigned code, int value)
{
    struct input_event ev = {.type=EV_KEY, .code=code, .value=value};
    if (write(t->writer, &ev, sizeof ev) != sizeof ev) g_quit = 1;
}

static bool retro_test_step(struct retro_test *t, unsigned frames, double fps)
{
    static const unsigned intro[][3] = {
        {600,BTN_START,1}, {720,BTN_START,0}, {1500,BTN_START,1}, {1620,BTN_START,0},
        {2400,OPENATM_BUTTON_A,1}, {2550,OPENATM_BUTTON_A,0},
        {3300,BTN_START,1}, {3420,BTN_START,0}, {4500,OPENATM_BUTTON_B,1},
        {4650,OPENATM_BUTTON_B,0}, {5300,KEY_RIGHT,1}, {5600,KEY_RIGHT,0},
        {7050,BTN_SELECT,1}, {7240,BTN_SELECT,0}, {8050,BTN_START,1}, {8200,BTN_START,0},
        {10400,OPENATM_BUTTON_A,1}, {10600,OPENATM_BUTTON_A,0},
        {12800,BTN_SELECT,1}, {13000,BTN_SELECT,0}, {13500,BTN_START,1}, {13600,BTN_START,0},
        {16200,OPENATM_BUTTON_B,1}, {16400,OPENATM_BUTTON_B,0}
    };
    uint64_t now = retro_gl_now_us();
    unsigned ms = (now - t->origin) / 1000;
    while (!t->replay && t->index < sizeof intro / sizeof intro[0] && ms >= intro[t->index][0]) {
        const unsigned *ev = intro[t->index++];
        retro_test_key(t, ev[1], ev[2]);
    }
    if (t->replay) {
        if (frames == 20) G.gl.capture = "start.rgba";
        if (frames < 60) return true;
    } else if (ms < t->warmup) return true;
    if (!t->start) {
        t->start = t->previous = now;
        t->frames = frames;
        t->errors = G.audio.errors;
        t->dropped = G.audio.dropped;
        t->underruns = G.audio.underruns;
        t->written = G.audio.written;
        t->active = G.audio.active;
        t->rendered = G.rendered;
        t->swaps = G.gl.presented;
        t->video_us = G.gl.video_us;
        t->swap_us = G.gl.swap_us;
        if (t->replay) fprintf(stderr, "TEST gameplay begin\n");
    }
    if (!t->stage) {
        unsigned elapsed = frames - t->frames;
        if (t->replay && elapsed && elapsed <= 180) t->intervals[elapsed - 1] = now - t->previous;
        if (now - t->previous > 25000) t->slow++;
        t->previous = now;
        if (t->replay ? elapsed < 180 : now - t->start < t->seconds * 1000000ULL) return true;
        double sec = (now - t->start) / 1e6;
        if (t->replay) {
            qsort(t->intervals, 180, sizeof(unsigned), compare_interval);
            fprintf(stderr, "TEST frontend_video_ms=%.2f included_swap_ms=%.2f\n",
                    (G.gl.video_us - t->video_us) / 1000., (G.gl.swap_us - t->swap_us) / 1000.);
            fprintf(stderr, "TEST gameplay ticks=%u video=%u swaps=%u p95_tick_us=%u\n",
                    elapsed, G.rendered - t->rendered, G.gl.presented - t->swaps, t->intervals[170]);
        }
        fprintf(stderr, "TEST pcm_rate=%u written=%u active_samples=%u underruns=%u\n",
                G.audio.rate, G.audio.written - t->written, G.audio.active - t->active,
                G.audio.underruns - t->underruns);
        fprintf(stderr, "TEST target=%.3f ticks=%.3f swaps=%.3f seconds=%.3f over25ms=%u\n",
                fps, (frames - t->frames) / sec, (G.gl.presented - t->swaps) / sec, sec, t->slow);
        fprintf(stderr, "TEST window_errors=%u window_dropped=%u\n",
                G.audio.errors - t->errors, G.audio.dropped - t->dropped);
        G.gl.capture = "game.rgba";
        t->deadline = now + 2500000;
        t->stage = 1;
    } else if (t->stage == 1 && (!G.gl.capture || now >= t->deadline)) {
        G.gl.capture = NULL;
        retro_test_key(t, BTN_START, 1);
        t->deadline = now + 3000000;
        t->stage = 2;
    } else if (t->stage == 2 && (G.menu.open || now >= t->deadline)) {
        fprintf(stderr, "TEST menu=%d\n", G.menu.open);
        retro_test_key(t, BTN_START, 0);
        t->stage = 3;
    } else if (t->stage >= 3 && t->stage < 9) {
        retro_test_key(t, KEY_UP, t->stage++ & 1);
    } else if (t->stage == 9) {
        G.gl.capture = "options.rgba";
        retro_test_key(t, G.input.confirm_code, 1);
        t->stage++;
    } else if (t->stage == 10) {
        fprintf(stderr, "TEST options=%d\n", G.menu.page == 1);
        retro_test_key(t, G.input.confirm_code, 0);
        retro_test_key(t, G.input.cancel_code, 1);
        t->stage++;
    } else if (t->stage == 11) {
        retro_test_key(t, G.input.cancel_code, 0);
        t->stage++;
    } else if (t->stage == 12) {
        retro_test_key(t, G.input.cancel_code, 1);
        t->stage++;
    } else if (t->stage == 13) {
        fprintf(stderr, "TEST resume=%d\n", !G.menu.open);
        retro_test_key(t, G.input.cancel_code, 0);
        t->stage = 14;
    } else if (t->stage == 14) return false;
    return true;
}

static void retro_test_close(struct retro_test *t)
{
    if (t->replay) fclose(t->replay);
    close(t->writer);
    fprintf(stderr, "TEST written=%u active_samples=%u peak=%u errors=%u dropped=%u\n",
            G.audio.written, G.audio.active, G.audio.peak, G.audio.errors, G.audio.dropped);
}
