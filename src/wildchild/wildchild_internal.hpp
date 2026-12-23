/* Copyright © 2026, Lynne. BSD-2-Clause, see LICENSE.md. */

#ifndef CYANBOX_WILDCHILD_INTERNAL_HPP
#define CYANBOX_WILDCHILD_INTERNAL_HPP

/* WildchildAnalyzer: the C++ behind cyanbox/wildchild.h, one state per
 * measurement, a std::vector of short-term samples and the libebur128
 * meter (as cb_stretch is the C++ behind its C interface). loudness.cpp
 * implements it; nothing else includes this. */

extern "C" {
#include "cyanbox/wildchild.h"
}

#include <ebur128.h>

#include <cmath>
#include <cstddef>
#include <vector>

class WildchildAnalyzer {
public:
    WildchildAnalyzer() = default;
    ~WildchildAnalyzer() { reset(); }
    WildchildAnalyzer(const WildchildAnalyzer &) = delete;
    WildchildAnalyzer &operator=(const WildchildAnalyzer &) = delete;

    /* The measurement, the same contract as cb_wildchild_loudness. */
    int analyze(const CBAudio *audio, const CBWildchildConfig *cfg,
                CBWildchildLoudness *out);

private:
    void reset();
    /* Push the interleaved audio into the meter; every chunk's new
     * short-term value (when it changed) goes into the percentile's
     * pool. 0 or a negative errno. */
    int feed(const float *samples, int64_t frames, int channels, int rate);
    /* The clip-run evidence, one pass over the interleaved audio. */
    void clipped_stats(const float *samples, int channels, int64_t frames,
                       double threshold, int min_run, int64_t *runs,
                       int64_t *max_run, int64_t *samples_at_or_over);

    static double db_from_amp(double amp)
    {
        return amp > 0.0 ? 20.0 * std::log10(amp) : -HUGE_VAL;
    }

    ebur128_state *st_ = nullptr;
    double last_short_ = NAN;     /* the last short-term value recorded */
    std::vector<double> shorts_;  /* the short-term samples, unsorted */
};

#endif /* CYANBOX_WILDCHILD_INTERNAL_HPP */
