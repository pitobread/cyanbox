/* Copyright © 2026, Lynne. BSD-2-Clause, see LICENSE.md. */

/* Wildchild's loudness (M1), against signals whose answers are known:
 * a -3.0 dBFS 1 kHz tone, mono and stereo (the EBU R128 K-weighting is
 * 0 dB at 1 kHz, so the integrated loudness is 10*log10(RMS^2) and the
 * true peak is 20*log10(amp); stereo's two 0.55 channel gains take the
 * pair 2.19 dB below the mono reading), the same tone hard-clipped
 * (the clip-run evidence must find one flat-topped run per cycle),
 * silence (every -inf path, no NaN), and a WAV written to disk through
 * cb_wildchild_analyse_file (decode, measure, free). */

extern "C" {
#include "cyanbox/wildchild.h"
}

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/stat.h>
#include <sys/types.h>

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

/* A tone in memory: 1 kHz, `seconds` long, amplitude `amp` (a sine's
 * RMS is amp/sqrt(2)), every channel identical. clip clamps to +-0.99,
 * the flat-topped digital ceiling of the old days. */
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

/* A 16-bit PCM WAV, the file test's ground truth. 0 on a written file. */
static int write_wav(const char *path, int rate, int channels, const float *pcm,
                     int64_t frames)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return -1;
    uint32_t data_size = (uint32_t)(frames * channels * 2);
    /* 44 bytes, little-endian: 'RIFF' + size + 'WAVE'; 'fmt ' + 16
     * (PCM, channels, rate, byte rate, block align, 16 bits); 'data'
     * + size. */
    uint8_t hdr[44] = {
        'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ',
        16, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 'd', 'a',
        't', 'a', 0, 0, 0, 0,
    };
    uint32_t riff = 36 + data_size, byte_rate = (uint32_t)rate * channels * 2;
    hdr[4] = (uint8_t)riff;
    hdr[5] = (uint8_t)(riff >> 8);
    hdr[6] = (uint8_t)(riff >> 16);
    hdr[7] = (uint8_t)(riff >> 24);
    hdr[22] = (uint8_t)channels;
    hdr[24] = (uint8_t)rate;
    hdr[25] = (uint8_t)(rate >> 8);
    hdr[26] = (uint8_t)(rate >> 16);
    hdr[27] = (uint8_t)(rate >> 24);
    hdr[28] = (uint8_t)byte_rate;
    hdr[29] = (uint8_t)(byte_rate >> 8);
    hdr[30] = (uint8_t)(byte_rate >> 16);
    hdr[31] = (uint8_t)(byte_rate >> 24);
    hdr[32] = (uint8_t)(channels * 2);
    hdr[34] = 16;
    hdr[40] = (uint8_t)data_size;
    hdr[41] = (uint8_t)(data_size >> 8);
    hdr[42] = (uint8_t)(data_size >> 16);
    hdr[43] = (uint8_t)(data_size >> 24);
    fwrite(hdr, 1, sizeof(hdr), f);
    for (int64_t i = 0; i < frames * channels; i++) {
        float v = CB_CLAMP(pcm[i], -1.0f, 1.0f);
        int16_t s = (int16_t)lrintf(v * 32768.0f);
        fputc(s & 255, f);
        fputc((s >> 8) & 255, f);
    }
    return fclose(f) == 0 ? 0 : -1;
}

static const char *test_dir(void)
{
    const char *dir = getenv("CB_TEST_DIR");
    return dir && *dir ? dir : "/tmp";
}

/* The -3.0 dBFS tone: integrated -6.0 LUFS (RMS -6.0 dBFS, K-weighting
 * 0 at 1 kHz), true peak -3.0 dBTP, no clip evidence. */
static void test_tone_mono(void)
{
    CBAudio a = make_tone(44100, 10, 1, pow(10.0, -3.0 / 20.0), 0);
    CBWildchildLoudness m;
    int ret = cb_wildchild_loudness(&a, NULL, &m);
    CHECK(ret == 0, "loudness: %d", ret);
    CHECK(fabs(m.lufs_integrated - (-6.0)) < 0.3, "integrated %.3f", m.lufs_integrated);
    CHECK(fabs(m.lufs_short_p95 - (-6.0)) < 0.5, "short p95 %.3f", m.lufs_short_p95);
    CHECK(fabs(m.lufs_effective - (-6.0)) < 0.5, "effective %.3f", m.lufs_effective);
    CHECK(fabs(m.true_peak_db - (-3.0)) < 0.1, "true peak %.3f", m.true_peak_db);
    CHECK(fabs(m.sample_peak_db - (-3.0)) < 0.1, "sample peak %.3f", m.sample_peak_db);
    CHECK(m.duration == 10.0 && m.rate == 44100 && m.channels == 1 &&
              m.nb_frames == 441000,
          "shape %f %d %d %" PRId64, m.duration, m.rate, m.channels, m.nb_frames);
    CHECK(m.n_clipped_runs == 0 && m.n_clipped_samples == 0,
          "clip evidence %jd %jd", (intmax_t)m.n_clipped_runs, (intmax_t)m.n_clipped_samples);
    cb_audio_free(&a);
}

