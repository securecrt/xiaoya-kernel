/* ipc.c - see ipc.h. Protocol/framing verbatim from
 * xiaoya-frontend.c; globals became ipc_t fields and the sherpa
 * control routes through a callback into wake.c. */
#define _GNU_SOURCE
#include "ipc.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

void ipc_init(ipc_t *ipc, ipc_sherpa_cb sherpa_cb,
              void *sherpa_ctx)
{
    memset(ipc, 0, sizeof *ipc);
    ipc->listen_fd = -1;
    ipc->client_fd = -1;
    ipc->mode = IPC_MODE_IDLE;
    ipc->volume_raw = 220;
    ipc->aec_engine = 0;
    ipc->sherpa_cb = sherpa_cb;
    ipc->sherpa_ctx = sherpa_ctx;
}

void ipc_shutdown(ipc_t *ipc, const char *path)
{
    ipc_close_client(ipc, "shutdown");
    if (ipc->listen_fd >= 0) { close(ipc->listen_fd); unlink(path); }
}

#define IPC_MAGIC 0x5841
enum { IPC_HELLO = 1, IPC_WAKE = 2, IPC_AUDIO = 3, IPC_STATUS = 4,
       IPC_CONTROL = 5, IPC_ACK = 6 };
static const char *ipc_mode_names[] = { "idle", "session", "muted", "music", "sleep" };

const char *ipc_mode_name(int mode) { return ipc_mode_names[mode]; }


int ipc_connected(const ipc_t *ipc) { return ipc->client_fd >= 0; }

void ipc_close_client(ipc_t *ipc, const char *why)
{
    if (ipc->client_fd >= 0) {
        fe_log("IPC_CLIENT_DISCONNECTED %s dropped=%ld", why, ipc->dropped);
        close(ipc->client_fd);
        ipc->client_fd = -1;
    }
    ipc->out_head = ipc->out_len = ipc->out_frame_rem = 0;
    ipc->in_len = 0;
    ipc->agg_n = 0;
    ipc->mode = IPC_MODE_IDLE;
}

static int ipc_enqueue(ipc_t *ipc, int type, const void *payload, uint16_t len)
{
    if (!ipc_connected(ipc)) return -1;
    size_t total = 16 + len;
    if (ipc->out_len + total > IPC_OUT_CAP) {
        if (type == IPC_AUDIO) { ipc->dropped++; return -1; }
        /* control/wake must get through: shed queued frames after
         * any in-flight partial frame so binary framing stays intact. */
        if (ipc->out_frame_rem > 0) {
            ipc->out_len = ipc->out_frame_rem;
            if (ipc->out_len + total > IPC_OUT_CAP) {
                ipc_close_client(ipc, "out overflow");
                return -1;
            }
        } else {
            ipc->out_head = ipc->out_len = 0;
        }
    }
    uint8_t hdr[16];
    uint16_t magic = IPC_MAGIC;
    memcpy(hdr, &magic, 2);
    hdr[2] = 1; hdr[3] = (uint8_t)type;
    memcpy(hdr + 4, &len, 2);
    memset(hdr + 6, 0, 2);
    uint32_t seq = (type == IPC_AUDIO) ? ipc->seq : 0;
    memcpy(hdr + 8, &seq, 4);
    uint32_t t_ms = (uint32_t)((fe_elapsed()) * 1000.0);
    memcpy(hdr + 12, &t_ms, 4);
    const uint8_t *parts[2] = { hdr, (const uint8_t *)payload };
    size_t part_len[2] = { 16, len };
    for (int p = 0; p < 2; p++) {
        for (size_t i = 0; i < part_len[p]; i++) {
            ipc->out[(ipc->out_head + ipc->out_len) % IPC_OUT_CAP] = parts[p][i];
            ipc->out_len++;
        }
    }
    return 0;
}

