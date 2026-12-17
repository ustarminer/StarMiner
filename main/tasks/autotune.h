#ifndef AUTOTUNE_H
#define AUTOTUNE_H

#include <stdbool.h>
#include <stdint.h>
#include <math.h>

typedef enum { AT_OFF, AT_ECO, AT_BALANCED, AT_PERFORMANCE } AtProfile;
typedef enum { AT_IDLE, AT_TESTING, AT_STABLE, AT_ROLLBACK, AT_HALTED } AtPhase;
typedef struct { uint16_t mhz, mv; } AtPoint;
typedef struct {
    AtProfile profile;
    AtPhase phase;
    AtPoint point, stable;
    bool has_stable;
    unsigned seconds, bad_samples;
    float sum_hash, sum_error, sum_watts, last_jth, best_jth, cap;
    AtPoint best;
    bool efficient, quiet;
    const char *reason;
} AtState;
typedef struct {
    float chip, vr, vin, core, current, power, rpm, hash, error, actual;
    bool fresh;
} AtSample;

#define AT_WINDOW 180
#define AT_SETTLE 60

static inline unsigned at_max_mhz(AtProfile p) {
    return p == AT_ECO ? 500 : p == AT_BALANCED ? 575 : 625;
}

static inline float at_power_limit(AtProfile p) {
    return p == AT_ECO ? 22 : p == AT_BALANCED ? 25 : 27;
}

static inline bool at_point_valid(AtPoint p) {
    return p.mhz >= 400 && p.mhz <= 625 && p.mv >= 1060 && p.mv <= 1150;
}

static inline void at_reset_window(AtState *s) {
    s->seconds = s->bad_samples = 0;
    s->sum_hash = s->sum_error = s->sum_watts = 0;
}

static inline void at_begin(AtState *s, AtProfile profile) {
    *s = (AtState){ .profile = profile, .phase = AT_TESTING,
        .point = { profile == AT_ECO ? 450 : 525, 1150 },
        .reason = "Testing baseline" };
}

static inline bool at_hard_fault(AtSample m) {
    return !isfinite(m.chip) || !isfinite(m.vr) || !isfinite(m.vin)
        || !isfinite(m.core) || !isfinite(m.current) || !isfinite(m.power)
        || m.chip <= 0 || m.vr <= 0 || m.chip >= 70 || m.vr >= 90
        || m.vin < 11000 || m.vin > 13000 || m.core < 950 || m.core > 1200
        || m.current <= 0 || m.current >= 22000 || m.power <= 5 || m.power >= 28;
}

static inline void at_halt(AtState *s, const char *reason) {
    s->phase = AT_HALTED;
    s->reason = reason;
}

static inline void at_fail(AtState *s, const char *reason) {
    if (!s->has_stable || s->phase == AT_ROLLBACK || s->phase == AT_STABLE) {
        at_halt(s, reason);
        return;
    }
    s->point = s->stable;
    s->phase = AT_ROLLBACK;
    s->reason = reason;
    at_reset_window(s);
}

/* One call per second, after the current point has been applied. */
static inline void at_sample(AtState *s, AtSample m) {
    if (s->phase != AT_TESTING && s->phase != AT_ROLLBACK && s->phase != AT_STABLE) return;
    if (at_hard_fault(m)) { at_halt(s, "Electrical or thermal safety limit"); return; }
    bool invalid = !m.fresh || !isfinite(m.hash) || !isfinite(m.error)
        || !isfinite(m.rpm) || !isfinite(m.actual) || fabsf(m.actual - s->point.mhz) > 5
        || fabsf(m.core - s->point.mv) > 80 || m.rpm < 300;
    float limit=at_power_limit(s->profile);
    if (s->cap>=18 && s->cap<limit) limit=s->cap;
    bool outside = m.chip > 65 || m.vr > 85 || m.power > limit;
    if ((outside && s->has_stable &&
         (s->stable.mv > s->point.mv || s->stable.mhz > s->point.mhz)) ||
        (invalid && s->seconds >= 10 && s->has_stable && s->stable.mv > s->point.mv)) {
        at_halt(s, "Cannot safely restore higher-power point");
        return;
    }
    if (outside || (s->seconds >= 10 && invalid)) {
        if (++s->bad_samples >= 5) {
            at_fail(s, outside ? "Profile thermal/power limit" : "Missing or invalid telemetry");
            return;
        }
    } else {
        s->bad_samples = 0;
    }
    if (++s->seconds <= AT_SETTLE) return;
    if (invalid || outside || m.hash < s->point.mhz * 2.04f * 0.90f || m.error > 0.5f || m.error < 0) {
        at_fail(s, "Hashrate or ASIC errors outside target");
        return;
    }
    s->sum_hash += m.hash;
    s->sum_error += m.error;
    s->sum_watts += m.power;
    if (s->seconds < AT_WINDOW) return;
    if (s->sum_hash / (AT_WINDOW - AT_SETTLE) < s->point.mhz * 2.04f * 0.95f ||
        s->sum_error / (AT_WINDOW - AT_SETTLE) > 0.1f) {
        at_fail(s, "Stability window failed");
        return;
    }
    s->last_jth = 1000.0f*s->sum_watts/s->sum_hash;
    if (!s->best_jth || s->last_jth < s->best_jth) {
        s->best_jth = s->last_jth;
        s->best = s->point;
    }
    s->stable = s->point;
    s->has_stable = true;
    if (s->phase == AT_ROLLBACK || s->phase == AT_STABLE) {
        s->phase = AT_STABLE;
        s->reason = "Stable";
        at_reset_window(s);
        s->seconds = AT_SETTLE;
        return;
    }
    if (s->point.mhz < (s->quiet ? 450 : at_max_mhz(s->profile))) {
        s->point.mhz += 25;
        s->reason = "Testing higher frequency";
    } else if (s->point.mv > 1060) {
        s->point.mv -= 10;
        s->reason = "Testing lower voltage";
    } else if (s->efficient && !s->quiet && s->best_jth>0 &&
               (s->best.mv!=s->point.mv || s->best.mhz!=s->point.mhz)) {
        s->point=s->best;
        s->phase=AT_ROLLBACK;
        s->reason="Best measured J/TH";
    } else {
        s->phase = AT_STABLE;
        s->reason = "Search complete";
    }
    at_reset_window(s);
}

#endif