/* The same tone in stereo, L = R. libebur128 1.2.6's channel model
 * (its ITU M+030/M-030 pair, one count per channel) sums the pair's
 * powers without the 0.55 gains of the older R128 table, so an L = R
 * pair reads 3.01 dB above the same content in mono (10*log10(2) on top
 * of the mono energy); the peaks are the same. */
static void test_tone_stereo(void)
{
    CBAudio a = make_tone(44100, 10, 2, pow(10.0, -3.0 / 20.0), 0);
    CBWildchildLoudness m;
    int ret = cb_wildchild_loudness(&a, NULL, &m);
    CHECK(ret == 0, "loudness: %d", ret);
    CHECK(fabs(m.lufs_integrated - (-3.0)) < 0.3, "integrated %.3f", m.lufs_integrated);
    CHECK(fabs(m.true_peak_db - (-3.0)) < 0.1, "true peak %.3f", m.true_peak_db);
    CHECK(m.channels == 2, "channels %d", m.channels);
    CHECK(m.n_clipped_runs == 0, "clip runs %jd", (intmax_t)m.n_clipped_runs);
    cb_audio_free(&a);
}

/* The tone driven to 1.5 and clamped at 0.99: the flat top is where
 * |sine| >= 0.99/1.5 = 0.66, a 97.4-degree run, 12 samples wide at
 * 44.1 kHz, once per cycle per polarity (20,000 runs in 10 s), 240,000
 * samples at/over the -0.1 dBFS threshold; the sample peak sits at the
 * clamp's -0.09 dBFS and the 4x-oversampled true peak may overshoot it
 * slightly at the clamp's edges. */
static void test_clipped(void)
{
    CBAudio a = make_tone(44100, 10, 1, 1.5, 1);
    CBWildchildLoudness m;
    int ret = cb_wildchild_loudness(&a, NULL, &m);
    CHECK(ret == 0, "loudness: %d", ret);
    CHECK(std::isfinite(m.lufs_integrated) && m.lufs_integrated > -5.0 &&
              m.lufs_integrated < 0.0,
          "integrated %.3f", m.lufs_integrated);
    CHECK(std::isfinite(m.lufs_effective), "effective %.3f", m.lufs_effective);
    CHECK(m.sample_peak_db > -0.2 && m.sample_peak_db < -0.03,
          "sample peak %.3f", m.sample_peak_db);
    CHECK(m.true_peak_db >= m.sample_peak_db - 0.1 && m.true_peak_db < 0.15,
          "true peak %.3f", m.true_peak_db);
    CHECK(m.n_clipped_runs >= 19900 && m.n_clipped_runs <= 20100,
          "runs %jd", (intmax_t)m.n_clipped_runs);
    CHECK(m.max_clipped_run >= 10 && m.max_clipped_run <= 14,
          "max run %jd", (intmax_t)m.max_clipped_run);
    CHECK(m.n_clipped_samples >= 236000 && m.n_clipped_samples <= 242000,
          "clipped samples %jd", (intmax_t)m.n_clipped_samples);
    cb_audio_free(&a);
}

/* Silence: every loudness field -inf (the gate never opens, no window
 * fills), the peaks -inf too, and no clip evidence. No NaN anywhere. */
static void test_silence(void)
{
    CBAudio a = make_tone(44100, 1, 1, 0.0, 0);
    CBWildchildLoudness m;
    int ret = cb_wildchild_loudness(&a, NULL, &m);
    CHECK(ret == 0, "loudness: %d", ret);
    CHECK(m.lufs_integrated == -HUGE_VAL, "integrated %f", m.lufs_integrated);
    CHECK(m.lufs_short_p95 == -HUGE_VAL, "short p95 %f", m.lufs_short_p95);
    CHECK(m.lufs_effective == -HUGE_VAL, "effective %f", m.lufs_effective);
    CHECK(m.true_peak_db == -HUGE_VAL, "true peak %f", m.true_peak_db);
    CHECK(m.sample_peak_db == -HUGE_VAL, "sample peak %f", m.sample_peak_db);
    CHECK(m.n_clipped_runs == 0 && m.n_clipped_samples == 0,
          "clip evidence %jd %jd", (intmax_t)m.n_clipped_runs,
          (intmax_t)m.n_clipped_samples);
    cb_audio_free(&a);
}

