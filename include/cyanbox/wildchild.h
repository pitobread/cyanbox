/* Copyright © 2026, Lynne. BSD-2-Clause, see LICENSE.md. */

#ifndef CYANBOX_WILDCHILD_H
#define CYANBOX_WILDCHILD_H

/* Wildchild: batch loudness normalisation and dynamics processing
 * (Project Wildchild), the consistent beatmatching loudness of a well
 * prepared library without harsh digital clipping.
 *
 * M1 measures: EBU R128 integrated loudness (LUFS-I), the 95th percentile
 * of the 3-second short-term loudness (LUFS-S), the effective loudness
 * (their 0.5/0.5 blend: a track with a long quiet intro and heavy drops
 * must not be under-gained), the 4x-oversampled true peak, and the
 * evidence of flat-topped digital clipping. The processing stages
 * (de-clip, saturation, the 4x true-peak limiter) and the re-encode come
 * on top of this; every setting they need already lives in
 * CBWildchildConfig, hardcoded CDJ-safe, so a settings panel later only
 * has to edit the struct.
 *
 * Audio is decoded, on the players' timeline (cyanbox/audio.h); nothing
 * here reads a file except cb_wildchild_analyse_file. Thread safe: each
 * call owns its state, so the library can run many tracks at once. */

#include "cyanbox/audio.h"

/* The V1 presets: fixed targets, the rest of the pipeline hardcoded.
 * -1.0 dBTP is the CDJ/encoder ceiling; Big Boost trades 0.5 dB of it for
 * size. */
enum CBWildchildPreset {
    CB_WILD_PRESET_BALANCED = 0,    /* -11.0 LUFS, -1.0 dBTP */
    CB_WILD_PRESET_FESTIVAL = 1,    /* -9.0 LUFS, -1.0 dBTP */
    CB_WILD_PRESET_BIG_BOOST = 2,   /* -7.5 LUFS, -0.5 dBTP */
};
/* The preset's words (balanced, festival, big-boost); NULL when unknown. */
const char *cb_wildchild_preset_name(int preset);
/* The preset by its words, case-insensitive; -1 when unknown. */
int  cb_wildchild_preset_parse(const char *name);

/* Every Wildchild setting, the preset's two targets and the DSP internals
 * hardcoded CDJ-safe (a V2 settings panel edits this struct; nothing
 * outside it changes). */
typedef struct CBWildchildConfig {
    int    preset;              /* one of CBWildchildPreset */
    double target_lufs;         /* the integrated loudness to land on */
    double true_peak_dbtp;      /* the brickwall's ceiling (dBTP) */
    /* The stages, hardcoded for now (M1 reads only the de-clip pair). */
    double declip_threshold_db;  /* -0.1: at/over this (dBFS) a sample is
                                   clipping evidence (a flat-topped peak) */
    int    declip_min_run;       /* 3: a run of this many consecutive
                                   over-threshold samples is a clipped peak */
    double saturation_drive;     /* 0.10: the tanh stage's drive, ~10 % */
    double limiter_lookahead_ms; /* 5.0 */
    double limiter_release_ms;   /* 50.0: the gain-reduction release */
    int    limiter_oversampling; /* 4: the true-peak limiter's factor */
    double max_boost_db;         /* 12.0: the makeup gain's cap (a badly
                                   recorded track must not get its noise
                                   floor raised with it) */
    /* The effective loudness: the 95th percentile of the 3-second
     * short-term loudness, blended with the integrated. */
    double st_percentile;        /* 95 */
    double st_weight;            /* 0.5: effective = (1-w)*I + w*S */
} CBWildchildConfig;
/* The preset's defaults, every field set; an unknown preset is Balanced. */
void cb_wildchild_config_default(CBWildchildConfig *cfg, int preset);

/* A track's loudness, measured. The -HUGE_VAL fields are silent: the
 * integrated (and, with it, the effective) is -HUGE_VAL when the track's
 * gate never opens, the percentile when no 3-second window filled. */
typedef struct CBWildchildLoudness {
    double  lufs_integrated;   /* EBU R128 I (LUFS) */
    double  lufs_short_p95;    /* the 95th percentile of the 3-s short-term */
    double  lufs_effective;    /* (1-w)*I + w*S as the config says */
    double  true_peak_db;      /* the max true peak, dBTP, 4x oversampled */
    double  sample_peak_db;    /* the max sample peak, dBFS */
    double  duration;          /* seconds */
    int     rate, channels;
    int64_t nb_frames;
    int64_t n_clipped_runs;     /* runs of at least declip_min_run
                                  consecutive samples at/over the
                                  declip threshold, all channels */
    int64_t max_clipped_run;    /* the longest of them in samples, 0 none */
    int64_t n_clipped_samples;  /* samples at/over the threshold, all
                                  channels (runs of any length) */
} CBWildchildLoudness;

/* The loudness of decoded audio (cyanbox/audio.h CBAudio, 1 or 2
 * channels), through libebur128 (EBUR128_MODE_I | _S | _TRUE_PEAK):
 * integrated, the short-term's 95th percentile, the effective blend, the
 * true peak (per channel, the max) and the sample peak, plus the
 * clip-run evidence. -EINVAL for audio that is not 1 or 2 channels (the
 * mixers and the decks only are), -ENOMEM when the meter cannot be
 * built. cfg may be NULL (Balanced's defaults). */
int cb_wildchild_loudness(const CBAudio *audio, const CBWildchildConfig *cfg,
                          CBWildchildLoudness *out);
