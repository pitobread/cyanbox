/* Copyright © 2026, Lynne. BSD-2-Clause, see LICENSE.md. */

/* Wildchild M1: the measurement. libebur128 (EBU R128) over decoded
 * audio, on the players' timeline, with the short-term loudness sampled
 * along the way for its percentile and the clip-run evidence counted in
 * one pass over the samples. No file I/O here; the C wrappers
 * (cb_wildchild_loudness / _analyse_file) live below the class. */

#include "wildchild_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace {

/* The short-term pool's chunk: 100 ms, the EBU R128 short-term gate's
 * step, so the window's value moves at most once per chunk and the pool
 * holds one sample per 100 ms of programme. */
static int64_t chunk_frames(int rate)
{
    int64_t f = rate / 10;
    return f > 0 ? f : 1;
}

/* The nearest-rank percentile of an unsorted pool (rank p in [0, 100]);
 * -HUGE_VAL for an empty pool. The pool is small (one double per 100 ms
 * of programme), a sort is nothing. */
static double percentile(std::vector<double> v, double p)
{
    if (v.empty())
        return -HUGE_VAL;
    std::sort(v.begin(), v.end());
    size_t rank = (size_t)std::ceil(p / 100.0 * (double)v.size());
    if (rank < 1)
        rank = 1;
    if (rank > v.size())
        rank = v.size();
    return v[rank - 1];
}

/* The effective loudness: the blend the config says, the finite side
 * alone when the other never opened (a silent intro track has no
 * integrated to blend). */
static double effective(double integrated, double short_p, double weight)
{
    bool i = std::isfinite(integrated);
    bool s = std::isfinite(short_p);
    if (i && s)
        return (1.0 - weight) * integrated + weight * short_p;
    if (i)
        return integrated;
    return s ? short_p : -HUGE_VAL;
}

} // namespace

void WildchildAnalyzer::reset()
{
    if (st_)
        ebur128_destroy(&st_);
    last_short_ = NAN;
    shorts_.clear();
}

int WildchildAnalyzer::feed(const float *samples, int64_t frames, int channels, int rate)
{
    int64_t step = chunk_frames(rate);
    int64_t i = 0;
    while (i < frames) {
        int64_t n = std::min(step, frames - i);
        if (ebur128_add_frames_float(st_, samples + i * channels, n) != EBUR128_SUCCESS)
            return CB_ERROR(ENOMEM);
        double short_lufs;
        if (ebur128_loudness_shortterm(st_, &short_lufs) == EBUR128_SUCCESS &&
            std::isfinite(short_lufs) && short_lufs != last_short_) {
            last_short_ = short_lufs;
            shorts_.push_back(short_lufs);
        }
        i += n;
    }
    return 0;
}

void WildchildAnalyzer::clipped_stats(const float *samples, int channels, int64_t frames,
                                      double threshold, int min_run, int64_t *runs,
                                      int64_t *max_run, int64_t *at_or_over)
{
    *runs = 0;
    *max_run = 0;
    *at_or_over = 0;
    for (int c = 0; c < channels; c++) {
        int64_t len = 0;
        double lo = 0.0, hi = 0.0;
        for (int64_t i = 0; i <= frames; i++) {
            double v = (i < frames) ? std::fabs((double)samples[i * channels + c])
                                    : 0.0; /* the end of the buffer ends the run */
            if (v >= threshold) {
                (*at_or_over)++;
                if (len == 0)
                    lo = hi = v;
                else {
                    lo = std::min(lo, v);
                    hi = std::max(hi, v);
                }
                len++;
                continue;
            }
            /* The run ended. A clip is a flat top (every sample at the
             * clip level, dither of a few LSBs aside), while a sine
             * peak's dome spans the threshold to the peak (about 0.011
             * at full scale): the run must be flat to be a clip, or a
             * full-scale tone would read as 800 clips. */
            if (len >= min_run && hi - lo < 0.008) {
                (*runs)++;
                if (len > *max_run)
                    *max_run = len;
            }
            len = 0;
        }
    }
}

