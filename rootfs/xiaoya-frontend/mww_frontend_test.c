/*
 * mww_frontend_test.c - desktop harness for mww_frontend.
 *
 *   gcc -O2 -Wall -Wextra -o mww_frontend_test \
 *       mww_frontend_test.c mww_frontend.c -lm
 *   ./mww_frontend_test [--chunk N] [--repeat N] in.wav out.f32
 *
 * Reads a 16 kHz mono int16 WAV (or raw int16 LE if the name ends
 * in .raw), feeds it through the frontend in --chunk-sample pieces
 * (default: whole file; use e.g. 1, 7, 160, 1024 to verify chunk
 * size does not change the output), writes feature frames as
 * little-endian float32, 40 per frame, row-major.  --repeat N
 * feeds the input N times through the same instance (state keeps
 * adapting) - handy for timing.  Frame count goes to stderr.
 * mww_frontend_eval.py drives this for the numeric comparison
 * against pymicro-features and the TFLite detection check.
 */
#include "mww_frontend.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FILE *out_fp;
static long frames_written;

static void on_frame(void *ctx, const float feat[MWW_FE_CHANNELS])
{
    (void)ctx;
    if (fwrite(feat, sizeof(float), MWW_FE_CHANNELS, out_fp)
            != MWW_FE_CHANNELS) {
        fprintf(stderr, "write failed\n");
        exit(1);
    }
    frames_written++;
}

static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd16(const unsigned char *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

/* Load PCM16 mono 16 kHz WAV or raw int16 LE.  Returns samples. */
static int16_t *load_input(const char *path, long *n_out)
{
    FILE *fp = fopen(path, "rb");
    long size, n;
    unsigned char *buf;
    int16_t *samples = NULL;

    if (!fp) { perror(path); exit(1); }
    fseek(fp, 0, SEEK_END);
    size = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    buf = malloc(size > 0 ? size : 1);
    if (!buf || fread(buf, 1, size, fp) != (size_t)size) {
        fprintf(stderr, "read failed: %s\n", path);
        exit(1);
    }
    fclose(fp);

    if (size >= 44 && memcmp(buf, "RIFF", 4) == 0
            && memcmp(buf + 8, "WAVE", 4) == 0) {
        long off = 12;
        int fmt_ok = 0;
        while (off + 8 <= size) {
            uint32_t chunk = rd32(buf + off + 4);
            if (memcmp(buf + off, "fmt ", 4) == 0 && chunk >= 16) {
                int format = rd16(buf + off + 8);
                int channels = rd16(buf + off + 10);
                long rate = (long)rd32(buf + off + 12);
                int bits = rd16(buf + off + 22);
                if (format != 1 || channels != 1 || rate != 16000
                        || bits != 16) {
                    fprintf(stderr,
                        "%s: need PCM16 mono 16kHz, got fmt=%d ch=%d "
                        "rate=%ld bits=%d\n",
                        path, format, channels, rate, bits);
                    exit(1);
                }
                fmt_ok = 1;
            } else if (memcmp(buf + off, "data", 4) == 0) {
                long bytes = chunk;
                if (off + 8 + bytes > size)
                    bytes = size - (off + 8);
                n = bytes / 2;
                samples = malloc(n * sizeof(int16_t));
                memcpy(samples, buf + off + 8, n * sizeof(int16_t));
                *n_out = n;
                free(buf);
                if (!fmt_ok)
                    fprintf(stderr, "%s: data before fmt, assuming "
                            "PCM16 mono 16kHz\n", path);
                return samples;
            }
            off += 8 + chunk + (chunk & 1);
        }
        fprintf(stderr, "%s: no data chunk\n", path);
        exit(1);
    }

    n = size / 2;
    samples = malloc(n * sizeof(int16_t));
    memcpy(samples, buf, n * sizeof(int16_t));
    *n_out = n;
    free(buf);
    return samples;
}

int main(int argc, char **argv)
{
    const char *in_path = NULL, *out_path = NULL;
    long chunk = 0, repeat = 1, n = 0, r, off;
    int16_t *samples;
    mww_frontend_t fe;
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--chunk") == 0 && i + 1 < argc)
            chunk = atol(argv[++i]);
        else if (strcmp(argv[i], "--repeat") == 0 && i + 1 < argc)
            repeat = atol(argv[++i]);
        else if (!in_path)
            in_path = argv[i];
        else if (!out_path)
            out_path = argv[i];
        else {
            fprintf(stderr, "usage: %s [--chunk N] [--repeat N] "
                    "in.wav out.f32\n", argv[0]);
            return 2;
        }
    }
    if (!in_path || !out_path) {
        fprintf(stderr, "usage: %s [--chunk N] [--repeat N] "
                "in.wav out.f32\n", argv[0]);
        return 2;
    }

    samples = load_input(in_path, &n);
    out_fp = fopen(out_path, "wb");
    if (!out_fp) { perror(out_path); return 1; }
    if (chunk <= 0 || chunk > n)
        chunk = n > 0 ? n : 1;

    mww_fe_init(&fe);
    for (r = 0; r < repeat; r++)
        for (off = 0; off < n; off += chunk) {
            long m = (off + chunk <= n) ? chunk : n - off;
            mww_fe_push(&fe, samples + off, (int)m, on_frame, NULL);
        }
    fclose(out_fp);
    fprintf(stderr, "%s: %ld samples x%ld -> %ld frames\n",
            in_path, n, repeat, frames_written);
    free(samples);
    return 0;
}
