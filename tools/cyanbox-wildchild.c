/* Copyright © 2026, Lynne. BSD-2-Clause, see LICENSE.md. */

/* cyanbox-wildchild: Wildchild's loudness and true-peak measurement for
 * files (the wildchild module, M1): each file, decoded as the players
 * hear it, through the EBU R128 meter - the integrated loudness, the
 * short-term's 95th percentile, the effective blend, the 4x true peak,
 * and the flat-topped clip evidence. The preset only selects the
 * measurement's config; the processing stages that read it come later.
 *
 *   cyanbox-wildchild [options] FILE...
 *     -p, --preset NAME   balanced (default) | festival | big-boost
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
        break;
    }
    if (i >= argc) {
        usage(stderr);
        return 2;
    }

    for (; i < argc; i++) {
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
