/* Copyright © 2026, Lynne. BSD-2-Clause, see LICENSE.md. */

/* Wildchild's file chain (M2b), round trip: a quiet 1 kHz tone written
 * to disk, the chain run on the file in each of the encoder's formats
 * (WAV at its own rate, FLAC and MP3 at the 44.1 kHz timeline), and the
 * result decoded again - the shape kept (the MP3's length to a frame's
 * 1152), the quiet tone brought to the target, the ceiling kept, no
 * clip evidence left. Then the file's contract (M4): the source's rate
 * kept (a 48 kHz tone out at 48 kHz, the FLAC and the MP3), a rate the
 * encoder will not take (32 kHz) refused (-ENOTSUP, nothing written),
 * the unknown extension (-EINVAL, nothing written), the missing file
 * (the decode's error, nothing written), and the in-place re-encode (the
 * input may be the output: the audio is in memory before the rename). */

extern "C" {
#include "cyanbox/wildchild.h"
}

#include <algorithm>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <unistd.h>

static int failures;

#define CHECK(cond, ...)                                                                     \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            fprintf(stderr, "%s:%d: CHECK(%s) failed: ", __FILE__, __LINE__, #cond);         \
            fprintf(stderr, __VA_ARGS__);                                                    \
            fprintf(stderr, "\n");                                                           \
            failures++;                                                                      \
        }                                                                                    \
    } while (0)

/* The test's directory (meson's build tree, CB_TEST_DIR). */
static const char *dir(void)
{
    const char *d = getenv("CB_TEST_DIR");
    if (!d)
        d = ".";
    return d;
}

static void path_of(char *out, size_t n, const char *name)
{
    snprintf(out, n, "%s/%s", dir(), name);
}

/* A 1 kHz tone, `seconds` long, amplitude `amp`, every channel the
 * same. -23 dBFS: quiet enough for the makeup's 12 dB cap not to bind,
 * loud enough to land on the target. */
static float *make_tone(int rate, int seconds, int channels, double amp, int64_t *frames)
{
    *frames = (int64_t)rate * seconds;
    float *s = (float *)malloc(sizeof(float) * *frames * channels);
    for (int64_t i = 0; i < *frames; i++) {
        float v = (float)(amp * sin(2.0 * M_PI * 1000.0 * (double)i / (double)rate));
        for (int c = 0; c < channels; c++)
            s[i * channels + c] = v;
    }
    return s;
}

/* A 16-bit PCM WAV, the round trip's ground truth. 0 on a written file. */
static int write_wav(const char *path, int rate, int channels, const float *pcm,
                     int64_t frames)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return -1;
    uint32_t data = (uint32_t)(frames * channels * 2);
    uint32_t riff = 36 + data, byte_rate = (uint32_t)rate * channels * 2;
    uint8_t h[44] = {
        'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ',
        16, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 'd', 'a',
        't', 'a', 0, 0, 0, 0,
    };
    h[4] = (uint8_t)riff; h[5] = (uint8_t)(riff >> 8); h[6] = (uint8_t)(riff >> 16);
    h[7] = (uint8_t)(riff >> 24);
    h[22] = (uint8_t)channels;
    h[24] = (uint8_t)rate; h[25] = (uint8_t)(rate >> 8); h[26] = (uint8_t)(rate >> 16);
    h[27] = (uint8_t)(rate >> 24);
    h[28] = (uint8_t)byte_rate; h[29] = (uint8_t)(byte_rate >> 8);
    h[30] = (uint8_t)(byte_rate >> 16); h[31] = (uint8_t)(byte_rate >> 24);
    h[32] = (uint8_t)(channels * 2);
    h[34] = 16;
    h[40] = (uint8_t)data; h[41] = (uint8_t)(data >> 8);
    h[42] = (uint8_t)(data >> 16); h[43] = (uint8_t)(data >> 24);
    int ret = fwrite(h, 1, sizeof h, f) == sizeof h ? 0 : -1;
    if (ret == 0) {
        for (int64_t i = 0; i < frames * channels; i++) {
            float v = CB_CLAMP(pcm[i], -1.0f, 1.0f);
            int16_t x = (int16_t)lrintf(v * 32768.0f);
            if (fputc(x & 255, f) == EOF || fputc((x >> 8) & 255, f) == EOF) {
                ret = -1;
                break;
            }
        }
    }
    return fclose(f) == 0 && ret == 0 ? 0 : -1;
}