/* The same, over a file: decoded whole, native channels (more than two
 * mixed to stereo) and rate, as the players hear it. The decode's errors
 * (a missing file, an unreadable one) come through as they are. */
int cb_wildchild_analyse_file(const char *path, const CBWildchildConfig *cfg,
                              CBWildchildLoudness *out);

/* M2a, the processing: what the chain did to one decoded buffer.
 * The de-clip's evidence (the runs it rebuilt and the peaks it let
 * through), the stages' gains (the saturation's compensation, the makeup
 * the effective loudness asked for, the limiter's deepest reduction), its
 * ceiling, and the latency the lookahead holds, then the same loudness
 * measurement as the input, re-run on the output (the loudness that was
 * aimed for, the ceiling that was kept, the flat-topped evidence that
 * was gone). */
typedef struct CBWildchildProcessReport {
    int64_t nb_frames;    /* unchanged by the chain, the input's */
    int     rate, channels;
    int64_t declip_runs;      /* the clipped runs rebuilt, 0 when the
                                input had none at/over the threshold */
    int64_t declip_samples;   /* the samples the de-clip touched */
    double  declip_peak_db;   /* the highest peak it let through (dBFS),
                                -inf when it rebuilt nothing */
    double  saturation_gain_db;  /* the tanh stage's unity compensation */
    double  makeup_gain_db;      /* the static gain applied (dB): the
                                    integrated's ask (the target minus the
                                    integrated), the headroom's cap first
                                    (the ceiling minus the measured true
                                    peak), then max_boost_db; negative when
                                    the track is brought down */
    double  lufs_target;         /* the preset's integrated target */
    double  limiter_ceiling_dbtp;
    double  min_gain_db;         /* the limiter's deepest reduction (<= 0) */
    int64_t limiter_hits;        /* frames it reduced (any channel) */
    int64_t latency_samples;     /* the lookahead's delay, 0 when the
                                    limiter is off */
    /* The output, re-measured with cb_wildchild_loudness. */
    double  lufs_integrated, lufs_effective, true_peak_db, sample_peak_db;
    int64_t n_clipped_runs;
} CBWildchildProcessReport;

#ifdef __cplusplus
extern "C" {
#endif

/* The M2a chain, in place over audio->samples (the input is overwritten):
 * the de-clip (when stats->n_clipped_runs is at all), the tanh warmth,
 * the makeup gain (the effective loudness to the target, capped), and the
 * 4x true-peak limiter with cfg's lookahead, then a re-measurement of the
 * result into out_report. audio and stats must agree on shape (the stats
 * of this buffer, as cb_wildchild_loudness gave them); stats may be NULL
 * (nothing clipped, nothing to measure against: the warmth and the
 * ceiling only). -EINVAL for an audio the loudness would reject, -ENOMEM
 * when the limiter's delay cannot be built. */
int cb_wildchild_process(CBAudio *audio, const CBWildchildConfig *cfg,
                         const CBWildchildLoudness *stats,
                         CBWildchildProcessReport *out_report);

/* M2b, the file: the chain over a file, the result written to out_path
 * and the report of what it did. The shape is the input's (rate,
 * channels, frames); the format is out_path's extension, the encoder's
 * (cyanbox/audio.h): .wav (16-bit, any rate), .mp3 (320 kbit/s, the
 * 44.1 kHz timeline) and .flac (the 44.1 kHz timeline; -ENOTSUP for an
 * input at another rate). The source's tags and cover ride along on MP3
 * and FLAC. Atomic: the audio is decoded and processed in memory before
 * anything is written, the output goes to a temp file next to out_path
 * and is renamed into place when it is whole, so a failure (a decode's,
 * the chain's, the encoder's) leaves out_path exactly as it was. out_path
 * may be the input itself (the in-place re-encode: the audio is in
 * memory before the rename). -EINVAL for an unknown extension. */
int cb_wildchild_process_file(const char *path, const char *out_path,
                              const CBWildchildConfig *cfg,
                              CBWildchildProcessReport *out_report);

/* M3, the export's staging: the chain over a source file, the result
 * written to staging_path as a plain 16-bit WAV (at the source's rate
 * and channels; the caller's encoder takes the tags and cover from the
 * source, as it would), and the source never written. The source is
 * decoded as the players hear it (native
 * rate and channels, more than two mixed to stereo), the chain runs in
 * memory, and the processed audio is the staged file; the caller encodes
 * it to the stick's format (cyanbox/audio.h cb_encode), so the gain pass
 * is a lossless render before the encode, whatever the stick's format.
 * Atomic as cb_wildchild_process_file, in staging_path's own directory
 * (the temp files live beside it, so the directory is the export's
 * staging area): a failure (a decode's, the chain's, the writer's)
 * leaves staging_path exactly as it was and the source untouched.
 * out->in is the source measured (the gain's ask comes from it),
 * out->chain the chain's report (the applied gain, the ceiling kept, the
 * output re-measured), out->src_size/src_mtime the source file's, for
 * the export's manifest. cfg may be NULL (Balanced's defaults). */
typedef struct CBWildchildStage {
    CBWildchildLoudness      in;       /* the source, measured */
    CBWildchildProcessReport chain;    /* what the chain did, and the
                                          output re-measured */
    int64_t                  src_size; /* the source file's (stat) */
    int64_t                  src_mtime;
} CBWildchildStage;

int cb_wildchild_stage(const char *path, const char *staging_path,
                       const CBWildchildConfig *cfg, CBWildchildStage *out);

#ifdef __cplusplus
}
#endif

#endif /* CYANBOX_WILDCHILD_H */
