/* Link stubs for turenproc NEEDED libs whose symbols it does
 * not actually import (verified nm -D 2026-12-11: turenproc's
 * only HAL import is hw_get_module). One source, built three
 * times with different -D/SONAME: libproperty.so,
 * libandroid_cutils.so, libtinyalsa.so.1. Symbols provided
 * cover the common entry points so any transitive reference
 * resolves; behavior is inert defaults, never fake success
 * for audio (pcm_* report not-ready). */
#include <stddef.h>
#include <string.h>
#include <stdlib.h>

/* ---- property (libproperty.so / cutils property_*) ---- */
int property_get(const char *key, char *value, const char *def)
{
    (void)key;
    if (!value) return -1;
    const char *v = def ? def : "";
    size_t n = strlen(v);
    memcpy(value, v, n + 1);
    return (int)n;
}
int property_set(const char *key, const char *value)
{ (void)key; (void)value; return 0; }
int property_get_bool(const char *key, int def)
{ (void)key; return def; }
int property_get_int32(const char *key, int def)
{ (void)key; return def; }
long long property_get_int64(const char *key, long long def)
{ (void)key; return def; }
void property_init(void) {}
int __system_property_get(const char *name, char *value)
{ return property_get(name, value, ""); }
int __system_property_set(const char *name, const char *value)
{ return property_set(name, value); }
void *__system_property_find(const char *name)
{ (void)name; return NULL; }
size_t strlcpy(char *dst, const char *src, size_t size)
{
    size_t n = strlen(src);
    if (size) {
        size_t c = n < size - 1 ? n : size - 1;
        memcpy(dst, src, c); dst[c] = 0;
    }
    return n;
}

/* ---- tinyalsa (libtinyalsa.so.1): inert, not-ready ---- */
void *pcm_open(unsigned card, unsigned device, unsigned flags,
               const void *config)
{ (void)card; (void)device; (void)flags; (void)config; return NULL; }
int pcm_is_ready(const void *pcm) { (void)pcm; return 0; }
const char *pcm_get_error(const void *pcm)
{ (void)pcm; return "tinyalsa stub: use HAL shim ALSA path"; }
int pcm_read(void *pcm, void *data, unsigned count)
{ (void)pcm; (void)data; (void)count; return -1; }
int pcm_write(void *pcm, const void *data, unsigned count)
{ (void)pcm; (void)data; (void)count; return -1; }
int pcm_close(void *pcm) { (void)pcm; return 0; }
unsigned pcm_format_to_bits(int format)
{ return format == 7 ? 32 : 16; } /* stock enum7 = 32-bit */
int pcm_prepare(void *pcm) { (void)pcm; return -1; }
int pcm_start(void *pcm) { (void)pcm; return -1; }
int pcm_stop(void *pcm) { (void)pcm; return 0; }
void *mixer_open(unsigned card) { (void)card; return NULL; }
void mixer_close(void *mixer) { (void)mixer; }
