/* Copyright © 2026, Lynne. BSD-2-Clause, see LICENSE.md. */

/* Wildchild M2a: the chain, in place over a decoded buffer. Four simple
 * stages, in order: the de-clip rebuilds the flat-topped runs (a
 * parabolic bridge between the non-clipped neighbours, the peak
 * extrapolated from the run's edge and capped), the tanh warmth with its
 * unity compensation, one static gain for the whole buffer (the
 * integrated loudness to the target, the headroom's cap first: a peak
 * already near the ceiling leaves no room to boost, so the gain stops at
 * the ceiling and the track lands short of the target instead of
 * ducked), and a block lookahead true-peak limiter that only crosses
 * what the gain let past the ceiling (one gain decision per delay block,
 * the 4x parabolic peak, a one-pole release, a final clamp at the
 * ceiling), so the output keeps its frame count and alignment.
 * Then the loudness of the result, re-measured. Nothing here
 * touches a file; cb_wildchild_process is the C wrapper below. */

#include "wildchild_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

/* The de-clip, one pass per channel. A run of at least min_run
 * consecutive samples at/over the threshold is one clipped peak: the
 * peak's height is the higher edge neighbour, lifted by the edge's
 * slope over half the run (a clipped sine's edge falls off at its own
 * rate), capped at twice the threshold (the true peak went past the
 * clip, never much further), never left below the threshold (a rebuilt
 * peak at the threshold would read as clipping evidence again); the
 * run is then written as the parabola through the two neighbours with
 * that peak at its middle, smooth and single-signed (a run cannot
 * cross zero). The flat top is gone; the ceiling the limiter keeps
 * later is what keeps the rebuilt peaks honest. */
void declip(float *s, int ch, int64_t frames, double thr, int min_run,
            int64_t *runs, int64_t *samples, double *peak)
{
    *runs = 0;
    *samples = 0;
    *peak = 0.0;
    for (int c = 0; c < ch; c++) {
        int64_t i = 0;
        while (i < frames) {
            if (std::fabs(s[i * ch + c]) < thr) {
                i++;
                continue;
            }
            int64_t a = i;
            while (i < frames && std::fabs(s[i * ch + c]) >= thr)
                i++;
            int64_t b = i - 1, len = b - a + 1;
            if (len < min_run)
                continue;
            /* A clip is a flat top (the samples sit at the clip level,
             * dither aside); a sine peak's dome spans threshold to peak
             * (about 0.011 at full scale) and is not a clip. The same
             * flatness test as the measurement, so the two agree on
             * which runs exist. */
            double lo = 2.0, hi = 0.0;
            for (int64_t j = a; j <= b; j++) {
                double v = std::fabs((double)s[j * ch + c]);
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
            if (hi - lo >= 0.008)
                continue;

            float L = (a > 0) ? s[(a - 1) * ch + c] : 0.0f;
            float R = (b + 1 < frames) ? s[(b + 1) * ch + c] : 0.0f;
            double est = std::max(std::fabs(L), std::fabs(R));
            if (a >= 2)
                est += (std::fabs(L) - std::fabs(s[(a - 2) * ch + c])) * (len / 2.0);
            if (b + 2 < frames)
                est += (std::fabs(R) - std::fabs(s[(b + 2) * ch + c])) * (len / 2.0);
            double pk = std::min(2.0 * thr, std::max(est, 1.1 * thr));
            int sign = (s[a * ch + c] >= 0.0f) ? 1 : -1;

            /* The parabola (1-t)^2 L + 2 t (1-t) M + t^2 R has its
             * middle value 0.25 L + 0.5 M + 0.25 R: choose M so that
             * middle is the rebuilt peak. */
            double M = 2.0 * (sign * pk) - 0.5 * (L + R);
            for (int64_t k = 0; k <= len; k++) {
                double t = (double)k / (double)(len + 1);
                s[(a + k) * ch + c] =
                    (float)((1 - t) * (1 - t) * L + 2 * t * (1 - t) * M + t * t * R);
            }
            (*runs)++;
            *samples += len;
            *peak = std::max(*peak, pk);
        }
    }
}

/* The 4x true peak of one block: every endpoint and, for each triple of
 * consecutive samples, the parabola through them, its vertex kept when
 * it falls inside the sample interval (the same shape libebur128's
 * 4x-oversampled peak has, cheap). */
double block_peak(const float *s, int ch, int64_t i0, int64_t i1)
{
    double peak = 0.0;
    for (int c = 0; c < ch; c++) {
        const float *p = s + i0 * ch + c;
        int64_t n = i1 - i0;
        for (int64_t i = 0; i < n; i++)
            peak = std::max(peak, (double)std::fabs(p[i]));
        for (int64_t i = 0; i + 2 < n; i++) {
            double d = p[i] - 2.0 * p[i + 1] + p[i + 2];
            if (std::fabs(d) < 1e-12)
                continue;
            double t = (p[i] - p[i + 2]) / (2.0 * d);
            if (t <= -0.5 || t >= 0.5)
                continue;
            peak = std::max(peak, std::fabs(p[i + 1] - 0.25 * (p[i] - p[i + 2]) * t));
        }
    }
    return peak;
}

/* The lookahead limiter, per block of `delay` frames: only a block whose
 * 4x peak actually crosses the ceiling is reduced (the ceiling over the
 * peak, nothing below it touched), a one-pole release back to unity, and
 * a final clamp at the ceiling (the brickwall, the parabolic estimate's
 * under-read left for it). The blocks are disjoint, so the in-place write
 * never reads past it. The headroom's cap upstream keeps the crossings
 * rare; this is the safety net, and the clamp is the ceiling. */
void limiter(float *s, int ch, int64_t frames, int delay, int rate, double ceiling,
             double release_s, double *min_gain, int64_t *hits)
{
    double env[2] = {1.0, 1.0};
    double rel = 1.0 - std::exp(-((double)delay / (double)rate) / release_s);
    *min_gain = 1.0;
    *hits = 0;
    for (int64_t b0 = 0; b0 < frames; b0 += delay) {
        int64_t b1 = std::min(frames, b0 + (int64_t)delay);
        double peak = block_peak(s, ch, b0, b1);
        bool hit = false;
        for (int c = 0; c < ch; c++) {
            double target = (peak > ceiling) ? ceiling / peak : 1.0;
            env[c] = std::min(env[c], target); /* the attack, now */
            env[c] += (1.0 - env[c]) * rel;    /* the release, per block */
            *min_gain = std::min(*min_gain, env[c]);
            if (env[c] < 1.0 - 1e-9)
                hit = true;
        }
        if (hit)
            *hits += b1 - b0;
        for (int64_t i = b0; i < b1; i++)
            for (int c = 0; c < ch; c++)
                s[i * ch + c] = (float)CB_CLAMP((double)s[i * ch + c] * env[c],
                                                -ceiling, ceiling);
    }
}

} // namespace