/* The round trip: the tone in, the chain on the file, the result
 * decoded again. `in_frames` the tone's, `tol_frames` what the format's
 * timeline may add (0: the length is exact, 1152: the MP3's frame),
 * `want_rate` the rate the encoder keeps (the source's own).
 * The output's loudness is the input's plus the headroom-capped
 * integrated makeup (the engine's own gain, mirrored here), the
 * ceiling kept; the MP3 is lossy, its loudness to a LU, its true
 * peak to a dB. */
static void round_trip(const char *in_path, const char *out_path, int64_t in_frames,
                       int tol_frames, int want_rate)
{
    CBWildchildConfig cfg;
    cb_wildchild_config_default(&cfg, CB_WILD_PRESET_BALANCED);

    /* What the chain will ask for, measured on the input. */
    CBWildchildLoudness in;
    int ret = cb_wildchild_analyse_file(in_path, &cfg, &in);
    CHECK(ret == 0, "analyse %s: %d", in_path, ret);
    if (ret < 0)
        return;
    /* The same headroom-capped integrated gain the engine applies:
     * the ask (target minus integrated), capped by the headroom
     * (ceiling minus the measured true peak), then by the boost cap. */
    double makeup = cfg.target_lufs - in.lufs_integrated;
    makeup = std::min(makeup, cfg.true_peak_dbtp - in.true_peak_db);
    makeup = std::min(makeup, cfg.max_boost_db);
    double want = in.lufs_integrated + makeup;

    CBWildchildProcessReport r;
    ret = cb_wildchild_process_file(in_path, out_path, &cfg, &r);
    CHECK(ret == 0, "%s: %d", out_path, ret);
    if (ret < 0)
        return;
    CHECK(r.nb_frames == in_frames, "report frames %" PRId64, r.nb_frames);
    CHECK(fabs(r.makeup_gain_db - makeup) < 0.01, "makeup %+.2f (want %+.2f)",
          r.makeup_gain_db, makeup);
    CHECK(r.n_clipped_runs == 0, "leftover runs %" PRId64, (intmax_t)r.n_clipped_runs);

    CBAudio out;
    memset(&out, 0, sizeof out);
    ret = cb_decode(out_path, 0, 0, &out);
    CHECK(ret == 0, "decode %s: %d", out_path, ret);
    if (ret < 0)
        return;
    CHECK(out.rate == want_rate, "rate %d (want %d)", out.rate, want_rate);
    CHECK(out.channels == 2, "channels %d", out.channels);
    CHECK(out.nb_frames >= in_frames && out.nb_frames - in_frames <= tol_frames,
          "frames %" PRId64 " (in %" PRId64 ")", out.nb_frames, in_frames);

    CBWildchildLoudness m;
    ret = cb_wildchild_loudness(&out, &cfg, &m);
    CHECK(ret == 0, "loudness %s: %d", out_path, ret);
    if (ret == 0) {
        double tol_lufs = tol_frames ? 1.0 : 0.5;
        double tol_tp = tol_frames ? 1.0 : 0.1;
        CHECK(fabs(m.lufs_integrated - want) < tol_lufs,
              "integrated %.2f (want %.2f)", m.lufs_integrated, want);
        CHECK(m.true_peak_db <= cfg.true_peak_dbtp + tol_tp, "true peak %.2f",
              m.true_peak_db);
        CHECK(m.n_clipped_runs == 0, "clipped runs %" PRId64, (intmax_t)m.n_clipped_runs);
    }
    cb_audio_free(&out);
}

