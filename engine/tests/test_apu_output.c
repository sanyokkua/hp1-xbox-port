/* SPDX-License-Identifier: MIT */
/* Host audio output (apu_xaudio2.c): the volume and limiter on the way out, and on the SDL path the queue limit,
 * the counters and the RECOMP_AUDIO_DUMP capture. The SDL part runs on SDL's "dummy" driver, which drains the queue
 * in real time without a sound card; it is skipped (exit 77) when SDL cannot open even that.
 * The test includes apu_xaudio2.c to see the capture state, with three fakes in front of it: SDL_QueueAudio can be
 * made to refuse a block, fwrite to stop short and fclose to fail. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

size_t fake_fwrite(const void *p, size_t size, size_t n, FILE *f);
int fake_fclose(FILE *f);
#define SDL_QueueAudio fake_SDL_QueueAudio
#define fwrite fake_fwrite
#define fclose fake_fclose
#include "apu_xaudio2.c"
#undef SDL_QueueAudio
#undef fwrite
#undef fclose

static int fake_queue_fails, fake_write_short, fake_close_fails;

#if !defined(_WIN32)
extern DECLSPEC int SDLCALL SDL_QueueAudio(SDL_AudioDeviceID dev, const void *data, Uint32 len);

int fake_SDL_QueueAudio(SDL_AudioDeviceID dev, const void *data, Uint32 len)
{
    if (fake_queue_fails)
        return SDL_SetError("fake refusal");
    return SDL_QueueAudio(dev, data, len);
}
#endif

size_t fake_fwrite(const void *p, size_t size, size_t n, FILE *f)
{
    size_t done = fwrite(p, size, fake_write_short && n > 1 ? n / 2 : n, f);
    return done;
}

int fake_fclose(FILE *f)
{
    int rc = fclose(f);
    return fake_close_fails ? EOF : rc;
}

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static int16_t expect_out(int16_t in, float vol)
{
    float x = (float)in * vol;
    return (int16_t)apu_soft_limit(x, 0.8f * 32767.0f, 32767.0f);
}

static void test_safety(void)
{
    int16_t in[8] = { 0, 3, -3, 1000, -32768, 32767, 20000, -26000 }, out[8];

    /* default 0.5: multiply, then truncate toward zero */
    apu_output_safety(in, out, 8);
    CHECK(out[0] == 0);
    CHECK(out[1] == 1);          /* 1.5 -> 1 */
    CHECK(out[2] == -1);         /* -1.5 -> -1 */
    CHECK(out[3] == 500);
    CHECK(out[4] == -16384);
    CHECK(out[5] == 16383);      /* 16383.5 */
    CHECK(out[6] == 10000);

    /* full volume: linear below the knee (26213.6), bent above it, never full scale */
    xa2_set_master_volume(1.0f);
    apu_output_safety(in, out, 8);
    CHECK(out[6] == 20000);
    CHECK(out[7] == -26000);
    CHECK(out[5] == expect_out(32767, 1.0f));
    CHECK(out[5] < 32767 && out[5] > 26213);
    CHECK(out[4] == expect_out(-32768, 1.0f));
    CHECK(out[4] > -32767);

    /* the setter clamps */
    xa2_set_master_volume(2.0f);
    apu_output_safety(in, out, 8);
    CHECK(out[6] == 20000);
    xa2_set_master_volume(-1.0f);
    apu_output_safety(in, out, 8);
    CHECK(out[6] == 0 && out[5] == 0);

    /* mute wins over the volume and keeps it */
    xa2_set_master_volume(0.25f);
    xa2_set_mute(1);
    apu_output_safety(in, out, 8);
    for (int i = 0; i < 8; i++) CHECK(out[i] == 0);
    xa2_set_mute(0);
    apu_output_safety(in, out, 8);
    CHECK(out[3] == 250);

    /* in place */
    int16_t buf[4] = { 4000, -4000, 32767, 7 };
    xa2_set_master_volume(0.5f);
    apu_output_safety(buf, buf, 4);
    CHECK(buf[0] == 2000 && buf[1] == -2000 && buf[2] == 16383 && buf[3] == 3);
}

static void sleep_ms(int ms)
{
    struct timespec ts = { 0, ms * 1000000L };
    nanosleep(&ts, NULL);
}

/* Block k, frame i: a ramp that is different on every frame of the second, one sample per block at full scale. */
static void fill_block(int16_t blk[256][2], int k)
{
    for (int i = 0; i < 256; i++) {
        int f = k * 256 + i;
        blk[i][0] = (int16_t)(f % 20000 - 10000);
        blk[i][1] = (int16_t)(-(f % 15000));
    }
    blk[17][0] = 32767;
}

