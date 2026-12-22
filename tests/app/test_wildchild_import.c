/* Copyright © 2026, Lynne. BSD-2-Clause, see LICENSE.md. */

/* Wildchild at the import (the read-only measure) and on demand (M4):
 * cb_app_wildchild_measure and its skip path, and cb_app_wildchild_tracks
 * (the track's context menu), over the application without a window, on
 * the null audio backend:
 *  - off (the default): a skip (0), the file byte for byte, unmeasured,
 *    no marker;
 *  - on: the file read and its loudness measured (the EBU R128 integrated
 *    and the 4x true peak, kept on the row) - the file byte for byte
 *    (the measure is read-only: the gain runs at the export), no marker
 *    (the marker is the Condition action's); a 48 kHz FLAC measures the
 *    same way, and a 32 kHz FLAC measures too (no encoder in the way);
 *  - the settings (wildchild.enabled, wildchild.preset) survive a save
 *    and a reopen through the setting table;
 *  - on demand (M4): the batch with the config's preset, whatever the
 *    import's switch says - a track never processed is taken, a marked
 *    one runs again and takes the preset's name, a file the encoder will
 *    not take (a 32 kHz FLAC) is refused (byte for byte, no marker) and
 *    the batch goes on; off the UI thread, one batch at a time (-EBUSY),
 *    the results applied as the ticks come.
 *
 * Usage: test_wildchild_import WAV FLAC48 FLAC32 SCRATCH_DIR */

#include "cyanbox/app.h"

#include <ftw.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "cyanbox/formats.h"
#include "cyanbox/wildchild.h"

static int failures;

#define CHECK(cond, ...)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);   \
            fprintf(stderr, __VA_ARGS__);                                     \
            fputc('\n', stderr);                                              \
            failures++;                                                       \
        }                                                                     \
    } while (0)

static int remove_one(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
    remove(path);
    return 0;
}

static void remove_tree(const char *dir)
{
    nftw(dir, remove_one, 16, FTW_DEPTH | FTW_PHYS);
}

static int copy_file(const char *from, const char *to)
{
    uint8_t *data = NULL;
    size_t size = 0;
    int ret = cb_file_read(from, &data, &size);
    if (ret < 0)
        return ret;
    ret = cb_file_write_atomic(to, data, size);
    free(data);
    return ret;
}

/* The size and the bytes' sum: enough to say "the same file". 0 when the
 * file cannot be read. */
static uint64_t hash_file(const char *path)
{
    uint8_t *data = NULL;
    size_t size = 0;
    if (cb_file_read(path, &data, &size) < 0)
        return 0;
    uint64_t h = size;
    for (size_t i = 0; i < size; i++)
        h = h * 31 + data[i];
    free(data);
    return h;
}

/* The measure of a non-silent file: the row keeps a real loudness (never
 * the 0 of the unmeasured) and a true peak at or below 0 dBTP. */
