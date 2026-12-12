/* cont_runner: AEC continuous volume sweep capture, on-box.
 * One monotonic clock (CLOCK_MONOTONIC, ns) timestamps every event:
 * arecord spawn, aplay spawn, each volume ioctl (before/after).
 * Volume set via direct ALSA control ioctl (numid=1 AD82584F Master),
 * no amixer process overhead. Absolute-time step schedule.
 * Usage: cont_runner <silence|noise> <vol:dwell,vol:dwell,...>
 * Runs in /tmp/aecs, writes mic.wav ref.wav, log to stdout.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <errno.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <stdint.h>

struct ctl_id { uint32_t numid; int32_t iface; uint32_t device, subdevice;
                unsigned char name[44]; uint32_t index; };
struct ctl_value { struct ctl_id id; uint32_t indirect;
                   union { long integer[128]; unsigned char data[512]; } value;
                   unsigned char reserved[128]; };
#define ELEM_WRITE _IOWR('U', 0x13, struct ctl_value)
#define ELEM_READ  _IOWR('U', 0x12, struct ctl_value)

static int64_t now_ns(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}
static void sleep_until(int64_t t) {
    struct timespec ts = { t / 1000000000LL, t % 1000000000LL };
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
}
static int ctl_fd;
static int set_vol(int v, int64_t *t0, int64_t *t1) {
    struct ctl_value cv; memset(&cv, 0, sizeof cv);
    cv.id.numid = 1; cv.id.iface = 2; /* MIXER */
    cv.value.integer[0] = v;
    *t0 = now_ns();
    int rc = ioctl(ctl_fd, ELEM_WRITE, &cv);
    *t1 = now_ns();
    return rc;
}
static pid_t spawn(char *const argv[]) {
    pid_t p = fork();
    if (p == 0) { setpgid(0, 0); execvp(argv[0], argv); _exit(127); }
    return p;
}

int main(int argc, char **argv) {
    if (argc != 3) { fprintf(stderr, "usage: %s silence|noise vol:dwell,...\n", argv[0]); return 2; }
    const char *mode = argv[1];
    int vols[1024]; double dwells[1024]; int n = 0; double total_dwell = 0;
    char *save = NULL, *tok = strtok_r(argv[2], ",", &save);
    while (tok && n < 1024) {
        if (sscanf(tok, "%d:%lf", &vols[n], &dwells[n]) != 2) return 2;
        total_dwell += dwells[n]; n++;
        tok = strtok_r(NULL, ",", &save);
    }
    if (chdir("/tmp/aecs") != 0) { perror("chdir"); return 1; }
    ctl_fd = open("/dev/snd/controlC0", O_RDWR);
    if (ctl_fd < 0) { perror("controlC0"); return 1; }
    /* verify ioctl path: read current, write same back */
    struct ctl_value cv; memset(&cv, 0, sizeof cv);
    cv.id.numid = 1; cv.id.iface = 2;
    if (ioctl(ctl_fd, ELEM_READ, &cv) != 0) { perror("elem_read"); return 1; }
    printf("vol_initial %ld\n", cv.value.integer[0]); fflush(stdout);

    int dur = (int)(4 + total_dwell + 2);
    char durbuf[16]; snprintf(durbuf, sizeof durbuf, "%d", dur);
    printf("t_rec_spawn %lld\n", (long long)now_ns()); fflush(stdout);
    char *mic_argv[] = {"arecord","-q","-D","hw:0,3","-r","16000","-c","4",
        "-f","S32_LE","--period-size=2000","--buffer-size=8000","-d",durbuf,"mic.wav",NULL};
    char *ref_argv[] = {"arecord","-q","-D","hw:0,4","-r","48000","-c","2",
        "-f","S32_LE","--period-size=6000","--buffer-size=24000","-d",durbuf,"ref.wav",NULL};
    pid_t mp = spawn(mic_argv), rp = spawn(ref_argv);
    sleep_until(now_ns() + 3000000000LL);
    { int64_t ta,tb; set_vol(vols[0], &ta, &tb); } /* avoid previous-pass volume blast */
    printf("t_play_spawn %lld\n", (long long)now_ns()); fflush(stdout);
    char playcmd[256];
    snprintf(playcmd, sizeof playcmd,
        "(while :; do cat %s; done) | aplay -q -D hw:0,2 -f S16_LE -r 48000 -c 2 -t raw - 2>/dev/null",
        strcmp(mode, "silence") == 0 ? "/dev/zero" : "mat.raw");
    char *play_argv[] = {"sh", "-c", playcmd, NULL};
    pid_t ap = spawn(play_argv);
    int64_t t0 = now_ns() + 200000000LL; /* first step 0.2s after play spawn */
    double acc = 0;
    for (int i = 0; i < n; i++) {
        sleep_until(t0 + (int64_t)(acc * 1e9));
        int64_t ta, tb;
        int rc = set_vol(vols[i], &ta, &tb);
        printf("vol %d %lld %lld rc=%d\n", vols[i], (long long)ta, (long long)tb, rc);
        fflush(stdout);
        if (rc != 0) { perror("elem_write"); return 1; }
        acc += dwells[i];
    }
    sleep_until(t0 + (int64_t)(acc * 1e9));
    printf("t_end %lld\n", (long long)now_ns()); fflush(stdout);
    kill(-ap, SIGTERM); kill(ap, SIGTERM);
    int st; waitpid(mp, &st, 0); printf("mic_rc %d\n", WEXITSTATUS(st));
    waitpid(rp, &st, 0); printf("ref_rc %d\n", WEXITSTATUS(st));
    fflush(stdout);
    return 0;
}