/* A real file: a -3.0 dBFS tone as 16-bit WAV, measured through
 * cb_wildchild_analyse_file (the decode's errors, too). */
static void test_file(void)
{
    char path[4096];
    snprintf(path, sizeof(path), "%s/wildchild_tone.wav", test_dir());
    CBAudio tone = make_tone(44100, 2, 1, pow(10.0, -3.0 / 20.0), 0);
    CHECK(write_wav(path, 44100, 1, tone.samples, tone.nb_frames) == 0, "write wav");

    CBWildchildLoudness m;
    int ret = cb_wildchild_analyse_file(path, NULL, &m);
    CHECK(ret == 0, "analyse: %d", ret);
    CHECK(fabs(m.lufs_integrated - (-6.0)) < 0.3, "integrated %.3f", m.lufs_integrated);
    CHECK(fabs(m.true_peak_db - (-3.0)) < 0.1, "true peak %.3f", m.true_peak_db);
    CHECK(m.channels == 1 && m.nb_frames > 0, "shape %d %" PRId64, m.channels,
          m.nb_frames);

    ret = cb_wildchild_analyse_file("/nonexistent/wildchild.wav", NULL, &m);
    CHECK(ret < 0, "missing file must fail, got %d", ret);
    cb_audio_free(&tone);
    remove(path);
}

/* The presets: the targets the V1 UI offers, their words round-tripping,
 * and every DSP field set (nothing left to the caller's stack). */
static void test_presets(void)
{
    struct {
        int preset;
        double lufs, dbtp;
        const char *word;
    } want[] = {
        {CB_WILD_PRESET_BALANCED, -11.0, -1.0, "balanced"},
        {CB_WILD_PRESET_FESTIVAL, -9.0, -1.0, "festival"},
        {CB_WILD_PRESET_BIG_BOOST, -7.5, -0.5, "big-boost"},
    };
    for (size_t i = 0; i < CB_ARRAY_ELEMS(want); i++) {
        CBWildchildConfig c;
        cb_wildchild_config_default(&c, want[i].preset);
        CHECK(c.preset == want[i].preset, "preset %d", c.preset);
        CHECK(c.target_lufs == want[i].lufs && c.true_peak_dbtp == want[i].dbtp,
              "targets %f %f", c.target_lufs, c.true_peak_dbtp);
        CHECK(c.declip_threshold_db == -0.1 && c.declip_min_run == 3,
              "declip %f %d", c.declip_threshold_db, c.declip_min_run);
        CHECK(c.saturation_drive == 0.10 && c.limiter_lookahead_ms == 5.0 &&
                  c.limiter_release_ms == 100.0 && c.limiter_oversampling == 4 &&
                  c.max_boost_db == 12.0,
              "stages %f %f %f %d %f", c.saturation_drive, c.limiter_lookahead_ms,
              c.limiter_release_ms, c.limiter_oversampling, c.max_boost_db);
        CHECK(c.st_percentile == 95.0 && c.st_weight == 0.5,
              "percentile %f weight %f", c.st_percentile, c.st_weight);
        CHECK(!strcmp(cb_wildchild_preset_name(c.preset), want[i].word), "word");
        CHECK(cb_wildchild_preset_parse(want[i].word) == want[i].preset, "parse");
    }
    CHECK(cb_wildchild_preset_name(99) == NULL, "unknown name");
    CHECK(cb_wildchild_preset_parse("crushed") == -1, "unknown parse");
    CHECK(cb_wildchild_preset_parse("Big-Boost") == CB_WILD_PRESET_BIG_BOOST, "case");
    CBWildchildConfig c;
    cb_wildchild_config_default(&c, 99);
    CHECK(c.target_lufs == -11.0 && c.true_peak_dbtp == -1.0, "unknown preset");
}

int main(void)
{
    test_tone_mono();
    test_tone_stereo();
    test_clipped();
    test_silence();
    test_file();
    test_presets();
    if (failures)
        fprintf(stderr, "%d failures\n", failures);
    else
        printf("wildchild loudness: ok\n");
    return failures ? 1 : 0;
}