void ipc_flush(ipc_t *ipc)
{
    while (ipc_connected(ipc) && ipc->out_len > 0) {
        size_t chunk = IPC_OUT_CAP - ipc->out_head;
        if (chunk > ipc->out_len) chunk = ipc->out_len;
        ssize_t w = write(ipc->client_fd, ipc->out + ipc->out_head, chunk);
        if (w > 0) {
            size_t left = (size_t)w;
            while (left > 0) {
                if (ipc->out_frame_rem == 0) {
                    /* At a frame boundary: read 16-bit LE payload len. */
                    uint16_t flen = (uint16_t)ipc->out[(ipc->out_head + 4) % IPC_OUT_CAP] |
                                    ((uint16_t)ipc->out[(ipc->out_head + 5) % IPC_OUT_CAP] << 8);
                    ipc->out_frame_rem = 16u + (size_t)flen;
                    if (ipc->out_frame_rem > ipc->out_len)
                        ipc->out_frame_rem = ipc->out_len;
                }
                size_t step = left < ipc->out_frame_rem ? left : ipc->out_frame_rem;
                ipc->out_head = (ipc->out_head + step) % IPC_OUT_CAP;
                ipc->out_len -= step;
                ipc->out_frame_rem -= step;
                left -= step;
            }
        } else if (w < 0 && (errno == EAGAIN || errno == EINTR)) {
            return;
        } else {
            ipc_close_client(ipc, "write error");
            return;
        }
    }
}

static void ipc_send_hello(ipc_t *ipc, const char *aec_state)
{
    char buf[320];
    int n = snprintf(buf, sizeof buf,
        "{\"role\":\"wake\",\"version\":1,\"rate\":16000,\"channels\":1,"
        "\"format\":\"s16le\",\"frame_ms\":40,"
        "\"keywords\":[\"小雅小雅\"],"
        "\"engine\":\"microWakeWord\",\"aec\":\"%s\"}", aec_state);
    ipc_enqueue(ipc, IPC_HELLO, buf, (uint16_t)n);
}

void ipc_send_wake(ipc_t *ipc, const char *keyword, double gain)
{
    char buf[256];
    int n = snprintf(buf, sizeof buf,
        "{\"keyword\":\"%s\",\"gain_db\":%.1f,\"detect_t_ms\":%u}",
        keyword, gain, (unsigned)((fe_elapsed()) * 1000.0));
    ipc_enqueue(ipc, IPC_WAKE, buf, (uint16_t)n);
    ipc_flush(ipc);
}

void ipc_send_status(ipc_t *ipc, const struct ipc_status *st)
{
    char buf[1024];
    int n = snprintf(buf, sizeof buf,
        "{\"vad\":\"%s\",\"floor_db\":%.1f,\"thr_db\":%.1f,"
        "\"rms_db\":%.1f,\"raw_db\":%.1f,\"ref_db\":%.1f,"
        "\"gain_db\":%.1f,"
        "\"aec\":\"%s\",\"erle_win_db\":%.1f,\"erle_cum_db\":%.1f,"
        "\"mww_prob\":%.3f,\"mww_avg\":%.3f,\"mww_lanes\":%d,"
        "\"mww_trigger_lane\":%d,"
        "\"mww_probs\":[%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f],"
        "\"mww_triggers\":%ld,"
        "\"mww_rejects\":%ld,\"sherpa_confirm\":%s,"
        "\"frames\":%ld,\"wakes\":%ld,"
        "\"segments\":%ld,\"xruns\":%ld,\"dropped\":%ld,"
        "\"mode\":\"%s\"}",
        st->in_speech ? "speech" : "idle", st->floor_db, st->thr_db,
        st->rms_db, st->raw_db, st->ref_db, st->gain_db, st->aec,
        st->erle_win_db, st->erle_cum_db,
        st->mww_prob, st->mww_avg, st->mww_lanes,
        st->mww_trigger_lane,
        st->mww_probs[0], st->mww_probs[1], st->mww_probs[2],
        st->mww_probs[3], st->mww_probs[4], st->mww_probs[5],
        st->mww_probs[6], st->mww_probs[7], st->mww_triggers,
        st->mww_rejects, st->sherpa_confirm ? "true" : "false",
        st->frames, st->wakes, st->segments, st->xruns,
        ipc->dropped, ipc_mode_names[ipc->mode]);
    ipc_enqueue(ipc, IPC_STATUS, buf, (uint16_t)n);
}

