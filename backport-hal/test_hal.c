/* Offline ABI test: hw_get_module -> open -> read_frame in
 * synth mode. Verifies stock offsets, frame size, channel
 * interleave (mic0-3, 0, 0, refL, refR). */
#include "mic_array_hal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int (*read_frame_fn)(void *, void *, int);
typedef int (*simple_fn)(void *);

int main(void)
{
    setenv("XIAOYA_HAL_SYNTH", "1", 1);
    const hw_module_t *mod = NULL;
    if (hw_get_module("mic_array", &mod) != 0 || !mod) {
        puts("FAIL hw_get_module"); return 1;
    }
    if (mod->tag != HW_MODULE_TAG || strcmp(mod->id, "mic_array")) {
        puts("FAIL module header"); return 1;
    }
    hw_device_t *dev = NULL;
    if (mod->methods->open(mod, "mic_array", &dev) != 0 || !dev) {
        puts("FAIL open"); return 1;
    }
    char *d = (char *)dev;
    if (*(int *)(d + 120) != 8 || *(int *)(d + 124) != 48000 ||
        *(int *)(d + 132) != MIC_ARRAY_FRAME_BYTES) {
        puts("FAIL device fields"); return 1;
    }
    simple_fn get_size = DEV_SLOT(d, DEV_FRAME_SIZE_OFF);
    if (get_size(dev) != MIC_ARRAY_FRAME_BYTES) {
        puts("FAIL get_frame_size"); return 1;
    }
    static int32_t buf[MIC_ARRAY_FRAME_SAMPLES * MIC_ARRAY_CHANNELS * 2];
    read_frame_fn read_frame = DEV_SLOT(d, DEV_READ_FRAME_OFF);
    int frames = read_frame(dev, buf, (int)sizeof(buf));
    if (frames != 2) { printf("FAIL frames=%d\n", frames); return 1; }
    for (int i = 0; i < MIC_ARRAY_FRAME_SAMPLES * 2; i++) {
        int32_t *o = buf + i * MIC_ARRAY_CHANNELS;
        if (o[4] != 0 || o[5] != 0) { puts("FAIL ch4/5 not zero"); return 1; }
        if (o[0] + 1 != o[1] || o[1] + 1 != o[2] || o[2] + 1 != o[3]) {
            puts("FAIL mic interleave"); return 1;
        }
        if (o[6] != 600000 + (i % MIC_ARRAY_FRAME_SAMPLES) ||
            o[7] != 700000 + (i % MIC_ARRAY_FRAME_SAMPLES)) {
            puts("FAIL ref interleave"); return 1;
        }
    }
    simple_fn close_fn = DEV_SLOT(d, DEV_CLOSE_OFF);
    if (close_fn(dev) != 0) { puts("FAIL close"); return 1; }
    printf("PASS hal shim ABI: frame=%dB ch=8 rate=48000 "
           "interleave mic0-3,0,0,refL,refR\n",
           MIC_ARRAY_FRAME_BYTES);
    return 0;
}