int WildchildAnalyzer::analyze(const CBAudio *audio, const CBWildchildConfig *cfg,
                               CBWildchildLoudness *out)
{
    reset();
    if (!audio || !audio->samples || !out)
        return CB_ERROR(EINVAL);
    if (audio->channels < 1 || audio->channels > 2 || audio->rate <= 0 ||
        audio->nb_frames <= 0)
        return CB_ERROR(EINVAL);
    CBWildchildConfig def;
    if (!cfg) {
        cb_wildchild_config_default(&def, CB_WILD_PRESET_BALANCED);
        cfg = &def;
    }

    st_ = ebur128_init(audio->channels, audio->rate,
                       EBUR128_MODE_I | EBUR128_MODE_S | EBUR128_MODE_TRUE_PEAK);
    if (!st_)
        return CB_ERROR(ENOMEM);

    std::memset(out, 0, sizeof(*out));
    out->lufs_integrated = -HUGE_VAL;
    out->lufs_short_p95 = -HUGE_VAL;
    out->lufs_effective = -HUGE_VAL;
    out->true_peak_db = -HUGE_VAL;
    out->sample_peak_db = -HUGE_VAL;

    int ret = feed(audio->samples, audio->nb_frames, audio->channels, audio->rate);
    if (ret < 0) {
        reset();
        return ret;
    }

    double integrated = -HUGE_VAL;
    if (ebur128_loudness_global(st_, &integrated) != EBUR128_SUCCESS)
        integrated = -HUGE_VAL;
    out->lufs_integrated = integrated;

    /* The peaks, the worst channel: 1.0 is 0 dBTP / 0 dBFS. */
    double true_amp = 0.0, sample_amp = 0.0;
    for (unsigned c = 0; c < (unsigned)audio->channels; c++) {
        double amp;
        if (ebur128_true_peak(st_, c, &amp) == EBUR128_SUCCESS && amp > true_amp)
            true_amp = amp;
        if (ebur128_sample_peak(st_, c, &amp) == EBUR128_SUCCESS && amp > sample_amp)
            sample_amp = amp;
    }
    out->true_peak_db = db_from_amp(true_amp);
    out->sample_peak_db = db_from_amp(sample_amp);

    double short_p = percentile(shorts_, cfg->st_percentile);
    out->lufs_short_p95 = short_p;
    out->lufs_effective = effective(integrated, short_p, cfg->st_weight);

    double threshold = std::pow(10.0, cfg->declip_threshold_db / 20.0);
    clipped_stats(audio->samples, audio->channels, audio->nb_frames, threshold,
                  cfg->declip_min_run, &out->n_clipped_runs,
                  &out->max_clipped_run, &out->n_clipped_samples);

    out->rate = audio->rate;
    out->channels = audio->channels;
    out->nb_frames = audio->nb_frames;
    out->duration = (double)audio->nb_frames / (double)audio->rate;

    reset();
    return 0;
}

/* ------------------------------------------------------------------ C ABI */

const char *cb_wildchild_preset_name(int preset)
{
    switch (preset) {
    case CB_WILD_PRESET_BALANCED:
        return "balanced";
    case CB_WILD_PRESET_FESTIVAL:
        return "festival";
    case CB_WILD_PRESET_BIG_BOOST:
        return "big-boost";
    default:
        return NULL;
    }
}

int cb_wildchild_preset_parse(const char *name)
{
    if (!name)
        return -1;
    for (int p = CB_WILD_PRESET_BALANCED; p <= CB_WILD_PRESET_BIG_BOOST; p++) {
        const char *word = cb_wildchild_preset_name(p);
        if (word && strcasecmp(name, word) == 0)
            return p;
    }
    return -1;
}

void cb_wildchild_config_default(CBWildchildConfig *cfg, int preset)
{
    std::memset(cfg, 0, sizeof(*cfg));
    switch (preset) {
    case CB_WILD_PRESET_FESTIVAL:
        cfg->target_lufs = -9.0;
        cfg->true_peak_dbtp = -1.0;
        break;
    case CB_WILD_PRESET_BIG_BOOST:
        cfg->target_lufs = -7.5;
        cfg->true_peak_dbtp = -0.5;
        break;
    case CB_WILD_PRESET_BALANCED:
    default:
        cfg->target_lufs = -11.0;
        cfg->true_peak_dbtp = -1.0;
        break;
    }
    cfg->preset = preset;
    cfg->declip_threshold_db = -0.1;
    cfg->declip_min_run = 3;
    cfg->saturation_drive = 0.10;
    cfg->limiter_lookahead_ms = 5.0;
    cfg->limiter_release_ms = 50.0;
    cfg->limiter_oversampling = 4;
    cfg->max_boost_db = 12.0;
    cfg->st_percentile = 95.0;
    cfg->st_weight = 0.5;
}

int cb_wildchild_loudness(const CBAudio *audio, const CBWildchildConfig *cfg,
                          CBWildchildLoudness *out)
{
    WildchildAnalyzer analyzer;
    return analyzer.analyze(audio, cfg, out);
}

int cb_wildchild_analyse_file(const char *path, const CBWildchildConfig *cfg,
                              CBWildchildLoudness *out)
{
    CBAudio audio;
    std::memset(&audio, 0, sizeof(audio));
    int ret = cb_decode(path, 0, 0, &audio);
    if (ret < 0)
        return ret;
    WildchildAnalyzer analyzer;
    ret = analyzer.analyze(&audio, cfg, out);
    cb_audio_free(&audio);
    return ret;
}