static int test_sdl(const char *dump_path)
{
    int16_t blk[256][2];
    Xa2Stats st;
    char spec[600];

    /* Initialization leaves the backend inactive. */
    setenv("RECOMP_AUDIO", "0", 1);
    CHECK(xa2_init() == 0);
    CHECK(!xa2_is_active());
    CHECK(xa2_queued() == 0);
    unsetenv("RECOMP_AUDIO");

    setenv("SDL_AUDIODRIVER", "dummy", 1);
    setenv("RECOMP_AUDIO_BLOCKS", "4", 1);
    setenv("RECOMP_AUDIO_VOLUME", "100", 1);
    /* one second of PCM from the start of the stream */
    snprintf(spec, sizeof spec, "%s,0,1", dump_path);
    setenv("RECOMP_AUDIO_DUMP", spec, 1);
    remove(dump_path);
    if (!xa2_init()) {
        fprintf(stderr, "apu_output: SDL dummy audio unavailable, SDL part skipped\n");
        return 77;
    }
    CHECK(xa2_init() == 1);           /* idempotent */
    CHECK(xa2_is_active());
    CHECK(xa2_queue_target() == 4);
    CHECK(xa2_get_buffer_size() == 256);

    /* 188 blocks of 256 = 48128 frames > 48000: the dump fills on the last one and is written */
    int accepted = 0, refused = 0, maxq = 0;
    for (int tries = 0; accepted < 188 && tries < 20000; tries++) {
        int q = xa2_queued();
        if (q > maxq) maxq = q;
        fill_block(blk, accepted);
        if (xa2_submit_samples(&blk[0][0], 256))
            accepted++;
        else {
            refused++;
            sleep_ms(2);
        }
    }
    CHECK(accepted == 188);
    CHECK(maxq <= 4 * 4);             /* never past 4 x target */

    xa2_get_stats(&st);
    CHECK(st.submitted == 188);
    CHECK(st.samples == 188 * 256);
    CHECK(st.dropped == (uint64_t)refused);
    CHECK(st.clipped == 188);         /* the one 32767 per block */
    CHECK(st.peak == 32767);
    xa2_get_stats(&st);
    CHECK(st.peak == 0);              /* peak resets on read, the rest stays */
    CHECK(st.submitted == 188);

    /* The capture file holds 48,000 s16 stereo frames equal to the limited input at volume 1.0. */
    FILE *f = fopen(dump_path, "rb");
    CHECK(f != NULL);
    if (f) {
        static int16_t got[48000][2];
        size_t n = fread(got, sizeof(int16_t) * 2, 48000, f);
        int extra = fgetc(f);
        fclose(f);
        CHECK(n == 48000);
        CHECK(extra == EOF);
        int bad = 0;
        for (int fr = 0; fr < (int)n && bad < 5; fr++) {
            int k = fr / 256, i = fr % 256;
            if (i == 0) fill_block(blk, k);
            if (got[fr][0] != expect_out(blk[i][0], 1.0f) || got[fr][1] != expect_out(blk[i][1], 1.0f)) {
                fprintf(stderr, "dump frame %d: %d %d\n", fr, got[fr][0], got[fr][1]);
                bad++;
                fails++;
            }
        }
    }

    /* Once the queue is empty, the next submission records one starvation. */
    xa2_get_stats(&st);
    uint64_t underruns_before = st.underruns;   /* a slow host may already have starved the device above */
    for (int w = 0; w < 200 && xa2_queued() > 0; w++)
        sleep_ms(5);
    sleep_ms(30);
    CHECK(xa2_queued() == 0);
    fill_block(blk, 0);
    CHECK(xa2_submit_samples(&blk[0][0], 256) == 1);
    xa2_get_stats(&st);
    CHECK(st.underruns == underruns_before + 1);

    /* A fresh device with a 1 s start: capture begins at frame 48,000, inside block 187. */
    xa2_shutdown();
    CHECK(!xa2_is_active());
    snprintf(spec, sizeof spec, "%s,1,1", dump_path);
    setenv("RECOMP_AUDIO_DUMP", spec, 1);
    remove(dump_path);
    CHECK(xa2_init() == 1);
    accepted = 0;
    for (int tries = 0; accepted < 376 && tries < 40000; tries++) {
        fill_block(blk, accepted);
        if (xa2_submit_samples(&blk[0][0], 256))
            accepted++;
        else
            sleep_ms(2);
    }
    CHECK(accepted == 376);           /* 376 * 256 = 96256 >= 96000 */
    xa2_shutdown();
    f = fopen(dump_path, "rb");
    CHECK(f != NULL);
    if (f) {
        int16_t first[2];
        CHECK(fread(first, sizeof first, 1, f) == 1);
        fseek(f, 0, SEEK_END);
        CHECK(ftell(f) == 48000 * 4);
        fclose(f);
        fill_block(blk, 48000 / 256);                   /* frame 48000 = block 187, frame 128 */
        CHECK(first[0] == expect_out(blk[48000 % 256][0], 1.0f));
        CHECK(first[1] == expect_out(blk[48000 % 256][1], 1.0f));
    }
    remove(dump_path);
    return 0;
}