/* One 20 ms cleaned mono frame in; every second frame becomes a
 * 40 ms AUDIO message. gain_lin is the frozen wake
 * normalisation (gain.h): wake-phrase peak at 0.4 FS, speech
 * RMS ~3000 s16 whatever the distance, which is the fixed
 * scale the ai idle activity threshold sits on. Soft knee
 * above 24000 (tanh asymptote 32767: no hard clip at any
 * pre-normalisation level). Muted sends silence so seq and
 * cadence stay
 * continuous. */
void ipc_audio_frame(ipc_t *ipc, const float *mono, double gain_lin)
{
    if (!ipc_connected(ipc)) { ipc->agg_n = 0; return; }
    double gain = gain_lin * 32768.0;
    for (int i = 0; i < FRAME; i++) {
        double v = (ipc->mode == IPC_MODE_MUTED) ? 0 : mono[i] * gain;
        v = soft_knee(v, 24000.0, 32767.0);
        ipc->agg[ipc->agg_n++] = (int16_t)clampd(v, -32768, 32767);
    }
    if (ipc->agg_n >= FRAME * 2) {
        ipc->seq++;
        ipc_enqueue(ipc, IPC_AUDIO, ipc->agg, FRAME * 2 * 2);
        ipc->agg_n = 0;
    }
}

static void ipc_handle_control(ipc_t *ipc, const uint8_t *payload, uint16_t len)
{
    char buf[512];
    if (len >= sizeof buf) len = sizeof buf - 1;
    memcpy(buf, payload, len);
    buf[len] = 0;
    if (strstr(buf, "\"set_mode\"")) {
        int mode = -1;
        for (int m = 0; m < 5; m++) {
            char pat[32];
            snprintf(pat, sizeof pat, "\"mode\":\"%s\"", ipc_mode_names[m]);
            if (strstr(buf, pat)) { mode = m; break; }
        }
        if (mode >= 0) {
            ipc->mode = mode;
            if (mode == IPC_MODE_SESSION || mode == IPC_MODE_MUTED ||
                mode == IPC_MODE_SLEEP)
                ipc->kill_segment = 1;
            fe_log("IPC_MODE %s", ipc_mode_names[mode]);
            char ack[128];
            int n = snprintf(ack, sizeof ack,
                "{\"cmd\":\"set_mode\",\"mode\":\"%s\",\"ok\":true}",
                ipc_mode_names[mode]);
            ipc_enqueue(ipc, IPC_ACK, ack, (uint16_t)n);
        }
    } else if (strstr(buf, "\"set_volume\"")) {
        const char *p = strstr(buf, "\"raw\":");
        if (p) {
            int raw = atoi(p + 6);
            if (raw < 0) raw = 0;
            if (raw > 255) raw = 255;
            ipc->volume_raw = raw;
            fe_log("IPC_VOLUME raw=%d rel_db=%.1f", raw, (raw - 220) * 0.5);
            char ack[96];
            int n = snprintf(ack, sizeof ack,
                "{\"cmd\":\"set_volume\",\"raw\":%d,\"ok\":true}", raw);
            ipc_enqueue(ipc, IPC_ACK, ack, (uint16_t)n);
        }
    } else if (strstr(buf, "\"set_aec_engine\"")) {
        int want = strstr(buf, "\"engine\":\"webrtc\"") != NULL ? 1 : 0;
        ipc->aec_engine = want;
        const char *ename = want ? "webrtc" : "speex";
        fe_log("IPC_AEC_ENGINE %s", ename);
        char ack[96];
        int n = snprintf(ack, sizeof ack,
            "{\"cmd\":\"set_aec_engine\",\"engine\":\"%s\",\"ok\":true}", ename);
        ipc_enqueue(ipc, IPC_ACK, ack, (uint16_t)n);
    } else if (strstr(buf, "\"set_sherpa_confirm\"")) {
        int want = strstr(buf, "\"enabled\":true") != NULL;
        int ok = 1;
        int enabled = ipc->sherpa_cb
            ? ipc->sherpa_cb(ipc->sherpa_ctx, want, &ok) : 0;
        char ack[128];
        int n = snprintf(ack, sizeof ack,
            "{\"cmd\":\"set_sherpa_confirm\",\"enabled\":%s,\"ok\":%s}",
            enabled ? "true" : "false", ok ? "true" : "false");
        ipc_enqueue(ipc, IPC_ACK, ack, (uint16_t)n);
        ipc_flush(ipc);
    } else if (strstr(buf, "\"set_wake_record\"")) {
        int want = strstr(buf, "\"enabled\":true") != NULL;
        int ok = 1;
        int enabled = ipc->record_cb
            ? ipc->record_cb(ipc->record_ctx, want, &ok) : 0;
        char ack[128];
        int n = snprintf(ack, sizeof ack,
            "{\"cmd\":\"set_wake_record\",\"enabled\":%s,\"ok\":%s}",
            enabled ? "true" : "false", ok ? "true" : "false");
        ipc_enqueue(ipc, IPC_ACK, ack, (uint16_t)n);
        ipc_flush(ipc);
    } else if (strstr(buf, "\"suppress_ms\"")) {
        const char *v = strstr(buf, "\"value\":");
        if (v) ipc->suppress_until = fe_now_mono() + atoi(v + 8) / 1000.0;
    } else if (strstr(buf, "\"ping\"")) {
        ipc_enqueue(ipc, IPC_ACK, "{\"cmd\":\"ping\",\"ok\":true}", 24);
    }
    ipc_flush(ipc);
}