int cb_wildchild_process(CBAudio *audio, const CBWildchildConfig *cfg,
                         const CBWildchildLoudness *stats,
                         CBWildchildProcessReport *out_report)
{
    if (!audio || !audio->samples || !out_report)
        return CB_ERROR(EINVAL);
    if (audio->channels < 1 || audio->channels > 2 || audio->rate <= 0 ||
        audio->nb_frames <= 0)
        return CB_ERROR(EINVAL);
    CBWildchildConfig def;
    if (!cfg) {
        cb_wildchild_config_default(&def, CB_WILD_PRESET_BALANCED);
        cfg = &def;
    }

    std::memset(out_report, 0, sizeof(*out_report));
    out_report->nb_frames = audio->nb_frames;
    out_report->rate = audio->rate;
    out_report->channels = audio->channels;
    out_report->lufs_target = cfg->target_lufs;
    out_report->limiter_ceiling_dbtp = cfg->true_peak_dbtp;
    out_report->declip_peak_db = -HUGE_VAL;
    out_report->min_gain_db = 0.0;

    float *s = audio->samples;
    int ch = audio->channels;
    int64_t frames = audio->nb_frames;

    /* 1. The de-clip, only when the input has clipping evidence. */
    if (stats && stats->n_clipped_runs > 0) {
        double thr = std::pow(10.0, cfg->declip_threshold_db / 20.0);
        double peak = 0.0;
        declip(s, ch, frames, thr, cfg->declip_min_run, &out_report->declip_runs,
               &out_report->declip_samples, &peak);
        out_report->declip_peak_db =
            peak > 0.0 ? 20.0 * std::log10(peak) : -HUGE_VAL;
    }

    /* 2. The warmth (unity-compensated tanh) and 3. the static gain,
     * one pass: the integrated loudness to the target, the headroom's
     * cap first (the ceiling minus the measured true peak: a hot master
     * stops short of the target instead of ducked), then the boost's
     * cap (a badly recorded track's noise floor is not raised with it).
     * One constant for the whole buffer: the relative dynamics between
     * the sections, untouched. */
    double drive = cfg->saturation_drive;
    double comp = (drive > 0.0) ? 1.0 / std::tanh(drive) : 1.0;
    double gain_db = 0.0;
    if (stats && std::isfinite(stats->lufs_integrated) &&
        std::isfinite(stats->true_peak_db)) {
        gain_db = cfg->target_lufs - stats->lufs_integrated; /* the ask */
        gain_db = std::min(gain_db, cfg->true_peak_dbtp - stats->true_peak_db);
        gain_db = std::min(gain_db, cfg->max_boost_db);
    }
    double gain = comp * std::pow(10.0, gain_db / 20.0);
    if (drive > 0.0)
        for (int64_t i = 0; i < frames * ch; i++)
            s[i] = (float)(std::tanh(drive * s[i]) * gain);
    else
        for (int64_t i = 0; i < frames * ch; i++)
            s[i] = (float)(s[i] * gain);
    out_report->saturation_gain_db = 20.0 * std::log10(comp);
    out_report->makeup_gain_db = gain_db;

    /* 4. The limiter: the lookahead's delay in frames, the ceiling in
     * amplitude. The output keeps every frame, the delay is the
     * latency a real-time caller would hold. */
    int delay = (int)std::llround(cfg->limiter_lookahead_ms / 1000.0 *
                                  (double)audio->rate);
    if (delay < 1)
        delay = 1;
    double ceiling = std::pow(10.0, cfg->true_peak_dbtp / 20.0);
    double min_gain = 0.0;
    int64_t hits = 0;
    limiter(s, ch, frames, delay, audio->rate, ceiling, cfg->limiter_release_ms,
            &min_gain, &hits);
    out_report->min_gain_db = min_gain > 0.0 ? 20.0 * std::log10(min_gain) : -HUGE_VAL;
    out_report->limiter_hits = hits;
    out_report->latency_samples = delay;

    /* 5. The result, measured as it will be heard. */
    CBWildchildLoudness m;
    int ret = cb_wildchild_loudness(audio, cfg, &m);
    if (ret < 0)
        return ret;
    out_report->lufs_integrated = m.lufs_integrated;
    out_report->lufs_effective = m.lufs_effective;
    out_report->true_peak_db = m.true_peak_db;
    out_report->sample_peak_db = m.sample_peak_db;
    out_report->n_clipped_runs = m.n_clipped_runs;
    return 0;
}
