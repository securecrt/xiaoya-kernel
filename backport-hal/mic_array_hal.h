/* mic_array HAL ABI, reverse-engineered from stock
 * libmic_array.default.so (2026-12-11):
 *  - HMI at .data: tag "TMWH"(0x4857544d), module_api_version=1,
 *    id/name="mic_array", author="jiaqi@rokid.com",
 *    methods -> { open = 0x118c }
 *  - open() allocates a 224-byte device, tag TMWH, version 0,
 *    module ptr at +8, close at +112, channels=8 at +120,
 *    rate=48000 at +124, bits at +128, frame_bytes=15360 at
 *    +132, pcm handle at +136, function table +144..+200,
 *    leftover count +208, frame buffer +216.
 * Function offsets in device (from open 0x11ec..0x1260):
 *  +112 close(0x105c)  +144 get_frame_size(0x0f64, ret +132)
 *  +152 start(0x10a8, pcm_open card0 dev3)  +160 stop(0x0f6c)
 *  +168 stub_fail(0x1134)  +176 stub_fail(0x1160)
 *  +184 read_frame(0x12bc)  +192 ret_-1(0x0f5c)
 *  +200 is_null(0x0f50)
 * read_frame(dev, buf, bytes): blocks until buf holds exactly
 * `bytes` bytes of 480x8 int32 frames (15360 B = 10 ms @48k),
 * returns 0 on success, -1 on error (stock HAL 0x12bc).
 */
#ifndef MIC_ARRAY_HAL_H
#define MIC_ARRAY_HAL_H
#include <stdint.h>
#include <stddef.h>

#define HW_MODULE_TAG 0x4857544du /* "TMWH" */
#define MIC_ARRAY_CHANNELS 8
#define MIC_ARRAY_RATE 48000
#define MIC_ARRAY_FRAME_SAMPLES 480
#define MIC_ARRAY_FRAME_BYTES \
    (MIC_ARRAY_FRAME_SAMPLES * MIC_ARRAY_CHANNELS * 4) /* 15360 */

struct hw_module_t;
struct hw_device_t;

typedef struct hw_module_methods_t {
    int (*open)(const struct hw_module_t *module, const char *id,
                struct hw_device_t **device);
} hw_module_methods_t;

typedef struct hw_module_t {
    uint32_t tag;                 /* +0  */
    uint16_t module_api_version;  /* +4  */
    uint16_t hal_api_version;     /* +6  */
    const char *id;               /* +8  */
    const char *name;             /* +16 */
    const char *author;           /* +24 */
    const hw_module_methods_t *methods; /* +32 */
    void *dso;                    /* +40 */
    uint32_t reserved[32 - 6];    /* pad to stock size */
} hw_module_t;

typedef struct hw_device_t {
    uint32_t tag;                 /* +0   */
    uint32_t version;             /* +4   */
    const hw_module_t *module;    /* +8   */
    uint32_t reserved[24];        /* +16..+111 */
    int (*close)(struct hw_device_t *dev); /* +112 */
} hw_device_t;

typedef struct mic_array_device_t {
    hw_device_t common;           /* 0..119 */
    int channels;                 /* +120 */
    int sample_rate;              /* +124 */
    int bits_per_sample;          /* +128 */
    int frame_bytes;              /* +132 */
    void *pcm;                    /* +136 stock pcm handle; shim state */
    int reserved0;                /* +144 slot is get_frame_size fn
                                     in stock; see union below */
} mic_array_device_t;

/* The stock device is a flat 224-byte struct; access the
 * function slots by offset to stay ABI-identical. */
#define DEV_SLOT(dev, off) \
    (*(void **)((char *)(dev) + (off)))
#define DEV_CLOSE_OFF        112
#define DEV_FRAME_SIZE_OFF   144
#define DEV_START_OFF        152
#define DEV_STOP_OFF         160
#define DEV_STUB1_OFF        168
#define DEV_STUB2_OFF        176
#define DEV_READ_FRAME_OFF   184
#define DEV_RET_NEG1_OFF     192
#define DEV_IS_NULL_OFF      200
#define DEV_LEFTOVER_OFF     208
#define DEV_BUFFER_OFF       216
#define DEV_SIZE             224

_Static_assert(offsetof(hw_device_t, close) == DEV_CLOSE_OFF,
               "close offset must match stock HAL");
_Static_assert(sizeof(hw_device_t) == 120, "hw_device_t size");

/* libandroid_hardware entry points turenproc imports. */
int hw_get_module(const char *id, const hw_module_t **module);
int hw_get_module_by_class(const char *class_id, const char *inst,
                           const hw_module_t **module);
#endif