/* Accept/read/flush, all non-blocking; called every loop pass. */
void ipc_service(ipc_t *ipc, const char *aec_state)
{
    if (ipc->listen_fd >= 0) {
        int fd = accept4(ipc->listen_fd, NULL, NULL,
                         SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd >= 0) {
            if (ipc_connected(ipc)) ipc_close_client(ipc, "replaced");
            ipc->client_fd = fd;
            ipc->mode = IPC_MODE_IDLE;
            fe_log("IPC_CLIENT_CONNECTED");
            ipc_send_hello(ipc, aec_state);
            ipc_flush(ipc);
        }
    }
    if (!ipc_connected(ipc)) return;
    for (;;) {
        if (ipc->in_len >= sizeof ipc->in) { ipc_close_client(ipc, "input overflow"); return; }
        ssize_t r = read(ipc->client_fd, ipc->in + ipc->in_len,
                         sizeof ipc->in - ipc->in_len);
        if (r > 0) {
            ipc->in_len += (size_t)r;
        } else if (r == 0) {
            ipc_close_client(ipc, "eof");
            return;
        } else {
            if (errno != EAGAIN && errno != EINTR)
                ipc_close_client(ipc, "read error");
            break;
        }
        while (ipc->in_len >= 16) {
            uint16_t magic, len;
            memcpy(&magic, ipc->in, 2);
            memcpy(&len, ipc->in + 4, 2);
            if (magic != IPC_MAGIC || len > 4096) {
                ipc_close_client(ipc, "bad frame");
                return;
            }
            if (ipc->in_len < 16u + len) break;
            int type = ipc->in[3];
            if (type == IPC_CONTROL) {
                ipc_handle_control(ipc, ipc->in + 16, len);
                /* ipc_handle_control flushes and may close the client
                 * (resetting in_len to 0); bail before memmove to avoid
                 * size_t underflow. */
                if (!ipc_connected(ipc)) return;
            }
            /* HELLO and anything else: no action needed */
            memmove(ipc->in, ipc->in + 16 + len, ipc->in_len - 16 - len);
            ipc->in_len -= 16 + len;
        }
        if (r < 4096) break;
    }
    ipc_flush(ipc);
}

void ipc_set_record_cb(ipc_t *ipc, ipc_sherpa_cb cb, void *ctx)
{
    ipc->record_cb = cb; ipc->record_ctx = ctx;
}

int ipc_listen(ipc_t *ipc, const char *path)
{
    if (!path || !strcmp(path, "none")) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) { perror("ipc socket"); return -1; }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path);
    unlink(path);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0 ||
        listen(fd, 2) < 0) {
        perror("ipc bind/listen");
        close(fd);
        return -1;
    }
    fe_log("IPC_LISTENING %s", path);
    ipc->listen_fd = fd;
    return fd;
}
