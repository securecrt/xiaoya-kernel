/* gain.c - see gain.h. One-shot 0.4 FS peak normalisation
 * at wake, frozen between wakes; no continuous AGC. */
#include "gain.h"
#include <math.h>

void gain_init(gain_t *g, double init_db)
{
    g->gain_db = init_db;
    g->gain_lin = pow(10.0, init_db / 20.0);
    g->wake_peak = 0;
    g->updates = 0;
}

static double gain_clamped_lin(double peak_fs)
{
    double want = GAIN_TARGET_FS / peak_fs;
    if (want < GAIN_MIN_LIN) want = GAIN_MIN_LIN;
    if (want > GAIN_MAX_LIN) want = GAIN_MAX_LIN;
    return want;
}

double gain_would_db(double peak_fs)
{
    if (!(peak_fs > 0.0)) return NAN;
    return 20.0 * log10(gain_clamped_lin(peak_fs));
}

double gain_wake_update(gain_t *g, double peak_fs)
{
    if (!(peak_fs > 0.0)) return 0.0;   /* also rejects NaN */
    double want = gain_clamped_lin(peak_fs);
    double old_db = g->gain_db;
    g->gain_lin = want;
    g->gain_db = 20.0 * log10(want);
    g->wake_peak = peak_fs;
    g->updates++;
    return g->gain_db - old_db;
}

static double gain_clamped_rms_lin(double active_rms_fs, double floor_fs)
{
    double want = GAIN_TARGET_RMS_FS / active_rms_fs;
    if (floor_fs > 0.0) {
        double max_by_floor = GAIN_MAX_FLOOR_FS / floor_fs;
        if (want > max_by_floor) want = max_by_floor;
    }
    if (want < GAIN_MIN_LIN) want = GAIN_MIN_LIN;
    if (want > GAIN_MAX_LIN) want = GAIN_MAX_LIN;
    return want;
}

double gain_would_rms_db(double active_rms_fs, double floor_fs)
{
    if (!(active_rms_fs > 0.0)) return NAN;
    return 20.0 * log10(gain_clamped_rms_lin(active_rms_fs, floor_fs));
}

double gain_wake_update_rms(gain_t *g, double active_rms_fs,
                            double floor_fs)
{
    if (!(active_rms_fs > 0.0)) return 0.0;
    double want = gain_clamped_rms_lin(active_rms_fs, floor_fs);
    double old_db = g->gain_db;
    g->gain_lin = want;
    g->gain_db = 20.0 * log10(want);
    g->wake_peak = active_rms_fs;
    g->updates++;
    return g->gain_db - old_db;
}

double gain_manual_update(gain_t *g, double peak_fs,
                          double floor_db, double margin_db)
{
    if (g->updates > 0) return 0.0;  /* wake already set it */
    if (!(peak_fs > 0.0)) return 0.0;
    double peak_bf_db = 20.0 * log10(peak_fs) + g->gain_db;
    if (!(peak_bf_db > floor_db + margin_db)) return 0.0;
    double want = gain_clamped_lin(peak_fs);
    double floor_fs = pow(10.0, (floor_db - g->gain_db) / 20.0);
    if (floor_fs > 0.0) {
        double max_by_floor = GAIN_MAX_FLOOR_FS / floor_fs;
        if (want > max_by_floor) want = max_by_floor;
    }
    if (want < GAIN_MIN_LIN) want = GAIN_MIN_LIN;
    if (want > GAIN_MAX_LIN) want = GAIN_MAX_LIN;
    double old_db = g->gain_db;
    g->gain_lin = want;
    g->gain_db = 20.0 * log10(want);
    g->wake_peak = peak_fs;
    g->updates++;
    return g->gain_db - old_db;
}