static void test_dump_write(const char *path)
{
    static const char data[1000] = { 1, 2, 3 };
    FILE *f;

    CHECK(apu_dump_write(path, data, sizeof data) == 1);
    f = fopen(path, "rb");
    CHECK(f != NULL);
    if (f) {
        fseek(f, 0, SEEK_END);
        CHECK(ftell(f) == (long)sizeof data);
        fclose(f);
    }
    fake_write_short = 1;
    CHECK(apu_dump_write(path, data, sizeof data) == 0);      /* half written */
    fake_write_short = 0;
    fake_close_fails = 1;
    CHECK(apu_dump_write(path, data, sizeof data) == 0);
    fake_close_fails = 0;
    CHECK(apu_dump_write("/nonexistent-dir/x.raw", data, sizeof data) == 0);
    remove(path);
}

static int submit_retry(int16_t blk[256][2])
{
    for (int tries = 0; tries < 2000; tries++) {
        if (xa2_submit_samples(&blk[0][0], 256))
            return 1;
        sleep_ms(2);
    }
    return 0;
}

static atomic_int reader_stop, reader_bad;

/* The host reporter on its own thread while blocks are submitted: counts never go back. */
static void *stats_reader(void *arg)
{
    Xa2Stats st;
    uint64_t last = 0;
    (void)arg;
    while (!reader_stop) {
        xa2_get_stats(&st);
        if (st.submitted < last)
            reader_bad = 1;
        last = st.submitted;
    }
    return NULL;
}

#if !defined(_WIN32)
/* Capture after a refused submit, capture dropped on close, the reporter running beside the submitter. */
static void test_capture_paths(const char *dump_path)
{
    int16_t blk[256][2];
    char spec[600];
    Xa2Stats st;
    pthread_t t;

    snprintf(spec, sizeof spec, "%s,0,2", dump_path);
    setenv("RECOMP_AUDIO_DUMP", spec, 1);
    remove(dump_path);
    CHECK(xa2_init() == 1);
    xa2_get_stats(&st);
    const uint64_t base = st.submitted;

    for (int k = 0; k < 10; k++) {
        fill_block(blk, k);
        CHECK(submit_retry(blk));
    }
    CHECK(g_dump.on && g_dump.pos == 10 * 256);
    fake_queue_fails = 1;
    while (xa2_queued() >= 4 * xa2_queue_target())
        sleep_ms(2);
    CHECK(xa2_submit_samples(&blk[0][0], 256) == 0);   /* SDL refused it: not in the capture */
    fake_queue_fails = 0;
    CHECK(g_dump.pos == 10 * 256);
    fill_block(blk, 10);
    CHECK(submit_retry(blk));
    CHECK(g_dump.pos == 11 * 256);

    reader_stop = 0;
    reader_bad = 0;
    CHECK(pthread_create(&t, NULL, stats_reader, NULL) == 0);
    for (int k = 11; k < 100; k++) {
        fill_block(blk, k);
        CHECK(submit_retry(blk));
    }
    reader_stop = 1;
    pthread_join(t, NULL);
    CHECK(!reader_bad);
    xa2_get_stats(&st);
    CHECK(st.submitted - base == 100);

    /* closing in the middle of the 2 s capture frees it and writes nothing */
    xa2_shutdown();
    CHECK(g_dump.buf == NULL && !g_dump.on);
    FILE *f = fopen(dump_path, "rb");
    CHECK(f == NULL);
    if (f) fclose(f);
    unsetenv("RECOMP_AUDIO_DUMP");
}
#endif

#if !defined(_WIN32)
/* RECOMP_AUDIO_DUMP's path: 255 characters fit; a longer one is refused, never shortened. */
static void test_capture_path_length(void)
{
    char spec[400];
    CaptureRequest req;

    memset(spec, 'q', 255);
    strcpy(spec + 255, ",0,1");
    CHECK(parse_capture_request(spec, &req) && strlen(req.path) == 255);
    memset(spec, 'q', 256);
    strcpy(spec + 256, ",0,1");
    CHECK(!parse_capture_request(spec, &req));
    CHECK(parse_capture_request("/x,y/z,3,2", &req) && strcmp(req.path, "/x,y/z") == 0 && req.start_s == 3
          && req.secs == 2);
}
#endif

int main(int argc, char **argv)
{
    const char *dump = argc > 1 ? argv[1] : "apu_output_dump.raw";
    int rc;

    test_safety();
#if !defined(_WIN32)
    test_capture_path_length();
#endif
    test_dump_write(dump);
    rc = test_sdl(dump);
#if !defined(_WIN32)
    if (rc == 0)
        test_capture_paths(dump);
#endif
    if (fails) { fprintf(stderr, "%d failure(s)\n", fails); return 1; }
    if (rc == 77) return 77;
    puts("apu_output: ok");
    return 0;
}
