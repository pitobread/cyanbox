/* Copyright © 2026, Lynne. BSD-2-Clause, see LICENSE.md. */

/* Wildchild's chain (M2a), over signals whose answers are known: the
 * clipped 1 kHz tone (the de-clip must rebuild its flat tops, leave no
 * clip evidence behind, and open the crest), the quiet tone (the makeup
 * must bring it to the target, its 12 dB cap applied), the hot tone with
 * its makeup zeroed (only the ceiling left to hold: the re-measured true
 * peak at or below -1.0 dBTP, the limiter having hit), and the frame
 * count, unchanged by every run. */

extern "C" {
#include "cyanbox/wildchild.h"
}

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

/* A 1 kHz tone, `seconds` long, amplitude `amp`, every channel the
 * same; clip clamps to +-0.99 (the flat-topped digital ceiling). */
static CBAudio make_tone(int rate, int seconds, int channels, double amp, int clip)
{
    CBAudio a;
    int64_t frames = (int64_t)rate * seconds;
    a.rate = rate;
    a.channels = channels;
    a.nb_frames = frames;
    a.samples = (float *)malloc(sizeof(float) * frames * channels);
    for (int64_t i = 0; i < frames; i++) {
        float v = (float)(amp * sin(2.0 * M_PI * 1000.0 * (double)i / (double)rate));
        if (clip)
            v = CB_CLAMP(v, -0.99f, 0.99f);
        for (int c = 0; c < channels; c++)
            a.samples[i * channels + c] = v;
    }
    return a;
}

/* The clipped 1.5x tone, stereo: the de-clip rebuilds the flat tops
 * (evidence in, none out), the crest opens, the loudness lands on the
 * target, and every frame is kept. */
static void test_declip(void)
{
    CBAudio a = make_tone(44100, 4, 2, 1.5, 1);
    CBWildchildLoudness in;
    int ret = cb_wildchild_loudness(&a, NULL, &in);
    CHECK(ret == 0, "loudness: %d", ret);
    CHECK(in.n_clipped_runs > 10000, "input runs %jd", (intmax_t)in.n_clipped_runs);

    CBWildchildProcessReport r;
    ret = cb_wildchild_process(&a, NULL, &in, &r);
    CHECK(ret == 0, "process: %d", ret);
    CHECK(r.declip_runs > 10000, "rebuilt runs %jd", (intmax_t)r.declip_runs);
    CHECK(r.declip_samples > 0, "touched samples %jd", (intmax_t)r.declip_samples);
    CHECK(std::isfinite(r.declip_peak_db), "declip peak %f", r.declip_peak_db);
    CHECK(r.n_clipped_runs == 0, "leftover runs %jd", (intmax_t)r.n_clipped_runs);
    /* The crest: peak over loudness, open now, flat before. */
    CHECK(r.sample_peak_db - r.lufs_integrated > in.sample_peak_db - in.lufs_integrated + 2.0,
          "crest %.2f -> %.2f", in.sample_peak_db - in.lufs_integrated,
          r.sample_peak_db - r.lufs_integrated);
    /* Pulled to the target by the makeup; the rebuilt peaks carry the
     * energy the flat tops had hidden, so the result lands above it. */
    CHECK(r.lufs_integrated > -13.0 && r.lufs_integrated < -4.0,
          "integrated %.2f", r.lufs_integrated);
    CHECK(r.true_peak_db <= -1.0 + 0.1, "true peak %.2f", r.true_peak_db);
    CHECK(r.nb_frames == a.nb_frames && a.nb_frames == 4 * 44100,
          "frames %" PRId64 " %" PRId64, r.nb_frames, a.nb_frames);
    cb_audio_free(&a);
}

/* The quiet tone (-23.0 dBFS, integrated about -26.0): the makeup brings
 * it to the target, capped at 12 dB (it wanted 15), and the limiter,
 * left to the ceiling, keeps the result under it. */