static void check_measured(const char *what, const CBTrack *t)
{
    CHECK(t && t->wc_lufs != 0.0, "%s: the loudness (%f)", what, t ? t->wc_lufs : 0.0);
    CHECK(t && t->wc_peak <= 0.0, "%s: the peak (%f)", what, t ? t->wc_peak : 0.0);
    CHECK(t && t->wc_preset[0] == 0, "%s: a marker (%s)", what, t ? t->wc_preset : "?");
}

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: test_wildchild_import WAV FLAC48 FLAC32 SCRATCH_DIR\n");
        return 2;
    }
    const char *wav = argv[1];
    const char *flac48 = argv[2];
    const char *flac32 = argv[3];
    const char *dir = argv[4];

    remove_tree(dir);
    char *root = cb_path_join(dir, "lib");
    char *music = cb_path_join(dir, "music");
    char *t_off = cb_path_join(music, "off.wav");
    char *t_on = cb_path_join(music, "on.wav");
    char *t_on48 = cb_path_join(music, "on48.flac");
    char *t_bad = cb_path_join(music, "bad.flac");
    if (!root || !music || !t_off || !t_on || !t_on48 || !t_bad || cb_mkdir_p(music) < 0 ||
        copy_file(wav, t_off) < 0 || copy_file(wav, t_on) < 0 || copy_file(flac48, t_on48) < 0 ||
        copy_file(flac32, t_bad) < 0) {
        fprintf(stderr, "cannot set up %s\n", dir);
        return 2;
    }

    /* The settings survive a save and a reopen through the setting
     * table. */
    {
        CBLibrary lib;
        int ret = cb_library_open(&lib, root);
        CHECK(ret == 0, "open: %s", strerror(-ret));
        if (ret == 0) {
            CHECK(cb_config_set(&lib.cfg, "wildchild.enabled", "true") == 0, "set enabled");
            CHECK(cb_config_set(&lib.cfg, "wildchild.preset", "festival") == 0, "set preset");
            CHECK(cb_library_config_save(&lib) == 0, "save the settings");
            cb_library_close(&lib);
            ret = cb_library_open(&lib, root);
            CHECK(ret == 0, "reopen: %s", strerror(-ret));
        }
        if (ret == 0) {
            CHECK(lib.cfg.wildchild_enabled, "enabled survived the reopen");
            CHECK(lib.cfg.wildchild_preset == CB_WILD_PRESET_FESTIVAL, "preset survived (%d)",
                  lib.cfg.wildchild_preset);
            /* The app below wants them off again. */
            CHECK(cb_config_set(&lib.cfg, "wildchild.enabled", "false") == 0, "unset enabled");
            CHECK(cb_config_set(&lib.cfg, "wildchild.preset", "balanced") == 0, "unset preset");
            CHECK(cb_library_config_save(&lib) == 0, "save again");
            cb_library_close(&lib);
        }
    }

    /* Manual: nothing plays unless the test advances it. */
    CBPlayerOptions po;
    cb_player_options_default(&po);
    po.backend = CB_AUDIO_NULL;
    po.period = -480;

    CBApp app;
    int ret = cb_app_create(&app, root, &po, NULL);
    CHECK(ret == 0, "cb_app_create: %s", strerror(-ret));
    if (ret < 0)
        return 1;

    /* Off (the default): a skip, the file byte for byte, unmeasured, no
     * marker. */
    int err = 0;
    uint64_t h = hash_file(t_off);
    CBTrack *off = cb_library_add_file(&app.lib, t_off, &err);
    CHECK(off, "add off: %s", err ? strerror(err) : "?");
    CHECK(cb_app_wildchild_measure(&app, off) == 0, "off: the hook");
    CHECK(hash_file(t_off) == h, "off: the file moved");
    CHECK(off && off->wc_preset[0] == 0, "off: a marker");
    CHECK(off && off->wc_lufs == 0.0 && off->wc_peak == 0.0, "off: measured");

    /* On: the read-only measure - the file byte for byte, the row keeps
     * the loudness (the 0/0 of the unmeasured gone), no marker. */
    app.lib.cfg.wildchild_enabled = true;
    app.lib.cfg.wildchild_preset = CB_WILD_PRESET_BALANCED;
    CBTrack *on = cb_library_add_file(&app.lib, t_on, &err);
    CHECK(on, "add on: %s", err ? strerror(err) : "?");
    h = hash_file(t_on);
    CHECK(cb_app_wildchild_measure(&app, on) == 0, "on: the hook");
    CHECK(hash_file(t_on) == h, "on: the file moved");
    check_measured("on", on);

    /* On, a 48 kHz FLAC: the measure is a plain decode, the rate is
     * nobody's business (no encoder in the way). */
    CBTrack *on48 = cb_library_add_file(&app.lib, t_on48, &err);
    CHECK(on48, "add on48: %s", err ? strerror(err) : "?");
    h = hash_file(t_on48);
    CHECK(cb_app_wildchild_measure(&app, on48) == 0, "on48: the hook");
    CHECK(hash_file(t_on48) == h, "on48: the file moved");
    check_measured("on48", on48);

    /* A 32 kHz FLAC: the encoder refuses the rate, the measure does not
     * (the hook's old -ENOTSUP path is the Condition action's now). */
    CBTrack *bad = cb_library_add_file(&app.lib, t_bad, &err);
    CHECK(bad, "add bad: %s", err ? strerror(err) : "?");
    h = hash_file(t_bad);
    CHECK(cb_app_wildchild_measure(&app, bad) == 0, "bad: the hook");
    CHECK(hash_file(t_bad) == h, "bad: the file moved");
    check_measured("bad", bad);
    CBTrack *again = cb_library_add_file(&app.lib, t_off, &err);
    CHECK(again, "the import went on: %s", err ? strerror(err) : "?");

    /* The measurements are the row's: a re-probe (the refresh) keeps
     * them, and a file the Condition action rewrites is not the one that
     * was measured - the next section's batch says so on `on48`. */

    /* On demand (M4, the track's context menu), on the worker thread:
     * the batch with the config's preset, whatever the import's switch
     * says - `off` was never processed, `on48` is measured (no marker)
     * and is taken, `bad` the encoder will not take (a 32 kHz FLAC). One
     * batch at a time (-EBUSY); the results are applied on the owner
     * thread, as the ticks come. */
    app.lib.cfg.wildchild_enabled = false;
    app.lib.cfg.wildchild_preset = CB_WILD_PRESET_BIG_BOOST;
    uint64_t ids[3] = { off->id, on48->id, bad->id };
    uint64_t h_off = hash_file(t_off);
    uint64_t h_bad = hash_file(t_bad);
    CHECK(cb_app_wildchild_tracks(&app, ids, 3) == 0, "batch: the dispatch");
    CHECK(cb_app_wildchild_tracks(&app, ids, 3) == -EBUSY, "batch: the overlap");
    for (int i = 0; i < 2000000 && app.wildchild.running; i++)
        cb_app_tick(&app);
    CHECK(!app.wildchild.running, "batch: still running");
    CHECK(app.wildchild.done == 2 && app.wildchild.failed == 1, "batch: the count (%d/%d)",
          app.wildchild.done, app.wildchild.failed);
    CHECK(hash_file(t_off) != h_off, "batch: the unprocessed file stayed");
    CHECK(off && !strcmp(off->wc_preset, "big-boost"), "batch: the unprocessed marker (%s)",
          off ? off->wc_preset : "?");
    CHECK(on48 && !strcmp(on48->wc_preset, "big-boost"), "batch: the marker (%s)",
          on48 ? on48->wc_preset : "?");
    /* The rewrite is not the file that was measured: the measurements
     * are gone (0/0), the marker stays. */
    CHECK(on48 && on48->wc_lufs == 0.0 && on48->wc_peak == 0.0, "batch: the stale measure (%f/%f)",
          on48 ? on48->wc_lufs : 0.0, on48 ? on48->wc_peak : 0.0);
    CHECK(hash_file(t_bad) == h_bad, "batch: the refused file moved");
    CHECK(bad && bad->wc_preset[0] == 0, "batch: a marker on the refused");
    /* A batch that all takes: 0 (the marked tracks run again). */
    uint64_t two[2] = { on->id, on48->id };
    CHECK(cb_app_wildchild_tracks(&app, two, 2) == 0, "batch: the clean run");
    for (int i = 0; i < 2000000 && app.wildchild.running; i++)
        cb_app_tick(&app);
    CHECK(!app.wildchild.running, "batch: the clean run ran on");
    CHECK(app.wildchild.done == 2 && app.wildchild.failed == 0, "batch: the clean count");

    cb_app_destroy(&app);

    free(t_off);
    free(t_on);
    free(t_on48);
    free(t_bad);
    free(music);
    free(root);
    remove_tree(dir);

    printf(failures ? "FAIL\n" : "ok\n");
    return failures ? 1 : 0;
}
