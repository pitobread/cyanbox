/* Copyright © 2026, Lynne. BSD-2-Clause, see LICENSE.md. */

/* Wildchild M2b, the file chain: the file decoded as the players hear
 * it (native rate and channels), the M2a chain run on the result in
 * memory, and the processed audio written to out_path with the encoder
 * (cyanbox/audio.h): a 16-bit WAV at the source's rate, or 16-bit FLAC
 * or MP3 at it (44.1 or 48 kHz for every format, up to 96 kHz for FLAC
 * and WAV; the source's tags and cover ride along on those two). Atomic:
 * the audio is in memory before anything is written, the output goes to
 * a temp file next to out_path and is renamed into place when it is
 * whole, so any failure leaves out_path exactly as it was; out_path may
 * be the input itself. */

#include "wildchild_internal.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" {
#include "cyanbox/common.h"
}

namespace {

/* The output format by out_path's extension. */
enum { FMT_WAV, FMT_MP3, FMT_FLAC };

int format_of(const char *path)
{
    const char *dot = strrchr(path, '.');
    if (!dot)
        return -1;
    if (!strcasecmp(dot + 1, "wav"))
        return FMT_WAV;
    if (!strcasecmp(dot + 1, "mp3"))
        return FMT_MP3;
    if (!strcasecmp(dot + 1, "flac"))
        return FMT_FLAC;
    return -1;
}

/* The write and seek cb_encode asks for, over a FILE*. */
int file_write(void *opaque, const uint8_t *buf, int size)
{
    return fwrite(buf, 1, (size_t)size, (FILE *)opaque) == (size_t)size ? 0 : -1;
}

int64_t file_seek(void *opaque, int64_t offset, int whence)
{
    FILE *f = (FILE *)opaque;
    return fseeko(f, offset, whence) == 0 ? ftello(f) : -1;
}

/* Little-endian writers (WAV is little-endian). */
void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* A 16-bit PCM WAV (the same layout the CLI writes), over a FILE*. */
int wav_write(FILE *f, int rate, int channels, const float *s, int64_t frames)
{
    const uint32_t data = (uint32_t)(frames * channels * 2);
    uint8_t h[44];
    memcpy(h, "RIFF", 4);
    put32(h + 4, 36 + data);
    memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, 16);            /* PCM */
    put16(h + 20, 1);
    put16(h + 22, (uint16_t)channels);
    put32(h + 24, (uint32_t)rate);
    put32(h + 28, (uint32_t)(rate * channels * 2));
    put16(h + 32, (uint16_t)(channels * 2));
    put16(h + 34, 16);
    memcpy(h + 36, "data", 4);
    put32(h + 40, data);
    if (fwrite(h, 1, 44, f) != 44)
        return -1;
    uint8_t b[2];
    for (int64_t i = 0; i < frames * channels; i++) {
        double v = s[i];
        if (v > 1.0)
            v = 1.0;
        else if (v < -1.0)
            v = -1.0;
        const uint16_t x = (uint16_t)(int16_t)lrint(v * 32767.0);
        b[0] = (uint8_t)x;
        b[1] = (uint8_t)(x >> 8);
        if (fwrite(b, 1, 2, f) != 2)
            return -1;
    }
    return 0;
}

/* The 16-bit WAV of the processed audio, whole and renamed to where
 * the encoder will read it. -ENOMEM for a name that cannot be built. */
int wav_to_tmp(const char *out_path, CBAudio *audio, char **out_tmp)
{
    *out_tmp = cb_asprintf("%s.tmp-%ld", out_path, (long)gettid());
    if (!*out_tmp)
        return CB_ERROR(ENOMEM);
    FILE *f = fopen(*out_tmp, "wb");
    if (!f) {
        const int e = errno;
        free(*out_tmp);
        *out_tmp = nullptr;
        return CB_ERROR(e);
    }
    int ret = wav_write(f, audio->rate, audio->channels, audio->samples,
                        audio->nb_frames) < 0 ? CB_ERROR(ENOSPC) : 0;
    if (fclose(f) != 0 && ret >= 0)
        ret = CB_ERROR(ENOSPC);
    if (ret < 0) {
        unlink(*out_tmp);
        free(*out_tmp);
        *out_tmp = nullptr;
    }
    return ret;
}

/* MP3 and FLAC: the encoder over the 16-bit WAV (tmp), the source's
 * tags and cover from the original file, the result renamed into
 * out_path; the encoder's temp file is gone on every path. */