static void test_quiet(void)
{
    CBAudio a = make_tone(44100, 4, 1, pow(10.0, -23.0 / 20.0), 0);
    CBWildchildLoudness in;
    int ret = cb_wildchild_loudness(&a, NULL, &in);
    CHECK(ret == 0, "loudness: %d", ret);
    CHECK(in.lufs_integrated < -25.0, "input integrated %.2f", in.lufs_integrated);

    CBWildchildProcessReport r;
    ret = cb_wildchild_process(&a, NULL, &in, &r);
    CHECK(ret == 0, "process: %d", ret);
    CHECK(r.makeup_gain_db == 12.0, "makeup %.2f (capped)", r.makeup_gain_db);
    CHECK(r.lufs_integrated > in.lufs_integrated + 10.0, "boosted %.2f -> %.2f",
          in.lufs_integrated, r.lufs_integrated);
    CHECK(fabs(r.lufs_integrated - (-14.0)) < 1.0, "integrated %.2f", r.lufs_integrated);
    CHECK(r.true_peak_db <= -1.0 + 0.1, "true peak %.2f", r.true_peak_db);
    CHECK(r.declip_runs == 0, "no de-clip %jd", (intmax_t)r.declip_runs);
    CHECK(r.nb_frames == a.nb_frames, "frames %" PRId64, r.nb_frames);
    cb_audio_free(&a);
}

/* The hot tone at 1.0, its makeup zeroed by its own stats (the effective
 * set to the target): the ceiling is the only thing between the 0 dBFS
 * peaks and the -1.0 dBTP wall, and the re-measurement must find them
 * at or below it, the limiter having hit. */
static void test_hot(void)
{
    CBAudio a = make_tone(44100, 4, 2, 1.0, 0);
    CBWildchildLoudness st;
    int ret = cb_wildchild_loudness(&a, NULL, &st);
    CHECK(ret == 0, "loudness: %d", ret);
    CHECK(st.true_peak_db > -0.1, "input true peak %.2f", st.true_peak_db);
    st.lufs_effective = -11.0; /* the makeup, zeroed */

    CBWildchildConfig cfg;
    cb_wildchild_config_default(&cfg, CB_WILD_PRESET_BALANCED);
    CBWildchildProcessReport r;
    ret = cb_wildchild_process(&a, &cfg, &st, &r);
    CHECK(ret == 0, "process: %d", ret);
    CHECK(r.makeup_gain_db == 0.0, "makeup %.2f", r.makeup_gain_db);
    CHECK(r.limiter_hits > 0, "hits %" PRId64, r.limiter_hits);
    CHECK(r.min_gain_db < -0.5, "min gain %.2f", r.min_gain_db);
    CHECK(r.true_peak_db <= cfg.true_peak_dbtp + 0.1, "true peak %.2f", r.true_peak_db);
    CHECK(r.sample_peak_db <= cfg.true_peak_dbtp + 0.05, "sample peak %.2f",
          r.sample_peak_db);
    CHECK(r.nb_frames == a.nb_frames, "frames %" PRId64, r.nb_frames);
    cb_audio_free(&a);
}

/* The contract: 1 or 2 channels, a buffer, a report; the loudness'
 * errors for the shapes it would reject. */
static void test_contract(void)
{
    CBAudio a = make_tone(44100, 1, 1, 0.5, 0);
    CBWildchildProcessReport r;
    CHECK(cb_wildchild_process(NULL, NULL, NULL, &r) < 0, "null audio");
    CHECK(cb_wildchild_process(&a, NULL, NULL, NULL) < 0, "null report");
    CBAudio bad = a;
    bad.channels = 3;
    CHECK(cb_wildchild_process(&bad, NULL, NULL, &r) < 0, "three channels");
    cb_audio_free(&a);
}

int main(void)
{
    test_declip();
    test_quiet();
    test_hot();
    test_contract();
    if (failures)
        fprintf(stderr, "%d failures\n", failures);
    else
        printf("wildchild dsp: ok\n");
    return failures ? 1 : 0;
}
