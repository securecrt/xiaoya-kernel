/* ipc.h - xiaoya-ai IPC socket (WAKE-IPC-AEC.md section 3).
 *
 * This daemon is the audio front-end owner (turenproc's
 * role): xiaoya-ai connects to a Unix stream socket and
 * receives WAKE events + continuous processed audio (40 ms
 * s16le 16 kHz mono, frozen wake gain + soft knee), and
 * sends mode control back. While a client is connected the daemon does
 * not beep or write the LED ring (ai owns both); standalone
 * it keeps the demo behaviour. Socket writes never block
 * capture: bounded out-queue, audio frames drop (counted)
 * before control frames ever do.
 *
 * IPC touches no DSP state: the sherpa-confirm control is
 * routed through a callback into wake.c, and telemetry is
 * handed in as a plain status struct. */
#ifndef IPC_H
#define IPC_H

#include <stddef.h>
#include <stdint.h>
#include "fe_common.h"

enum { IPC_MODE_IDLE, IPC_MODE_SESSION, IPC_MODE_MUTED, IPC_MODE_MUSIC, IPC_MODE_SLEEP };

#define IPC_OUT_CAP (256 * 1024)

typedef struct ipc ipc_t;
/* Returns resulting enabled state; *ok set like wake.c. */
typedef int (*ipc_sherpa_cb)(void *ctx, int want, int *ok);

struct ipc {
    int listen_fd, client_fd;
    int mode;
    int kill_segment;
    double suppress_until; /* fe_now_mono() based */
    uint32_t seq;
    long dropped;
    int16_t agg[FRAME * 2];
    int agg_n;
    uint8_t out[IPC_OUT_CAP];
    size_t out_head, out_len; /* ring: head=read pos */
    size_t out_frame_rem;     /* unsent bytes left in head frame (0 = boundary) */
    uint8_t in[8192];
    size_t in_len;
    ipc_sherpa_cb sherpa_cb;
    void *sherpa_ctx;
    ipc_sherpa_cb record_cb;   /* wake auto-record switch */
    void *record_ctx;
    int volume_raw;            /* AD82584F Master raw volume (0..255, 0.5 dB/step; 220=0dB ref) */
    int aec_engine;            /* 0 = speex (default), 1 = webrtc (1-ch post-beam AEC3 in session) */
};

/* 1 Hz pipeline telemetry for the admin UI debug panel: the
 * whole own-framework chain in one snapshot. */
struct ipc_status {
    int in_speech;
    /* floor/thr/rms are on the normalised BfOut scale
     * (post frozen wake gain); raw/ref are pre-gain. */
    double floor_db, thr_db, rms_db, raw_db, ref_db;
    double gain_db;           /* frozen wake gain */
    const char *aec;          /* "engaged" | "bypass" | "off" */
    double erle_win_db, erle_cum_db;
    float mww_prob, mww_avg;  /* max over lanes */
    int mww_lanes;            /* ready parallel mww lanes */
    int mww_trigger_lane;     /* last triggering lane, -1 */
    float mww_probs[8];       /* per-lane last probability */
    long mww_triggers, mww_rejects;
    int sherpa_confirm;
    long frames, wakes, segments, xruns;
};

void ipc_init(ipc_t *ipc, ipc_sherpa_cb sherpa_cb,
              void *sherpa_ctx);
void ipc_set_record_cb(ipc_t *ipc, ipc_sherpa_cb cb, void *ctx);
int ipc_listen(ipc_t *ipc, const char *path);
int ipc_connected(const ipc_t *ipc);
const char *ipc_mode_name(int mode);
/* Accept/read/flush, all non-blocking; called every loop pass. */
void ipc_service(ipc_t *ipc, const char *aec_state);
void ipc_send_wake(ipc_t *ipc, const char *keyword, double gain_db);
void ipc_send_status(ipc_t *ipc, const struct ipc_status *st);
/* One 20 ms cleaned mono frame in at the frozen wake gain;
 * every second frame becomes a 40 ms AUDIO message. */
void ipc_audio_frame(ipc_t *ipc, const float *mono, double gain_lin);
void ipc_flush(ipc_t *ipc);
void ipc_close_client(ipc_t *ipc, const char *why);
void ipc_shutdown(ipc_t *ipc, const char *path);

#endif