int encode_out(const char *tmp, const char *path, const char *out_path,
               int fmt, int rate)
{
    int err = 0;
    char *tmp_out = nullptr;
    FILE *f = nullptr;
    CBEncoded enc = {};
    tmp_out = cb_asprintf("%s.enc-%ld", out_path, (long)gettid());
    if (!tmp_out)
        return CB_ERROR(ENOMEM);
    f = fopen(tmp_out, "wb");
    if (!f) {
        err = CB_ERROR(errno);
        goto out;
    }
    CBEncodeOptions o;
    memset(&o, 0, sizeof o);
    o.format = fmt == FMT_MP3 ? CB_ENCODE_MP3 : CB_ENCODE_FLAC;
    /* The temp WAV's rate: the encoder keeps it, the source is not
     * resampled. */
    o.rate = rate;
    /* o->frames is left 0: the temp WAV is exactly the track, so the whole
     * source is the track (o->frames pads a shorter source with silence). */
    o.tags = true;
    o.tags_from = path;
    o.write = file_write;
    o.seek = file_seek;
    o.opaque = f;
    err = cb_encode(tmp, &o, &enc);
    if (err >= 0) {
        /* Flush it to the disk before the rename (a temp file that is
         * only in the page cache is not whole yet). */
        if (fflush(f) != 0)
            err = CB_ERROR(ENOSPC);
        if (err >= 0 && fsync(fileno(f)) != 0)
            err = CB_ERROR(ENOSPC);
        if (fclose(f) != 0 && err >= 0)
            err = CB_ERROR(ENOSPC);
        f = nullptr;
        if (err >= 0)
            err = rename(tmp_out, out_path) == 0 ? 0 : CB_ERROR(ENOSPC);
    }
    if (err < 0)
        unlink(tmp_out);
out:
    free(tmp_out);
    cb_flac_info_free(&enc.flac);
    return err;
}

} /* namespace */

extern "C" int cb_wildchild_process_file(const char *path, const char *out_path,
                                         const CBWildchildConfig *cfg,
                                         CBWildchildProcessReport *out_report)
{
    if (!path || !out_path || !out_report)
        return CB_ERROR(EINVAL);
    const int fmt = format_of(out_path);
    if (fmt < 0)
        return CB_ERROR(EINVAL);

    CBAudio audio;
    memset(&audio, 0, sizeof audio);
    const int ret = cb_decode(path, 0, 0, &audio);
    if (ret < 0)
        return ret;

    /* The encoder keeps the source's rate: 44.1 or 48 kHz for every
     * format, up to 96 kHz for FLAC and WAV (an MP3 has no higher). */
    if (audio.rate != CB_ENCODE_RATE && audio.rate != 48000 &&
        (fmt == FMT_MP3 || (audio.rate != 88200 && audio.rate != 96000))) {
        cb_audio_free(&audio);
        return CB_ERROR(ENOTSUP);
    }

    int err = 0;
    do {
        CBWildchildLoudness stats;
        err = cb_wildchild_loudness(&audio, cfg, &stats);
        if (err < 0)
            break;
        err = cb_wildchild_process(&audio, cfg, &stats, out_report);
        if (err < 0)
            break;

        char *tmp = nullptr;
        err = wav_to_tmp(out_path, &audio, &tmp);
        if (err < 0)
            break;

        if (fmt == FMT_WAV) {
            err = rename(tmp, out_path) == 0 ? 0 : CB_ERROR(ENOSPC);
            if (err < 0)
                unlink(tmp);
        } else {
            /* The encoder's source is done with on every path. */
            err = encode_out(tmp, path, out_path, fmt, audio.rate);
            unlink(tmp);
        }
        free(tmp);
    } while (0);

    cb_audio_free(&audio);
    return err;
}

extern "C" int cb_wildchild_stage(const char *path, const char *staging_path,
                                  const CBWildchildConfig *cfg,
                                  CBWildchildStage *out)
{
    if (!path || !staging_path || !out)
        return CB_ERROR(EINVAL);

    memset(out, 0, sizeof *out);
    struct stat st;
    if (stat(path, &st) < 0)
        return CB_ERROR(errno);
    out->src_size = st.st_size;
    out->src_mtime = (int64_t)st.st_mtime;

    /* The source as the players hear it (native rate and channels, more
     * than two mixed to stereo). */
    CBAudio audio;
    memset(&audio, 0, sizeof audio);
    const int ret = cb_decode(path, 0, 0, &audio);
    if (ret < 0)
        return ret;

    int err = 0;
    char *tmp = nullptr;
    do {
        /* The chain: measure the input (the de-clip's evidence and the
         * gain's ask), run it in place, and re-measure the result. */
        CBWildchildLoudness stats;
        memset(&stats, 0, sizeof stats);
        err = cb_wildchild_loudness(&audio, cfg, &stats);
        if (err < 0)
            break;
        CBWildchildProcessReport report;
        memset(&report, 0, sizeof report);
        err = cb_wildchild_process(&audio, cfg, &stats, &report);
        if (err < 0)
            break;

        /* The chain's 16-bit WAV at the source's rate (the caller's
         * encoder resamples to the player's timeline), whole and renamed
         * to staging_path (atomic, as the file's own): the temp lives
         * beside it, in staging_path's own directory - the export's
         * staging area. */
        err = wav_to_tmp(staging_path, &audio, &tmp);
        if (err < 0)
            break;

        err = rename(tmp, staging_path) == 0 ? 0 : CB_ERROR(ENOSPC);
        if (err < 0)
            unlink(tmp);
        out->in = stats;
        out->chain = report;
    } while (0);
    if (tmp)
        unlink(tmp);
    free(tmp);
    cb_audio_free(&audio);
    return err;
}
