/* Copyright © 2026, Lynne. BSD-2-Clause, see LICENSE.md. */

/* Wildchild's chain (M2a), over signals whose answers are known: the
 * clipped 1 kHz tone (the de-clip must rebuild its flat tops, leave no
 * clip evidence behind, and open the crest), the quiet tone (the static
 * gain must bring it to the target, its 12 dB cap applied), the hot tone
 * with its loudness ask zeroed (the headroom's cap must bring it down to
 * the ceiling, the limiter the safety net), the quiet tone with one hot
 * burst (the headroom's cap must refuse the loudness ask, the track
 * landing short of the target instead of ducked), the two-section tone
 * (one constant gain for the whole buffer: the relative dynamics
 * untouched), and the frame count, unchanged by every run. */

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

/* The hot tone at 1.0, its loudness ask zeroed by its own stats (the
 * integrated set to the target): the track is already at the target's
 * loudness, its peaks a full dB past the ceiling: the headroom's cap
 * must bring it down by exactly the headroom, the re-measurement must
 * find the peaks at or below the ceiling, and the limiter must stay the
 * safety net (no more than a hint of reduction). */
static void test_hot(void)
{
    CBAudio a = make_tone(44100, 4, 2, 1.0, 0);
    CBWildchildLoudness st;
    int ret = cb_wildchild_loudness(&a, NULL, &st);
    CHECK(ret == 0, "loudness: %d", ret);
    CHECK(st.true_peak_db > -0.1, "input true peak %.2f", st.true_peak_db);
    /* A full-scale sine is not clipping: its peaks' domes cross the
     * threshold for three samples, but they are not flat. */
    CHECK(st.n_clipped_runs == 0, "full-scale sine misread as %jd clipped runs",
          (intmax_t)st.n_clipped_runs);
    st.lufs_integrated = -11.0; /* the loudness ask, zeroed */

    CBWildchildConfig cfg;
    cb_wildchild_config_default(&cfg, CB_WILD_PRESET_BALANCED);
    CBWildchildProcessReport r;
    ret = cb_wildchild_process(&a, &cfg, &st, &r);
    CHECK(ret == 0, "process: %d", ret);
    CHECK(r.declip_runs == 0, "de-clipper touched a clean tone: %jd runs",
          (intmax_t)r.declip_runs);
    CHECK(fabs(r.makeup_gain_db - (cfg.true_peak_dbtp - st.true_peak_db)) < 0.05,
          "gain %+.2f (want the headroom %+.2f)", r.makeup_gain_db,
          cfg.true_peak_dbtp - st.true_peak_db);
    CHECK(r.makeup_gain_db < -0.5, "brought down %+.2f", r.makeup_gain_db);
    CHECK(r.min_gain_db > -0.5, "limiter is the safety net, min gain %.2f",
          r.min_gain_db);
    CHECK(r.true_peak_db <= cfg.true_peak_dbtp + 0.1, "true peak %.2f", r.true_peak_db);
    CHECK(r.sample_peak_db <= cfg.true_peak_dbtp + 0.05, "sample peak %.2f",
          r.sample_peak_db);
    CHECK(r.nb_frames == a.nb_frames, "frames %" PRId64, r.nb_frames);
    cb_audio_free(&a);
}

/* The quiet tone with one 10 ms burst at 0.99: the loudness ask is a
 * big boost (the tone is about 11 dB below the target), but the burst's
 * peaks leave no headroom: the gain must take the headroom (a small
 * reduction, not the boost), the output's peaks at the ceiling, the
 * integrated landing far short of the target (the honest trim, no
 * ducking), the limiter nearly idle. */
static CBAudio make_tone_burst(int rate, int seconds, double low, double high,
                               double at)
{
    CBAudio a;
    int64_t frames = (int64_t)rate * seconds;
    a.rate = rate;
    a.channels = 1;
    a.nb_frames = frames;
    a.samples = (float *)malloc(sizeof(float) * frames);
    int64_t b0 = (int64_t)(at * (double)rate);
    int64_t b1 = b0 + (int64_t)(0.010 * (double)rate); /* the 10 ms burst */
    for (int64_t i = 0; i < frames; i++) {
        double amp = (i >= b0 && i < b1) ? high : low;
        a.samples[i] = (float)(amp * sin(2.0 * M_PI * 1000.0 * (double)i / rate));
    }
    return a;
}

