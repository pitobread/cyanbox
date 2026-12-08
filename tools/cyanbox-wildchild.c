/* Copyright © 2026, Lynne. BSD-2-Clause, see LICENSE.md. */

/* cyanbox-wildchild: Wildchild's loudness and true-peak measurement for
 * files (the wildchild module, M1), and the M2a chain on top (-o):
 * each file, decoded as the players hear it, through the EBU R128 meter
 * - the integrated loudness, the short-term's 95th percentile, the
 * effective blend, the 4x true peak, and the flat-topped clip evidence
 * - then, with -o, the in-place chain (de-clip, the tanh warmth, the
 * makeup, the 4x true-peak limiter) and the processed audio written as
 * a 16-bit WAV, to be heard on the decks. The preset selects the
 * config both read.
 *
 *   cyanbox-wildchild [options] FILE...
 *     -p, --preset NAME   balanced (default) | festival | big-boost
 *     -o, --out FILE      run the chain and write the result (one file)
 *     -h, --help
 *
 * A file that cannot be decoded is reported and the rest goes on; the
 * exit status is 1 when any file failed. */

#include "cyanbox/common.h"
#include "cyanbox/wildchild.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(FILE *to)
{
    fprintf(to,
            "usage: cyanbox-wildchild [options] FILE...\n"
            "  -p, --preset NAME   balanced (default) | festival | big-boost\n"
            "  -o, --out FILE      run the chain and write the result (one file)\n"
            "  -h, --help\n");
}

/* A dB value's words: -inf for the silent, else two decimals. */
static void db_words(double db, char *out, size_t n)
{
    if (db == -HUGE_VAL)
        snprintf(out, n, "-inf");
    else
        snprintf(out, n, "%+.2f", db);
}

/* A 16-bit PCM WAV, the processed audio's shape (the chain keeps the
 * input's rate and channels). 0 on a written file. */
static int write_wav16(const char *path, int rate, int channels, const float *pcm,
                       int64_t frames)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return -1;
    uint32_t data_size = (uint32_t)(frames * channels * 2);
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
    if (fwrite(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        fclose(f);
        return -1;
    }
    for (int64_t i = 0; i < frames * channels; i++) {
        float v = CB_CLAMP(pcm[i], -1.0f, 1.0f);
        int16_t s = (int16_t)lrintf(v * 32768.0f);
        if (fputc(s & 255, f) == EOF || fputc((s >> 8) & 255, f) == EOF) {
            fclose(f);
            return -1;
        }
    }
    return fclose(f) == 0 ? 0 : -1;
}

/* The chain's report: what it did, and what the result measured. */
static void report_process(const char *out_path, const CBWildchildProcessReport *r)
{
    char d[32], w[32], m[32], g[32], i[32], e[32], tp[32], sp[32];
    db_words(r->declip_peak_db, d, sizeof(d));
    snprintf(w, sizeof(w), "%+.2f", r->saturation_gain_db);
    snprintf(m, sizeof(m), "%+.2f", r->makeup_gain_db);
    snprintf(g, sizeof(g), "%+.2f", r->min_gain_db);
    db_words(r->lufs_integrated, i, sizeof(i));
    db_words(r->lufs_effective, e, sizeof(e));
    db_words(r->true_peak_db, tp, sizeof(tp));
    db_words(r->sample_peak_db, sp, sizeof(sp));
    printf("  -> %s\n", out_path);
    printf("     de-clip   "  "%" PRId64 " run%s rebuilt (%" PRId64 " smp), peak %s dBFS\n",
           r->declip_runs, r->declip_runs == 1 ? "" : "s", r->declip_samples, d);
    printf("     warmth    %s dB (tanh compensation)\n", w);
    printf("     makeup    %s dB (target %+.1f LUFS)\n", m, r->lufs_target);
    if (r->limiter_hits)
        printf("     limiter   %s dB deepest, %" PRId64 " frame%s hit, ceiling %+.1f dBTP\n",
               g, r->limiter_hits, r->limiter_hits == 1 ? "" : "s",
               r->limiter_ceiling_dbtp);
    else
        printf("     limiter   no reduction, ceiling %+.1f dBTP\n",
               r->limiter_ceiling_dbtp);
    printf("     latency   %" PRId64 " smp lookahead\n", r->latency_samples);
    printf("     out LUFS  I %s, effective %s\n", i, e);
    printf("     out peak  %s dBTP / %s dBFS, %" PRId64 " clipped run%s\n", tp, sp,
           r->n_clipped_runs, r->n_clipped_runs == 1 ? "" : "s");
}