/* The three formats, the tone's shape and loudness through each. */
static void test_formats(void)
{
    const int rate = 44100, seconds = 2, channels = 2;
    int64_t frames;
    float *tone = make_tone(rate, seconds, channels, pow(10.0, -23.0 / 20.0), &frames);

    char in[512], out[512];
    path_of(in, sizeof in, "enc_in.wav");
    CHECK(write_wav(in, rate, channels, tone, frames) == 0, "write tone");
    free(tone);

    path_of(out, sizeof out, "enc_out.wav");
    round_trip(in, out, frames, 0, rate);
    path_of(out, sizeof out, "enc_out.flac");
    round_trip(in, out, frames, 0, rate);
    path_of(out, sizeof out, "enc_out.mp3");
    round_trip(in, out, frames, 1152, rate);
}

/* The file's contract (M4): the source's rate kept (a 48 kHz tone to a
 * 48 kHz FLAC and MP3, the round trip over each), a rate the encoder
 * will not take (32 kHz) refused (-ENOTSUP, nothing written), the
 * unknown extension (nothing written), the missing file (nothing
 * written). */
static void test_contract(void)
{
    const int rate = 48000, seconds = 1, channels = 2;
    int64_t frames;
    float *tone = make_tone(rate, seconds, channels, 0.5, &frames);
    char in[512], out[512];
    path_of(in, sizeof in, "enc_in48.wav");
    CHECK(write_wav(in, rate, channels, tone, frames) == 0, "write tone 48");
    free(tone);
    /* A 32 kHz tone: the rate no format takes. */
    int64_t frames32;
    float *tone32 = make_tone(32000, seconds, channels, 0.5, &frames32);
    char in32[512];
    path_of(in32, sizeof in32, "enc_in32.wav");
    CHECK(write_wav(in32, 32000, channels, tone32, frames32) == 0, "write tone 32");
    free(tone32);

    CBWildchildConfig cfg;
    cb_wildchild_config_default(&cfg, CB_WILD_PRESET_BALANCED);
    CBWildchildProcessReport r;

    /* 48 kHz, kept: the FLAC and the MP3. */
    path_of(out, sizeof out, "enc_in48.flac");
    round_trip(in, out, frames, 0, rate);
    path_of(out, sizeof out, "enc_in48.mp3");
    round_trip(in, out, frames, 1152, rate);

    /* 32 kHz: refused, nothing written. */
    path_of(out, sizeof out, "enc_out32.flac");
    CHECK(cb_wildchild_process_file(in32, out, &cfg, &r) == -ENOTSUP, "32k -> flac");
    CHECK(access(out, R_OK) != 0, "flac written anyway");
    path_of(out, sizeof out, "enc_out32.mp3");
    CHECK(cb_wildchild_process_file(in32, out, &cfg, &r) == -ENOTSUP, "32k -> mp3");
    CHECK(access(out, R_OK) != 0, "mp3 written anyway");

    CHECK(cb_wildchild_process_file(in, "enc_in.oga", &cfg, &r) == -EINVAL, "bad ext");
    path_of(out, sizeof out, "enc_missing_out.flac");
    CHECK(cb_wildchild_process_file("enc_missing.wav", out, &cfg, &r) < 0, "missing");
    CHECK(access(out, R_OK) != 0, "output written on a missing input");
    CHECK(cb_wildchild_process_file(NULL, out, &cfg, &r) == -EINVAL, "null in");
    CHECK(cb_wildchild_process_file(in, NULL, &cfg, &r) == -EINVAL, "null out");
    CHECK(cb_wildchild_process_file(in, out, &cfg, NULL) == -EINVAL, "null report");
}

/* The in-place re-encode: the input may be the output (the audio is in
 * memory before the rename), the tone brought to the target and the
 * file left decodable. */
static void test_inplace(void)
{
    const int rate = 44100, seconds = 2, channels = 2;
    int64_t frames;
    float *tone = make_tone(rate, seconds, channels, pow(10.0, -23.0 / 20.0), &frames);
    char in[512];
    path_of(in, sizeof in, "enc_inplace.wav");
    CHECK(write_wav(in, rate, channels, tone, frames) == 0, "write tone");
    free(tone);

    round_trip(in, in, frames, 0, rate);
}

int main(void)
{
    test_formats();
    test_contract();
    test_inplace();
    if (failures)
        fprintf(stderr, "%d failures\n", failures);
    else
        printf("wildchild encode: ok\n");
    return failures ? 1 : 0;
}