static void test_headroom(void)
{
    CBAudio a = make_tone_burst(44100, 4, 0.1, 0.99, 2.0);
    CBWildchildLoudness in;
    int ret = cb_wildchild_loudness(&a, NULL, &in);
    CHECK(ret == 0, "loudness: %d", ret);
    CHECK(in.true_peak_db > -0.2 && in.true_peak_db < 0.0, "burst peak %.2f",
          in.true_peak_db);
    CHECK(in.lufs_integrated < -21.0, "integrated %.2f", in.lufs_integrated);
    CHECK(in.n_clipped_runs == 0, "no clipped runs %jd", (intmax_t)in.n_clipped_runs);

    CBWildchildConfig cfg;
    cb_wildchild_config_default(&cfg, CB_WILD_PRESET_BALANCED);
    CBWildchildProcessReport r;
    ret = cb_wildchild_process(&a, &cfg, &in, &r);
    CHECK(ret == 0, "process: %d", ret);
    /* The gain is the headroom, not the loudness ask (about +11 dB). */
    CHECK(fabs(r.makeup_gain_db - (cfg.true_peak_dbtp - in.true_peak_db)) < 0.05,
          "gain %+.2f (want the headroom %+.2f)", r.makeup_gain_db,
          cfg.true_peak_dbtp - in.true_peak_db);
    CHECK(r.makeup_gain_db < 0.0, "a reduction, not the boost: %+.2f",
          r.makeup_gain_db);
    CHECK(r.true_peak_db <= cfg.true_peak_dbtp + 0.1, "true peak %.2f", r.true_peak_db);
    /* Short of the target, by the margin the headroom refused. */
    CHECK(r.lufs_integrated - cfg.target_lufs < -5.0, "integrated %.2f (target %+.1f)",
          r.lufs_integrated, cfg.target_lufs);
    CHECK(r.limiter_hits < 1000, "nearly idle, hits %jd", (intmax_t)r.limiter_hits);
    CHECK(r.nb_frames == a.nb_frames, "frames %" PRId64, r.nb_frames);
    cb_audio_free(&a);
}

/* The 6 dB of loudness between two sections (the breakdown and the
 * drop, in miniature): one constant factor for the whole buffer, the
 * difference untouched. */
static double rms_db(const float *s, int64_t i0, int64_t i1)
{
    double acc = 0.0;
    for (int64_t i = i0; i < i1; i++)
        acc += (double)s[i] * s[i];
    acc /= (double)(i1 - i0);
    return acc > 0.0 ? 20.0 * log10(sqrt(acc)) : -HUGE_VAL;
}

static void test_static(void)
{
    int rate = 44100;
    int64_t frames = (int64_t)rate * 4;
    CBAudio a;
    a.rate = rate;
    a.channels = 1;
    a.nb_frames = frames;
    a.samples = (float *)malloc(sizeof(float) * frames);
    for (int64_t i = 0; i < frames; i++) {
        double amp = (i < frames / 2) ? 0.5 : 0.25; /* the 6 dB section */
        a.samples[i] = (float)(amp * sin(2.0 * M_PI * 1000.0 * (double)i / rate));
    }
    float *copy = (float *)malloc(sizeof(float) * frames);
    memcpy(copy, a.samples, sizeof(float) * frames);

    CBWildchildLoudness in;
    int ret = cb_wildchild_loudness(&a, NULL, &in);
    CHECK(ret == 0, "loudness: %d", ret);

    CBWildchildConfig cfg;
    cb_wildchild_config_default(&cfg, CB_WILD_PRESET_FESTIVAL); /* the +2 dB ask */
    CBWildchildProcessReport r;
    ret = cb_wildchild_process(&a, &cfg, &in, &r);
    CHECK(ret == 0, "process: %d", ret);
    CHECK(r.makeup_gain_db > 1.0 && r.makeup_gain_db < 3.5, "gain %+.2f", r.makeup_gain_db);
    CHECK(r.limiter_hits == 0, "limiter idle, hits %jd", (intmax_t)r.limiter_hits);

    /* One constant factor in each section, and the same factor in both
     * (the tanh's compensation wobbles it a tenth of a percent near the
     * zero crossings, nothing else may). */
    double lo[2], hi[2];
    lo[0] = lo[1] = 1e9;
    hi[0] = hi[1] = -1e9;
    for (int64_t i = 0; i < frames; i++) {
        int half = (i >= frames / 2) ? 1 : 0;
        if (fabs(copy[i]) < 0.01)
            continue;
        double q = (double)a.samples[i] / (double)copy[i];
        if (q < lo[half])
            lo[half] = q;
        if (q > hi[half])
            hi[half] = q;
    }
    CHECK(hi[0] - lo[0] < 0.005, "section 0 wobble %.4f..%.4f", lo[0], hi[0]);
    CHECK(hi[1] - lo[1] < 0.005, "section 1 wobble %.4f..%.4f", lo[1], hi[1]);
    CHECK(fabs(hi[0] - hi[1]) < 0.001, "factors %.4f vs %.4f", hi[0], hi[1]);

    /* The 6 dB between the sections, untouched. */
    double d0 = rms_db(copy, 0, frames / 2) - rms_db(copy, frames / 2, frames);
    double d1 = rms_db(a.samples, 0, frames / 2) - rms_db(a.samples, frames / 2, frames);
    CHECK(fabs(d1 - d0) < 0.1, "section difference %.2f -> %.2f dB", d0, d1);

    free(copy);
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
    test_headroom();
    test_static();
    test_contract();
    if (failures)
        fprintf(stderr, "%d failures\n", failures);
    else
        printf("wildchild dsp: ok\n");
    return failures ? 1 : 0;
}