static void report(const char *path, const CBWildchildLoudness *m)
{
    char l_i[32], l_s[32], l_e[32], tp[32], sp[32];
    db_words(m->lufs_integrated, l_i, sizeof(l_i));
    db_words(m->lufs_short_p95, l_s, sizeof(l_s));
    db_words(m->lufs_effective, l_e, sizeof(l_e));
    db_words(m->true_peak_db, tp, sizeof(tp));
    db_words(m->sample_peak_db, sp, sizeof(sp));
    printf("%s\n", path);
    printf("  duration    %.1f s, %d Hz, %d ch\n", m->duration, m->rate, m->channels);
    printf("  LUFS-I      %s\n", l_i);
    printf("  LUFS-S p95  %s\n", l_s);
    printf("  effective   %s\n", l_e);
    printf("  true peak   %s dBTP\n", tp);
    printf("  sample peak %s dBFS\n", sp);
    printf("  clipped     %" PRId64 " run%s (longest %" PRId64
           " smp), %" PRId64 " smp at/over -0.1 dBFS\n",
           m->n_clipped_runs, m->n_clipped_runs == 1 ? "" : "s", m->max_clipped_run,
           m->n_clipped_samples);
}

int main(int argc, char **argv)
{
    CBWildchildConfig cfg;
    cb_wildchild_config_default(&cfg, CB_WILD_PRESET_BALANCED);
    const char *out_path = NULL;
    int i, failed = 0;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage(stdout);
            return 0;
        }
        if ((!strcmp(argv[i], "-p") || !strcmp(argv[i], "--preset")) && i + 1 < argc) {
            int preset = cb_wildchild_preset_parse(argv[++i]);
            if (preset < 0) {
                fprintf(stderr, "cyanbox-wildchild: unknown preset '%s' "
                        "(balanced, festival, big-boost)\n", argv[i]);
                return 2;
            }
            cb_wildchild_config_default(&cfg, preset);
            continue;
        }
        if ((!strcmp(argv[i], "-o") || !strcmp(argv[i], "--out")) && i + 1 < argc) {
            out_path = argv[++i];
            continue;
        }
        break;
    }
    if (i >= argc) {
        usage(stderr);
        return 2;
    }
    if (out_path && argc - i != 1) {
        fprintf(stderr, "cyanbox-wildchild: -o takes exactly one file\n");
        return 2;
    }

    for (; i < argc; i++) {
        if (out_path) {
            CBAudio audio;
            memset(&audio, 0, sizeof(audio));
            int ret = cb_decode(argv[i], 0, 0, &audio);
            if (ret < 0) {
                fprintf(stderr, "cyanbox-wildchild: %s: %s\n", argv[i],
                        strerror(-ret));
                failed = 1;
                continue;
            }
            CBWildchildLoudness in;
            ret = cb_wildchild_loudness(&audio, &cfg, &in);
            if (ret < 0) {
                cb_audio_free(&audio);
                fprintf(stderr, "cyanbox-wildchild: %s: %s\n", argv[i],
                        strerror(-ret));
                failed = 1;
                continue;
            }
            CBWildchildProcessReport r;
            ret = cb_wildchild_process(&audio, &cfg, &in, &r);
            if (ret < 0) {
                cb_audio_free(&audio);
                fprintf(stderr, "cyanbox-wildchild: %s: %s\n", argv[i],
                        strerror(-ret));
                failed = 1;
                continue;
            }
            ret = write_wav16(out_path, audio.rate, audio.channels, audio.samples,
                              audio.nb_frames);
            cb_audio_free(&audio);
            if (ret < 0) {
                fprintf(stderr, "cyanbox-wildchild: %s: %s\n", out_path,
                        strerror(-ret));
                failed = 1;
                continue;
            }
            report(argv[i], &in);
            report_process(out_path, &r);
            continue;
        }
        CBWildchildLoudness m;
        int ret = cb_wildchild_analyse_file(argv[i], &cfg, &m);
        if (ret < 0) {
            fprintf(stderr, "cyanbox-wildchild: %s: %s\n", argv[i], strerror(-ret));
            failed = 1;
            continue;
        }
        report(argv[i], &m);
    }
    return failed;
}
