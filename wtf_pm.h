/*
 * wtf_pm.h - Physical modeling and resonant ensemble module for wtf.c
 *
 * Waveguide and modal synthesis with no external dependencies (libc + libm).
 * Each instrument family keeps its own SplitMix64 PRNG stream so blend settings
 * do not perturb the composition engine's RNG.
 *
 * Voices: guitar, woodwind (flute/clarinet), brass (horn/trumpet),
 * bass guitar, percussion (membrane/plate), sitar, harp, dulcimer, kalimba, and
 * a dual-bank crossfaded sympathetic string bank.
 *
 * Compile wtf.c with -DWTF_NO_PM to omit this module.
 * License: WTFPL (cyberspace7)
 */

#ifndef WTF_PM_H
#define WTF_PM_H

#ifndef WTF_NO_PM

#include <math.h>
#include <stdint.h>
#include <string.h>

#ifndef PM_SR
#define PM_SR 44100.0
#endif

#ifndef PM_TAU
#define PM_TAU (2.0 * 3.14159265358979323846)
#endif

#ifndef PM_PI
#define PM_PI 3.14159265358979323846
#endif

#define PM_NUM_GUITAR   10
#define PM_NUM_SITAR    4
#define PM_NUM_HARP     8
#define PM_NUM_DULC     4
#define PM_NUM_KAL      6
#define PM_SYMP_STRINGS 12
#define PM_GTR_MAX      1024
#define PM_HARP_MAX     1280
#define PM_SITAR_MAX    1024
#define PM_DULC_MAX     1024
#define PM_BASS_MAX     2048
#define PM_WIND_MAX     1024
#define PM_BRASS_MAX    1024
#define PM_BODY_MODES   4
#define PM_MEMB_MODES   5
#define PM_METAL_MODES  6

/* ---------- independent deterministic PRNG ---------- */

typedef struct {
    uint64_t s;
} PmRng;

static uint64_t pm_rng_u64(PmRng *r) {
    uint64_t z = (r->s += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

static double pm_rng_uni(PmRng *r) {
    return (double)(pm_rng_u64(r) >> 11) * (1.0 / 9007199254740992.0);
}

static double pm_rng_sym(PmRng *r) {
    return pm_rng_uni(r) * 2.0 - 1.0;
}

static uint64_t pm_hash_seed(uint64_t seed, uint64_t salt) {
    uint64_t z = seed ^ salt;
    z += 0x9e3779b97f4a7c15ULL;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    z = z ^ (z >> 31);
    return z ? z : 0x5a5a5a5a12345678ULL;
}

static double pm_clamp(double x, double lo, double hi) {
    return x < lo ? lo : (x > hi ? hi : x);
}

/* Soft safety guard against denormals / NaN in feedback loops */
static double pm_san(double x) {
    if (!(x > -16.0 && x < 16.0)) return 0.0;
    return (fabs(x) < 1e-18) ? 0.0 : x;
}

/* ---------- shared DSP building blocks ---------- */

typedef struct {
    double b0, b1, b2, a1, a2;
    double z1, z2;
} PmBiquad;

static void pm_bq_set_bp(PmBiquad *q, double freq, double q_val, double gain) {
    double f = pm_clamp(freq, 20.0, PM_SR * 0.44);
    double w0 = PM_TAU * f / PM_SR;
    double cw = cos(w0), sw = sin(w0);
    double alpha = sw / (2.0 * pm_clamp(q_val, 0.25, 80.0));
    double a0 = 1.0 + alpha;
    q->b0 = (alpha * gain) / a0;
    q->b1 = 0.0;
    q->b2 = (-alpha * gain) / a0;
    q->a1 = (-2.0 * cw) / a0;
    q->a2 = (1.0 - alpha) / a0;
}

static void pm_bq_set_lp(PmBiquad *q, double freq, double q_val) {
    double f = pm_clamp(freq, 25.0, PM_SR * 0.44);
    double w0 = PM_TAU * f / PM_SR;
    double cw = cos(w0), sw = sin(w0);
    double alpha = sw / (2.0 * pm_clamp(q_val, 0.3, 12.0));
    double a0 = 1.0 + alpha;
    q->b0 = (0.5 * (1.0 - cw)) / a0;
    q->b1 = (1.0 - cw) / a0;
    q->b2 = q->b0;
    q->a1 = (-2.0 * cw) / a0;
    q->a2 = (1.0 - alpha) / a0;
}

static void pm_bq_set_hp(PmBiquad *q, double freq, double q_val) {
    double f = pm_clamp(freq, 20.0, PM_SR * 0.42);
    double w0 = PM_TAU * f / PM_SR;
    double cw = cos(w0), sw = sin(w0);
    double alpha = sw / (2.0 * pm_clamp(q_val, 0.3, 8.0));
    double a0 = 1.0 + alpha;
    q->b0 = (0.5 * (1.0 + cw)) / a0;
    q->b1 = -(1.0 + cw) / a0;
    q->b2 = q->b0;
    q->a1 = (-2.0 * cw) / a0;
    q->a2 = (1.0 - alpha) / a0;
}

static double pm_bq_tick(PmBiquad *q, double x) {
    double y = q->b0 * x + q->z1;
    q->z1 = q->b1 * x - q->a1 * y + q->z2;
    q->z2 = q->b2 * x - q->a2 * y;
    return pm_san(y);
}

typedef struct {
    double x1, y1, r;
} PmDcBlock;

static void pm_dc_init(PmDcBlock *d, double r) {
    d->x1 = 0.0;
    d->y1 = 0.0;
    d->r = r;
}

static double pm_dc_tick(PmDcBlock *d, double x) {
    double y = x - d->x1 + d->r * d->y1;
    d->x1 = x;
    d->y1 = pm_san(y);
    return d->y1;
}

typedef struct {
    double a;
    double x1, y1;
} PmAllpass;

static double pm_ap_tick(PmAllpass *ap, double x) {
    double y = ap->a * x + ap->x1 - ap->a * ap->y1;
    ap->x1 = x;
    ap->y1 = pm_san(y);
    return ap->y1;
}

/* Linear-interpolated tap read for pickup / comb taps (no feedback coloration) */
static double pm_buf_tap(const float *buf, int size, int w, double delay) {
    double d = pm_clamp(delay, 1.0, (double)(size - 2));
    int i0 = (int)d;
    double frac = d - (double)i0;
    int idx0 = w - i0;
    while (idx0 < 0) idx0 += size;
    int idx1 = idx0 - 1;
    if (idx1 < 0) idx1 += size;
    return (double)buf[idx0] * (1.0 - frac) + (double)buf[idx1] * frac;
}

/* Integer read back from ring buffer */
static double pm_buf_at(const float *buf, int size, int w, int delay) {
    int idx = w - delay;
    while (idx < 0) idx += size;
    idx %= size;
    return (double)buf[idx];
}

/* Damped sinusoid modal resonator: h[n] = r^n * sin(w0*n) * gain */
typedef struct {
    double a1, a2, b0;
    double y1, y2;
} PmMode;

static void pm_mode_set(PmMode *m, double freq, double t60, double gain) {
    double f = pm_clamp(freq, 25.0, PM_SR * 0.44);
    double w0 = PM_TAU * f / PM_SR;
    double r = pow(0.001, 1.0 / pm_clamp(t60 * PM_SR, 20.0, 2e6));
    m->a1 = 2.0 * r * cos(w0);
    m->a2 = -(r * r);
    m->b0 = gain * r * sin(w0);
}

/* Unity-resonance-scaled 2-pole resonator for continuous excitation (steady-state peak ~ peak_gain) */
static void pm_mode_set_cont(PmMode *m, double freq, double t60, double peak_gain) {
    double f = pm_clamp(freq, 25.0, PM_SR * 0.44);
    double w0 = PM_TAU * f / PM_SR;
    double r = pow(0.001, 1.0 / pm_clamp(t60 * PM_SR, 20.0, 2e6));
    if (r > 0.99975) r = 0.99975;
    m->a1 = 2.0 * r * cos(w0);
    m->a2 = -(r * r);
    m->b0 = peak_gain * (1.0 - r * r) * sin(w0);
    m->y1 = 0.0;
    m->y2 = 0.0;
}

static double pm_mode_tick(PmMode *m, double x) {
    double y = m->b0 * x + m->a1 * m->y1 + m->a2 * m->y2;
    m->y2 = m->y1;
    m->y1 = pm_san(y);
    return m->y1;
}

/* Compute integer delay + Thiran 1st-order allpass coeff for fractional delay D */
static int pm_thiran_params(double D, double *out_a, int max_delay) {
    if (D < 1.5) D = 1.5;
    if (D > (double)(max_delay - 2)) D = (double)(max_delay - 2);
    int d_int = (int)floor(D - 0.5);
    if (d_int < 1) d_int = 1;
    if (d_int > max_delay - 2) d_int = max_delay - 2;
    double frac = D - (double)d_int; /* in [0.5, 1.5) */
    double a = (1.0 - frac) / (1.0 + frac);
    *out_a = pm_clamp(a, -0.5, 0.5);
    return d_int;
}

/* ---------- configuration & dynamic control snapshot ---------- */

typedef enum {
    PM_WOOD_BLEND = 0,
    PM_WOOD_FLUTE = 1,
    PM_WOOD_CLARINET = 2
} PmWoodType;

typedef enum {
    PM_BRASS_HORN = 0,
    PM_BRASS_TRUMPET = 1,
    PM_BRASS_BLEND = 2
} PmBrassType;

typedef struct {
    double guitar;              /* 0..1 nylon-string guitar */
    double sitar;               /* 0..1 jawari buzzing sitar */
    double harp;                /* 0..1 resonant plucked harp */
    double dulcimer;            /* 0..1 struck detuned-course dulcimer */
    double kalimba;             /* 0..1 modal metal-tine kalimba */
    double sympathetic;         /* 0..1 shared sympathetic string bank */
    double woodwind;            /* 0..1 */
    double lead_mix;            /* 0..1 original sustained lead level (default 1.0) */
    double brass;               /* 0..1 */
    double physical_bass;       /* 0..1 */
    double physical_percussion; /* 0..1 */
    double guitar_drive;        /* 0..1 optional clean->warm amp saturation */
    PmWoodType wood_type;
    PmBrassType brass_type;
} PmConfig;

typedef struct {
    double energy;      /* 0..1 FHN energy */
    double tension;     /* 0..1 harmonic tension */
    double motif_mom;   /* melodic momentum magnitude */
    double lead_mom;    /* lead momentum magnitude */
    double sync;        /* 0..1 Kuramoto phase coherence */
    double bpm;
} PmControl;

/* Equal-power voice blend helper with exact endpoints (no drift at 0.0 / 1.0) */
static double pm_mix(double orig, double phys, double blend) {
    if (blend <= 0.0) return orig;
    if (blend >= 1.0) return phys;
    double ang = blend * (PM_PI * 0.5);
    return orig * cos(ang) + phys * sin(ang);
}

/* ---------- 1. Guitar (extended waveguide plucked string pool) ---------- */

typedef struct {
    int active;
    float buf[PM_GTR_MAX];
    int w;
    int d_int;
    double loop_len;
    double loss_g;
    double damp_s;
    double lp_y1;
    PmAllpass thiran;
    PmAllpass disp;
    double pickup_d;
    double exc_lp;
    double exc_pos;
    double amp;
    double pan_l, pan_r;
    double age;
    double max_age;
    double click_env;
    double click_val;
    int tail_quiet;
} PmGuitarVoice;

typedef struct {
    PmGuitarVoice v[PM_NUM_GUITAR];
    PmBiquad body[PM_BODY_MODES];
    PmBiquad body_r[PM_BODY_MODES];
    PmBiquad tone_lp_l, tone_lp_r;
    PmBiquad amp_lp_l, amp_lp_r;
    PmDcBlock dc_l, dc_r;
} PmGuitar;

static void pm_guitar_init(PmGuitar *g) {
    memset(g, 0, sizeof(*g));
    static const double bf[PM_BODY_MODES] = { 102.0, 206.0, 388.0, 615.0 };
    static const double bq[PM_BODY_MODES] = { 5.5,   6.5,   7.5,   8.0   };
    static const double bg[PM_BODY_MODES] = { 0.42,  0.34,  0.22,  0.14  };
    for (int i = 0; i < PM_BODY_MODES; i++) {
        pm_bq_set_bp(&g->body[i], bf[i], bq[i], bg[i]);
        pm_bq_set_bp(&g->body_r[i], bf[i] * 1.01, bq[i], bg[i]);
    }
    pm_bq_set_lp(&g->tone_lp_l, 2450.0, 0.68);
    pm_bq_set_lp(&g->tone_lp_r, 2450.0, 0.68);
    pm_bq_set_lp(&g->amp_lp_l, 3200.0, 0.72);
    pm_bq_set_lp(&g->amp_lp_r, 3200.0, 0.72);
    pm_dc_init(&g->dc_l, 0.9972);
    pm_dc_init(&g->dc_r, 0.9972);
}

static void pm_guitar_trigger(PmGuitar *g, PmRng *rng, int slot, double freq,
                              double vel, double bright, double pan_l, double pan_r,
                              double decay_s, double motif_fatigue,
                              const PmControl *ctrl) {
    if (slot < 0 || slot >= PM_NUM_GUITAR) return;
    PmGuitarVoice *v = &g->v[slot];
    memset(v, 0, sizeof(*v));

    double f = pm_clamp(freq, 75.0, 2200.0);
    /* Dispersion allpass */
    double a_disp = pm_clamp(0.06 + 0.14 * ctrl->tension + 0.00011 * f, 0.04, 0.28);
    v->disp.a = a_disp;
    double d_disp = (1.0 - a_disp) / (1.0 + a_disp);

    /* One-pole string damping */
    double s = pm_clamp(0.50 - 0.18 * bright - 0.06 * ctrl->sync + 0.00010 * f, 0.22, 0.58);
    double d_lp = s / (1.0 - s);
    double L = (PM_SR / f) - d_lp - d_disp;
    v->loop_len = pm_clamp(L, 12.0, (double)(PM_GTR_MAX - 8));
    v->d_int = pm_thiran_params(v->loop_len, &v->thiran.a, PM_GTR_MAX);
    v->damp_s = s;

    double t60 = pm_clamp(decay_s * 3.1, 0.9, 5.4);
    double periods = t60 * f;
    /* Account for slight one-pole LP attenuation at fundamental */
    double w0 = PM_TAU * f / PM_SR;
    double lp_mag = (1.0 - s) / sqrt(1.0 + s * s - 2.0 * s * cos(w0));
    double g_raw = pow(0.001, 1.0 / pm_clamp(periods, 8.0, 1e6));
    v->loss_g = pm_clamp(g_raw / pm_clamp(lp_mag, 0.85, 1.0), 0.972, 0.9988);

    /* Pluck position responds to fatigue & energy (repeated notes subtly drift) */
    double pluck_pos = pm_clamp(0.24 - 0.08 * bright + 0.07 * motif_fatigue
                                + 0.03 * pm_rng_sym(rng), 0.10, 0.42);
    double pickup_pos = pm_clamp(0.18 + 0.09 * (1.0 - ctrl->tension), 0.12, 0.34);
    v->pickup_d = pm_clamp(v->loop_len * pickup_pos, 2.0, v->loop_len - 2.0);

    /* Populate initial delay line with pluck-comb-filtered warm noise */
    int n_fill = (int)floor(v->loop_len) + 2;
    if (n_fill > PM_GTR_MAX - 2) n_fill = PM_GTR_MAX - 2;
    int k_pluck = (int)pm_clamp(floor(v->loop_len * pluck_pos), 2.0, (double)(n_fill / 2));

    float raw[PM_GTR_MAX];
    double lp_c = pm_clamp(0.12 + 0.22 * bright + 0.08 * vel, 0.10, 0.38);
    double lp = 0.0;
    double rms = 0.0;
    for (int i = 0; i < n_fill; i++) {
        double n = pm_rng_sym(rng);
        lp += lp_c * (n - lp);
        /* Smooth window avoids step discontinuities at delay-line wrap */
        double win = 0.5 - 0.5 * cos(PM_TAU * (double)i / (double)n_fill);
        raw[i] = (float)(lp * (0.35 + 0.65 * win));
    }
    double dc_mean = 0.0;
    for (int i = 0; i < n_fill; i++) {
        double x = (double)raw[i];
        if (i >= k_pluck) x -= 0.75 * (double)raw[i - k_pluck];
        v->buf[i] = (float)x;
        dc_mean += x;
    }
    dc_mean /= (double)n_fill;
    for (int i = 0; i < n_fill; i++) {
        double x = (double)v->buf[i] - dc_mean;
        v->buf[i] = (float)x;
        rms += x * x;
    }
    rms = sqrt(rms / (double)n_fill + 1e-12);
    double norm = 0.52 / rms;
    for (int i = 0; i < n_fill; i++) {
        v->buf[i] = (float)(v->buf[i] * norm);
    }

    v->w = n_fill % PM_GTR_MAX;
    v->amp = (1.35 + 1.05 * vel) * (0.78 + 0.32 * ctrl->energy);
    v->pan_l = pan_l;
    v->pan_r = pan_r;
    v->age = 0.0;
    v->max_age = t60 * 1.15;
    v->click_env = 0.012 + 0.022 * vel * bright;
    v->click_val = pm_rng_sym(rng);
    v->active = 1;
}

static void pm_guitar_sample(PmGuitar *g, double drive, double *out_l, double *out_r) {
    double sum_l = 0.0, sum_r = 0.0;
    const double dt = 1.0 / PM_SR;

    for (int i = 0; i < PM_NUM_GUITAR; i++) {
        PmGuitarVoice *v = &g->v[i];
        if (!v->active) continue;

        v->age += dt;
        double delayed = pm_buf_at(v->buf, PM_GTR_MAX, v->w, v->d_int);
        double ap_out = pm_ap_tick(&v->thiran, delayed);
        double disp_out = pm_ap_tick(&v->disp, ap_out);

        v->lp_y1 = pm_san((1.0 - v->damp_s) * disp_out + v->damp_s * v->lp_y1);
        double fed = v->lp_y1 * v->loss_g;

        /* Tiny pick transient on initial millisecond */
        double exc = 0.0;
        if (v->click_env > 1e-4) {
            exc = v->click_val * v->click_env;
            v->click_env *= 0.88;
        }
        v->buf[v->w] = (float)pm_clamp(fed + exc, -2.5, 2.5);

        /* Pickup comb blends string tap with main reflection */
        double tap = pm_buf_tap(v->buf, PM_GTR_MAX, v->w, v->pickup_d);
        double s = (0.72 * disp_out - 0.28 * tap) * v->amp;

        if (v->age < 0.0042) {
            double x = v->age / 0.0042;
            s *= 0.5 - 0.5 * cos(PM_PI * x);
        }

        if (v->age > v->max_age * 0.82) {
            double rem = pm_clamp((v->max_age - v->age) / (v->max_age * 0.18), 0.0, 1.0);
            s *= rem;
        }

        v->w = (v->w + 1) % PM_GTR_MAX;
        sum_l += s * v->pan_l;
        sum_r += s * v->pan_r;

        if (fabs(disp_out) < 0.00025 && v->age > 0.20) {
            v->tail_quiet++;
            if (v->tail_quiet > 1600) v->active = 0;
        } else {
            v->tail_quiet = 0;
        }
        if (v->age >= v->max_age) v->active = 0;
    }

    /* Body formant resonators */
    double body_l = 0.0, body_r = 0.0;
    for (int m = 0; m < PM_BODY_MODES; m++) {
        body_l += pm_bq_tick(&g->body[m], sum_l);
        body_r += pm_bq_tick(&g->body_r[m], sum_r);
    }
    double l = pm_bq_tick(&g->tone_lp_l, sum_l * 0.78 + body_l * 0.42);
    double r = pm_bq_tick(&g->tone_lp_r, sum_r * 0.78 + body_r * 0.42);

    l = tanh(l * 1.45) * 0.78;
    r = tanh(r * 1.45) * 0.78;

    /* Soft-clip amp saturation + cabinet LPF */
    if (drive > 0.001) {
        double d = pm_clamp(drive, 0.0, 1.0);
        double pre = 1.0 + 4.2 * d;
        double comp = 1.0 / (1.0 + 0.52 * d);
        double dl = tanh(l * pre + 0.12 * d * l * l) * comp;
        double dr = tanh(r * pre + 0.12 * d * r * r) * comp;
        dl = pm_bq_tick(&g->amp_lp_l, dl);
        dr = pm_bq_tick(&g->amp_lp_r, dr);
        l = l * (1.0 - d) + dl * d;
        r = r * (1.0 - d) + dr * d;
    }

    *out_l = pm_dc_tick(&g->dc_l, l);
    *out_r = pm_dc_tick(&g->dc_r, r);
}

/* ---------- 2. Woodwinds (waveguide flute + cylindrical clarinet) ---------- */

typedef struct {
    /* Flute waveguide */
    float f_bore[PM_WIND_MAX];
    float f_jet[PM_WIND_MAX];
    int fw_bore, fw_jet;
    PmAllpass f_thiran;
    double f_lp1;
    double f_prev_end;
    PmBiquad f_air_lp;
    PmBiquad f_out_lp;
    PmDcBlock f_dc_loop;
    PmDcBlock f_dc_out;
    double f_noise_lp;

    /* Clarinet waveguide */
    float c_bore[PM_WIND_MAX];
    int cw_bore;
    PmAllpass c_thiran;
    double c_lp1;
    PmBiquad c_out_lp;
    PmDcBlock c_dc;
    double c_noise_lp;

    /* Shared phrasing/vibrato state */
    double vib_phase;
    double smooth_freq;
    double smooth_breath;
    double smooth_mix; /* 0 = clarinet, 1 = flute */
} PmWoodwind;

static void pm_woodwind_init(PmWoodwind *w) {
    memset(w, 0, sizeof(*w));
    pm_bq_set_lp(&w->f_air_lp, 2400.0, 0.70);
    pm_bq_set_lp(&w->f_out_lp, 3200.0, 0.65);
    pm_bq_set_lp(&w->c_out_lp, 2400.0, 0.70);
    pm_dc_init(&w->f_dc_loop, 0.995);
    pm_dc_init(&w->f_dc_out, 0.9965);
    pm_dc_init(&w->c_dc, 0.9965);
    w->smooth_freq = 440.0;
    w->smooth_mix = 0.5;
}

static double pm_woodwind_sample(PmWoodwind *w, PmRng *rng, double target_freq,
                                 double amp, double env, double age,
                                 PmWoodType type, const PmControl *ctrl) {
    const double dt = 1.0 / PM_SR;
    double f_clamped = pm_clamp(target_freq, 146.8, 1760.0); /* D3..A6 safe */
    w->smooth_freq += (f_clamped - w->smooth_freq) * (16.0 * dt);
    double f = w->smooth_freq;

    double att = pm_clamp(age / 0.068, 0.0, 1.0);
    att = att * att * (3.0 - 2.0 * att);
    double breath_tgt = pm_clamp(env * att * (0.72 + 0.28 * ctrl->energy), 0.0, 1.0);
    w->smooth_breath += (breath_tgt - w->smooth_breath) * (45.0 * dt);
    double bp = w->smooth_breath;

    /* Vibrato grows slowly with note age and responds subtly to tension */
    double vib_hz = 4.6 + 0.7 * ctrl->tension;
    w->vib_phase += PM_TAU * vib_hz * dt;
    double vib_depth = (0.0045 + 0.005 * ctrl->tension) * pm_clamp((age - 0.16) * 1.6, 0.0, 1.0);
    double vib = sin(w->vib_phase);
    double f_vib = f * (1.0 + vib_depth * 0.45 * vib);

    /* Keep flute in C4..F6 range */
    double f_flute = pm_clamp(f_vib, 261.6, 1396.9);
    if (f_vib < 261.6) f_flute = f_vib * 2.0;

    /* Target flute/clarinet crossfade */
    double mix_tgt = 0.5;
    if (type == PM_WOOD_FLUTE) mix_tgt = 1.0;
    else if (type == PM_WOOD_CLARINET) mix_tgt = 0.0;
    else {
        /* Register + energy blend between clarinet and flute */
        mix_tgt = pm_clamp((f - 330.0) / 520.0 + 0.22 * (ctrl->energy - 0.5), 0.0, 1.0);
    }
    w->smooth_mix += (mix_tgt - w->smooth_mix) * (2.8 * dt);

    double flute_sig = 0.0;
    if (w->smooth_mix > 0.002 && (bp > 0.0008 || fabs(w->f_lp1) > 0.0002)) {
        /* Full-wavelength open-open flute waveguide + cubic air-jet excitation */
        double pole = 0.55;
        double w0 = PM_TAU * f_flute / PM_SR;
        double lp_phase = atan2(pole * sin(w0), 1.0 - pole * cos(w0));
        double d_lp = lp_phase / w0;
        /* Compensate ~40c jet-coupling pitch pull. */
        double L_bore = pm_clamp((PM_SR / (f_flute * 0.977)) - d_lp,
                                 8.0, (double)(PM_WIND_MAX - 8));
        int d_int = pm_thiran_params(L_bore, &w->f_thiran.a, PM_WIND_MAX);
        double L_jet = pm_clamp(L_bore * 0.42, 2.0, (double)(PM_WIND_MAX - 4));

        double raw_n = pm_rng_sym(rng);
        w->f_noise_lp += 0.18 * (raw_n - w->f_noise_lp);
        double breath_n = pm_bq_tick(&w->f_air_lp, w->f_noise_lp) * (0.048 + 0.038 * ctrl->tension);

        double mouth = (0.58 + 0.36 * bp) * (0.86 + 0.14 * att)
                     + 0.025 * vib + breath_n;
        double bore_end = pm_buf_at(w->f_bore, PM_WIND_MAX, w->fw_bore, d_int);
        double bore_out = pm_ap_tick(&w->f_thiran, bore_end);

        /* Non-inverting open-open LP reflection with internal DC blocker */
        w->f_lp1 = pm_san((1.0 - pole) * bore_out + pole * w->f_lp1);
        double temp = pm_dc_tick(&w->f_dc_loop, w->f_lp1);

        /* Pressure difference drives jet delay line */
        double dp = mouth - 0.50 * temp;
        w->f_jet[w->fw_jet] = (float)pm_clamp(dp, -1.8, 1.8);
        double jet_del = pm_buf_tap(w->f_jet, PM_WIND_MAX, w->fw_jet, L_jet);
        w->fw_jet = (w->fw_jet + 1) % PM_WIND_MAX;

        /* Cubic jet nonlinearity */
        double jn = pm_clamp(jet_del * (jet_del * jet_del - 1.0), -1.0, 1.0);
        double into_bore = pm_clamp(0.92 * temp + 0.38 * jn, -1.8, 1.8);
        w->f_bore[w->fw_bore] = (float)into_bore;
        w->fw_bore = (w->fw_bore + 1) % PM_WIND_MAX;

        double raw_out = pm_dc_tick(&w->f_dc_out, bore_out);
        flute_sig = pm_bq_tick(&w->f_out_lp, raw_out * 0.42 + breath_n * 0.85) * bp;
    }

    double clar_sig = 0.0;
    if (w->smooth_mix < 0.998 && (bp > 0.0008 || fabs(w->c_lp1) > 0.0002)) {
        /* Half-wave cylindrical clarinet bore (odd harmonics) */
        double f_clar = pm_clamp(f_vib, 146.8, 1244.5);
        /* Subtract exact 0.5-sample delay of symmetric 2-tap LP (0.5, 0.5) */
        double L_bore = pm_clamp((PM_SR / (2.0 * f_clar)) - 0.50, 6.0, (double)(PM_WIND_MAX - 8));
        int d_int = pm_thiran_params(L_bore, &w->c_thiran.a, PM_WIND_MAX);

        double raw_n = pm_rng_sym(rng);
        w->c_noise_lp += 0.14 * (raw_n - w->c_noise_lp);
        double mouth = (0.58 + 0.36 * bp) * (0.85 + 0.15 * att)
                     + 0.025 * vib + 0.025 * w->c_noise_lp;

        double bore_end = pm_buf_at(w->c_bore, PM_WIND_MAX, w->cw_bore, d_int);
        double bore_out = pm_ap_tick(&w->c_thiran, bore_end);
        w->c_lp1 = pm_san(0.50 * bore_out + 0.50 * w->c_lp1);
        double refl = -0.95 * w->c_lp1;

        /* Nonlinear reed reflection table (offset=0.7, slope=-0.3). */
        double stiffness = 0.30 + 0.12 * ctrl->tension;
        double offset = 0.70 - 0.05 * ctrl->tension;
        double dp = refl - mouth;
        double reed = pm_clamp(offset - stiffness * dp, -1.0, 1.0);
        double into_bore = pm_clamp(mouth + dp * reed, -1.8, 1.8);
        w->c_bore[w->cw_bore] = (float)into_bore;
        w->cw_bore = (w->cw_bore + 1) % PM_WIND_MAX;

        double raw_out = pm_dc_tick(&w->c_dc, bore_out);
        clar_sig = pm_bq_tick(&w->c_out_lp, raw_out) * bp * 0.90;
    }

    double m = w->smooth_mix;
    double sig = clar_sig * cos(m * PM_PI * 0.5) + flute_sig * sin(m * PM_PI * 0.5);
    return tanh(sig * 1.15) * (amp * 1.50);
}

/* ---------- 3. Brass (lip-reed horn / trumpet waveguide) ---------- */

typedef struct {
    float bore[PM_BRASS_MAX];
    int bw;
    PmAllpass thiran;
    PmBiquad lip;
    PmBiquad bell_lp;
    PmBiquad bell_hp;
    PmDcBlock dc;
    double bore_lp;
    double freq;
    double target_freq;
    double env;
    double age;
    double decay;
    double vel;
    double vib_phase;
    double last_lip_f;
} PmBrass;

static void pm_brass_init(PmBrass *b) {
    memset(b, 0, sizeof(*b));
    b->freq = 220.0;
    b->target_freq = 220.0;
    b->last_lip_f = -1.0;
    pm_bq_set_lp(&b->bell_lp, 1450.0, 0.72);
    pm_bq_set_hp(&b->bell_hp, 95.0, 0.65);
    pm_dc_init(&b->dc, 0.9968);
}

static void pm_brass_accent(PmBrass *b, double freq, double vel, double decay_s) {
    double f = pm_clamp(freq, 110.0, 880.0);
    if (b->env < 0.04) b->freq = f;
    b->target_freq = f;
    b->vel = pm_clamp(vel, 0.15, 1.0);
    b->env = pm_clamp(b->env + 0.48 + 0.42 * b->vel, 0.0, 1.0);
    b->age = 0.0;
    b->decay = pm_clamp(decay_s, 0.6, 2.8);
}

static double pm_brass_sample(PmBrass *b, PmRng *rng, PmBrassType type,
                              const PmControl *ctrl) {
    if (b->env < 0.0006 && fabs(b->bore_lp) < 0.0002) return 0.0;
    const double dt = 1.0 / PM_SR;

    b->age += dt;
    b->freq += (b->target_freq - b->freq) * (9.5 * dt);
    b->env *= exp(-dt / (b->decay > 0.2 ? b->decay : 1.0));

    double att = pm_clamp(b->age / 0.11, 0.0, 1.0);
    att = att * att * (3.0 - 2.0 * att);

    double vib_hz = 4.4 + 0.6 * ctrl->tension;
    b->vib_phase += PM_TAU * vib_hz * dt;
    double vib = sin(b->vib_phase) * 0.004 * pm_clamp((b->age - 0.25) * 1.2, 0.0, 1.0);
    double f = pm_clamp(b->freq * (1.0 + vib), 110.0, 880.0);

    double bright_sel = (type == PM_BRASS_TRUMPET) ? 1.0 :
                        (type == PM_BRASS_HORN ? 0.0 : 0.42);
    double bell_cut = 1050.0 + 1450.0 * bright_sel + (750.0 + 550.0 * bright_sel) * ctrl->energy;
    if (fabs(f - b->last_lip_f) > 1.0) {
        /* Constant-Q resonant lip-reed valve matched to bore phase pull */
        double lip_f = f * (0.968 + 0.015 * ctrl->tension);
        double w0 = PM_TAU * pm_clamp(lip_f, 80.0, 1600.0) / PM_SR;
        double q_lip = 4.2 + 1.6 * bright_sel;
        double r = exp(-w0 / (2.0 * q_lip));
        b->lip.a1 = -2.0 * r * cos(w0);
        b->lip.a2 = r * r;
        b->lip.b0 = (1.0 - r * r) * sin(w0) * 1.45;
        b->lip.b1 = 0.0;
        b->lip.b2 = 0.0;
        pm_bq_set_lp(&b->bell_lp, pm_clamp(bell_cut, 850.0, 3600.0), 0.72);
        b->last_lip_f = f;
    }

    /* Compensate coupled lip-bore pitch pull. */
    double f_bore = f * 0.902;
    double L = pm_clamp((PM_SR / f_bore), 10.0, (double)(PM_BRASS_MAX - 8));
    int d_int = pm_thiran_params(L, &b->thiran.a, PM_BRASS_MAX);

    double breath = (0.55 + 0.42 * b->env * att * (0.70 + 0.30 * ctrl->energy))
                  * (0.75 + 0.25 * b->vel);
    breath += pm_rng_sym(rng) * (0.020 * b->env * att);

    double bore_end = pm_buf_at(b->bore, PM_BRASS_MAX, b->bw, d_int);
    double bore_out = pm_ap_tick(&b->thiran, bore_end);
    /* Highpass DC block inside loop keeps pressure AC-coupled so lip oscillates strongly */
    b->bore_lp = pm_san(0.50 * bore_out + 0.50 * b->bore_lp);
    double bore_ac = pm_dc_tick(&b->dc, b->bore_lp);
    double temp = bore_ac * 0.94;

    /* Nonlinear lip-reed valve driven by differential pressure */
    double dp = 0.35 * breath - temp;
    double lip_v = pm_bq_tick(&b->lip, dp);
    double valve = pm_clamp(0.55 + 0.45 * tanh(lip_v * 5.2), 0.0, 1.0);
    double bore_in = pm_clamp(valve * breath * 0.55 + (1.0 - 0.35 * valve) * temp
                              + 0.25 * tanh(lip_v * 4.5), -1.6, 1.6);
    b->bore[b->bw] = (float)bore_in;
    b->bw = (b->bw + 1) % PM_BRASS_MAX;

    double sig = pm_bq_tick(&b->bell_hp, bore_ac);
    sig = pm_bq_tick(&b->bell_lp, sig);

    double level = 0.095 + 0.032 * bright_sel;
    return tanh(sig * 1.35) * level * pm_clamp(b->env * att * 1.25, 0.0, 1.0);
}

/* ---------- 4. Bass guitar (waveguide plucked low string + portamento) ---------- */

typedef struct {
    float buf[PM_BASS_MAX];
    int w;
    PmAllpass thiran;
    PmAllpass disp;
    double lp_y1;
    double exc_buf[PM_BASS_MAX];
    int exc_len;
    int exc_pos;
    PmBiquad pickup_lp;
    PmBiquad body_bp;
    PmDcBlock dc;
    double smooth_freq;
} PmBass;

static void pm_bass_init(PmBass *b) {
    memset(b, 0, sizeof(*b));
    pm_bq_set_lp(&b->pickup_lp, 520.0, 0.72);
    pm_bq_set_bp(&b->body_bp, 88.0, 1.8, 0.65);
    pm_dc_init(&b->dc, 0.9974);
    b->smooth_freq = 82.4;
}

static void pm_bass_trigger(PmBass *b, PmRng *rng, double freq, double vel,
                            const PmControl *ctrl) {
    double f = pm_clamp(freq, 40.0, 260.0);
    if (b->smooth_freq < 30.0) b->smooth_freq = f;
    double loop_len = pm_clamp(PM_SR / f, 60.0, (double)(PM_BASS_MAX - 16));

    /* Finger-pluck excitation */
    int n_exc = (int)pm_clamp(loop_len * 0.48, 48.0, 248.0);
    double lp = 0.0;
    double lp_c = 0.07 + 0.10 * vel + 0.06 * ctrl->energy;
    double scale = (1.95 + 1.45 * vel);
    for (int i = 0; i < n_exc; i++) {
        double phase = (double)i / (double)n_exc;
        double finger = 0.5 - 0.5 * cos(PM_TAU * phase);
        double noise = pm_rng_sym(rng);
        lp += lp_c * (noise - lp);
        b->exc_buf[i] = (0.76 * finger + 0.24 * lp) * finger * scale;
    }
    b->exc_len = n_exc;
    b->exc_pos = 0;
}

static double pm_bass_sample(PmBass *b, double portamento_freq, double env,
                             double amp, const PmControl *ctrl) {
    double f = pm_clamp(portamento_freq, 40.0, 260.0);
    b->smooth_freq += (f - b->smooth_freq) * 0.04;

    /* Dispersion allpass */
    double a_disp = 0.04 + 0.05 * ctrl->tension;
    b->disp.a = a_disp;
    double d_disp = (1.0 - a_disp) / (1.0 + a_disp);

    double damp_s = pm_clamp(0.42 - 0.16 * ctrl->energy, 0.20, 0.48);
    double d_lp = damp_s / (1.0 - damp_s);

    double L = pm_clamp(PM_SR / b->smooth_freq - d_lp - d_disp, 30.0, (double)(PM_BASS_MAX - 8));
    int d_int = pm_thiran_params(L, &b->thiran.a, PM_BASS_MAX);

    double delayed = pm_buf_at(b->buf, PM_BASS_MAX, b->w, d_int);
    double ap_out = pm_ap_tick(&b->thiran, delayed);
    double disp_out = pm_ap_tick(&b->disp, ap_out);
    b->lp_y1 = pm_san((1.0 - damp_s) * disp_out + damp_s * b->lp_y1);

    /* Frequency-scaled T60 ~ 1.6..2.6 s so bass sustains solidly */
    double t60 = 1.6 + 0.9 * (1.0 - ctrl->energy);
    double loss_g = pm_clamp(pow(0.001, 1.0 / (t60 * b->smooth_freq)), 0.975, 0.9965);

    double exc = 0.0;
    if (b->exc_pos < b->exc_len) {
        exc = b->exc_buf[b->exc_pos++];
    }
    double into = pm_clamp(b->lp_y1 * loss_g + exc, -2.0, 2.0);
    b->buf[b->w] = (float)into;

    /* Pickup comb tap */
    double tap1 = pm_buf_tap(b->buf, PM_BASS_MAX, b->w, L * 0.24);
    double sig = 0.88 * disp_out - 0.14 * tap1;
    b->w = (b->w + 1) % PM_BASS_MAX;

    double body = pm_bq_tick(&b->body_bp, sig);
    double out = pm_bq_tick(&b->pickup_lp, sig * 0.90 + body * 0.85);
    out = pm_dc_tick(&b->dc, out);

    double dyn = (0.38 + 0.62 * env) * amp * 2.40;
    return tanh(out * 1.15) * dyn;
}

/* ---------- 5. Percussion (modal membrane + metallic shimmer) ---------- */

typedef struct {
    PmMode m[PM_MEMB_MODES];
    double env;
    double mallet_env;
    double mallet_val;
    double base_freq;
} PmMembrane;

typedef struct {
    PmMode m[PM_METAL_MODES];
    PmBiquad air_lp;
    double env;
    double strike_env;
    double strike_val;
} PmMetal;

typedef struct {
    PmMembrane drum;
    PmMetal shimmer;
} PmPerc;

static void pm_perc_init(PmPerc *p) {
    memset(p, 0, sizeof(*p));
    pm_bq_set_lp(&p->shimmer.air_lp, 3400.0, 0.70);
}

static void pm_perc_trigger_thump(PmPerc *p, PmRng *rng, double f_end, double amp,
                                  const PmControl *ctrl) {
    /* Circular drum-head Bessel mode ratios (0,1), (1,1), (2,1), (0,2), (3,1) */
    static const double mr[PM_MEMB_MODES] = { 1.000, 1.594, 2.136, 2.296, 2.653 };
    static const double mt[PM_MEMB_MODES] = { 0.42,  0.26,  0.18,  0.15,  0.11  };
    static const double mg[PM_MEMB_MODES] = { 0.65,  0.28,  0.16,  0.12,  0.07  };
    double f0 = pm_clamp(f_end, 44.0, 95.0);
    p->drum.base_freq = f0;
    for (int i = 0; i < PM_MEMB_MODES; i++) {
        double t60 = mt[i] * (0.85 + 0.30 * ctrl->tension);
        pm_mode_set(&p->drum.m[i], f0 * mr[i], t60, mg[i]);
    }
    p->drum.env = pm_clamp(amp, 0.02, 0.30);
    p->drum.mallet_env = 1.0;
    p->drum.mallet_val = 0.78 + 0.22 * pm_rng_sym(rng);
}

static void pm_perc_trigger_tick(PmPerc *p, PmRng *rng, double freq, double amp,
                                 const PmControl *ctrl) {
    /* Inharmonic metallic plate mode ratios */
    static const double cr[PM_METAL_MODES] = { 0.50, 0.74, 1.00, 1.41, 1.93, 2.57 };
    static const double ct[PM_METAL_MODES] = { 0.095, 0.08, 0.068, 0.052, 0.040, 0.030 };
    static const double cg[PM_METAL_MODES] = { 0.30, 0.25, 0.28, 0.22, 0.16, 0.10 };
    double f0 = pm_clamp(freq, 900.0, 2900.0);
    for (int i = 0; i < PM_METAL_MODES; i++) {
        double t60 = ct[i] * (0.85 + 0.40 * (1.0 - ctrl->energy));
        pm_mode_set(&p->shimmer.m[i], f0 * cr[i], t60, cg[i]);
    }
    p->shimmer.env = pm_clamp(amp, 0.01, 0.22);
    p->shimmer.strike_env = 1.0;
    p->shimmer.strike_val = 0.65 + 0.35 * pm_rng_sym(rng);
}

static double pm_perc_thump_sample(PmPerc *p) {
    double exc = 0.0;
    if (p->drum.mallet_env > 1e-4) {
        exc = p->drum.mallet_val * p->drum.mallet_env * p->drum.env;
        p->drum.mallet_env *= 0.65;
    }
    double sum = 0.0;
    for (int i = 0; i < PM_MEMB_MODES; i++) {
        sum += pm_mode_tick(&p->drum.m[i], exc);
    }
    return tanh(sum * 2.1) * 0.42;
}

static double pm_perc_tick_sample(PmPerc *p, PmRng *rng) {
    double exc = 0.0;
    if (p->shimmer.strike_env > 1e-4) {
        exc = (0.55 * p->shimmer.strike_val + 0.45 * pm_rng_sym(rng))
              * p->shimmer.strike_env * p->shimmer.env;
        p->shimmer.strike_env *= 0.48;
    }
    double sum = 0.0;
    for (int i = 0; i < PM_METAL_MODES; i++) {
        sum += pm_mode_tick(&p->shimmer.m[i], exc);
    }
    return tanh(pm_bq_tick(&p->shimmer.air_lp, sum) * 3.8) * 0.52;
}

/* ---------- 6. Sitar (waveguide + nonlinear jawari bridge buzz) ---------- */

typedef struct {
    int active;
    float buf[PM_SITAR_MAX];
    int w, d_int;
    double loop_len, loss_g, damp_s, lp_y1;
    PmAllpass thiran, disp;
    PmDcBlock loop_dc;
    double jawari_amt;
    double amp, pan_l, pan_r, age, max_age;
    int quiet;
} PmSitarVoice;

typedef struct {
    PmSitarVoice v[PM_NUM_SITAR];
    PmBiquad body[3];   /* nasal bridge/tumba formants */
    PmBiquad out_lp;
    PmDcBlock dc_l, dc_r;
} PmSitar;

static void pm_sitar_init(PmSitar *s) {
    memset(s, 0, sizeof(*s));
    pm_bq_set_bp(&s->body[0], 490.0,  3.8, 0.38);
    pm_bq_set_bp(&s->body[1], 1120.0, 4.8, 0.30);
    pm_bq_set_bp(&s->body[2], 1880.0, 5.2, 0.18);
    pm_bq_set_lp(&s->out_lp, 3300.0, 0.68);
    pm_dc_init(&s->dc_l, 0.9972);
    pm_dc_init(&s->dc_r, 0.9972);
}

static void pm_sitar_trigger(PmSitar *s, PmRng *rng, int slot, double freq,
                             double vel, double pan_l, double pan_r,
                             const PmControl *ctrl) {
    if (slot < 0 || slot >= PM_NUM_SITAR) return;
    PmSitarVoice *v = &s->v[slot];
    memset(v, 0, sizeof(*v));
    double f = pm_clamp(freq, 130.8, 988.0);
    double a_disp = pm_clamp(0.14 + 0.10 * ctrl->tension, 0.10, 0.28);
    v->disp.a = a_disp;
    double d_disp = (1.0 - a_disp) / (1.0 + a_disp);
    v->damp_s = pm_clamp(0.32 - 0.10 * ctrl->energy + 0.00010 * f, 0.18, 0.48);
    double d_lp = v->damp_s / (1.0 - v->damp_s);
    v->loop_len = pm_clamp((PM_SR / f) - d_lp - d_disp, 14.0, (double)(PM_SITAR_MAX - 8));
    v->d_int = pm_thiran_params(v->loop_len, &v->thiran.a, PM_SITAR_MAX);
    double t60 = pm_clamp(2.2 + 1.1 * (1.0 - ctrl->energy), 1.4, 3.8);
    v->loss_g = pm_clamp(pow(0.001, 1.0 / (t60 * f)), 0.978, 0.9986);
    pm_dc_init(&v->loop_dc, 0.994);

    int n_fill = (int)floor(v->loop_len) + 2;
    if (n_fill > PM_SITAR_MAX - 2) n_fill = PM_SITAR_MAX - 2;
    int k_pluck = (int)pm_clamp(v->loop_len * 0.16, 2.0, (double)(n_fill / 2));
    float raw[PM_SITAR_MAX];
    double lp = 0.0;
    double rms = 0.0;
    for (int i = 0; i < n_fill; i++) {
        lp += 0.36 * (pm_rng_sym(rng) - lp);
        double w = 0.5 - 0.5 * cos(PM_TAU * (double)i / (double)n_fill);
        raw[i] = (float)(lp * (0.4 + 0.6 * w));
    }
    for (int i = 0; i < n_fill; i++) {
        double x = raw[i] - (i >= k_pluck ? 0.85 * raw[i - k_pluck] : 0.0);
        v->buf[i] = (float)x;
        rms += x * x;
    }
    rms = sqrt(rms / (double)n_fill + 1e-12);
    double norm = 0.62 / rms;
    for (int i = 0; i < n_fill; i++) v->buf[i] = (float)(v->buf[i] * norm);

    v->w = n_fill % PM_SITAR_MAX;
    v->jawari_amt = 0.24 + 0.24 * vel + 0.14 * ctrl->tension;
    v->amp = (0.82 + 0.62 * vel) * (0.80 + 0.26 * ctrl->energy);
    v->pan_l = pan_l;
    v->pan_r = pan_r;
    v->max_age = t60 * 1.1;
    v->active = 1;
}

static void pm_sitar_sample(PmSitar *s, double *out_l, double *out_r) {
    double sl = 0.0, sr = 0.0;
    const double dt = 1.0 / PM_SR;
    for (int i = 0; i < PM_NUM_SITAR; i++) {
        PmSitarVoice *v = &s->v[i];
        if (!v->active) continue;
        v->age += dt;
        double d = pm_buf_at(v->buf, PM_SITAR_MAX, v->w, v->d_int);
        double ap = pm_ap_tick(&v->thiran, d);
        double dp = pm_ap_tick(&v->disp, ap);

        /* Asymmetric curved-bridge grazing (jawari buzz). */
        double graze = dp;
        if (graze > 0.14) {
            double ov = graze - 0.14;
            graze -= v->jawari_amt * ov * ov * 1.8;
            if (graze < -1.2) graze = -1.2;
        } else if (graze < -0.34) {
            double ov = -graze - 0.34;
            graze += 0.35 * v->jawari_amt * ov * ov;
        }
        double ac = pm_dc_tick(&v->loop_dc, graze);
        v->lp_y1 = pm_san((1.0 - v->damp_s) * ac + v->damp_s * v->lp_y1);
        v->buf[v->w] = (float)pm_clamp(v->lp_y1 * v->loss_g, -1.8, 1.8);
        v->w = (v->w + 1) % PM_SITAR_MAX;

        double sig = ac * v->amp;
        if (v->age < 0.006) {
            double x = v->age / 0.006;
            sig *= 0.5 - 0.5 * cos(PM_PI * x);
        }
        if (v->age > v->max_age * 0.80) {
            sig *= pm_clamp((v->max_age - v->age) / (v->max_age * 0.20), 0.0, 1.0);
        }
        sl += sig * v->pan_l;
        sr += sig * v->pan_r;
        if (fabs(ac) < 0.0003 && v->age > 0.25) {
            if (++v->quiet > 1600) v->active = 0;
        } else {
            v->quiet = 0;
        }
        if (v->age >= v->max_age) v->active = 0;
    }
    double mono = 0.5 * (sl + sr);
    double fm = 0.0;
    for (int m = 0; m < 3; m++) fm += pm_bq_tick(&s->body[m], mono);
    fm = pm_bq_tick(&s->out_lp, fm);
    *out_l = pm_dc_tick(&s->dc_l, tanh((sl * 1.35 + fm * 1.15) * 1.25) * 0.85);
    *out_r = pm_dc_tick(&s->dc_r, tanh((sr * 1.35 + fm * 1.15) * 1.25) * 0.85);
}

/* ---------- 7. Harp (long-decay waveguide + chord-change damper) ---------- */

typedef struct {
    int active;
    float buf[PM_HARP_MAX];
    int w, d_int;
    double loop_len, loss_g, damp_s, lp_y1, damp_mul;
    PmAllpass thiran;
    double amp, pan_l, pan_r, age, max_age;
    int quiet;
} PmHarpVoice;

typedef struct {
    PmHarpVoice v[PM_NUM_HARP];
    int next_slot;
    PmBiquad body[3];
    PmBiquad out_lp;
    PmDcBlock dc_l, dc_r;
} PmHarp;

static void pm_harp_init(PmHarp *h) {
    memset(h, 0, sizeof(*h));
    pm_bq_set_bp(&h->body[0], 130.0, 4.2, 0.36);
    pm_bq_set_bp(&h->body[1], 270.0, 4.8, 0.26);
    pm_bq_set_bp(&h->body[2], 540.0, 5.2, 0.16);
    pm_bq_set_lp(&h->out_lp, 2600.0, 0.68);
    pm_dc_init(&h->dc_l, 0.9972);
    pm_dc_init(&h->dc_r, 0.9972);
}

/* Softly damp old harp tails on chord changes so harmonies stay clear */
static void pm_harp_damp_all(PmHarp *h) {
    for (int i = 0; i < PM_NUM_HARP; i++) {
        if (h->v[i].active) h->v[i].damp_mul = 0.9972;
    }
}

static void pm_harp_trigger(PmHarp *h, PmRng *rng, double freq, double vel,
                            double pan, const PmControl *ctrl) {
    int slot = h->next_slot;
    h->next_slot = (h->next_slot + 1) % PM_NUM_HARP;
    PmHarpVoice *v = &h->v[slot];
    memset(v, 0, sizeof(*v));

    double f = pm_clamp(freq, 110.0, 1760.0);
    v->damp_s = pm_clamp(0.46 + 0.00012 * f - 0.08 * ctrl->energy, 0.32, 0.64);
    double d_lp = v->damp_s / (1.0 - v->damp_s);
    v->loop_len = pm_clamp((PM_SR / f) - d_lp, 12.0, (double)(PM_HARP_MAX - 8));
    v->d_int = pm_thiran_params(v->loop_len, &v->thiran.a, PM_HARP_MAX);
    double t60 = pm_clamp(3.6 - 0.0016 * f, 1.5, 4.2);
    v->loss_g = pm_clamp(pow(0.001, 1.0 / (t60 * f)), 0.980, 0.9990);
    v->damp_mul = 1.0;

    int n_fill = (int)floor(v->loop_len) + 2;
    if (n_fill > PM_HARP_MAX - 2) n_fill = PM_HARP_MAX - 2;
    int k_pluck = (int)pm_clamp(v->loop_len * 0.42, 2.0, (double)(n_fill / 2));
    float raw[PM_HARP_MAX];
    double lp = 0.0, rms = 0.0;
    for (int i = 0; i < n_fill; i++) {
        lp += 0.14 * (pm_rng_sym(rng) - lp);
        double w = 0.5 - 0.5 * cos(PM_TAU * (double)i / (double)n_fill);
        raw[i] = (float)(lp * w);
    }
    for (int i = 0; i < n_fill; i++) {
        double x = raw[i] - (i >= k_pluck ? 0.65 * raw[i - k_pluck] : 0.0);
        v->buf[i] = (float)x;
        rms += x * x;
    }
    rms = sqrt(rms / (double)n_fill + 1e-12);
    double norm = 0.46 / rms;
    for (int i = 0; i < n_fill; i++) v->buf[i] = (float)(v->buf[i] * norm);

    v->w = n_fill % PM_HARP_MAX;
    v->amp = (0.42 + 0.36 * vel) * (0.76 + 0.26 * ctrl->energy);
    double ang = (pm_clamp(pan, -1.0, 1.0) + 1.0) * (PM_PI * 0.25);
    v->pan_l = cos(ang);
    v->pan_r = sin(ang);
    v->max_age = t60 * 1.15;
    v->active = 1;
}

static void pm_harp_sample(PmHarp *h, double *out_l, double *out_r) {
    double sl = 0.0, sr = 0.0;
    const double dt = 1.0 / PM_SR;
    for (int i = 0; i < PM_NUM_HARP; i++) {
        PmHarpVoice *v = &h->v[i];
        if (!v->active) continue;
        v->age += dt;
        double d = pm_buf_at(v->buf, PM_HARP_MAX, v->w, v->d_int);
        double ap = pm_ap_tick(&v->thiran, d);
        v->lp_y1 = pm_san((1.0 - v->damp_s) * ap + v->damp_s * v->lp_y1);
        v->buf[v->w] = (float)pm_clamp(v->lp_y1 * v->loss_g * v->damp_mul, -1.8, 1.8);
        v->w = (v->w + 1) % PM_HARP_MAX;

        double sig = ap * v->amp;
        if (v->age < 0.009) {
            double x = v->age / 0.009;
            sig *= 0.5 - 0.5 * cos(PM_PI * x);
        }
        if (v->age > v->max_age * 0.80) {
            sig *= pm_clamp((v->max_age - v->age) / (v->max_age * 0.20), 0.0, 1.0);
        }
        sl += sig * v->pan_l;
        sr += sig * v->pan_r;
        if (fabs(ap) < 0.00025 && v->age > 0.25) {
            if (++v->quiet > 1600) v->active = 0;
        } else {
            v->quiet = 0;
        }
        if (v->age >= v->max_age) v->active = 0;
    }
    double mono = 0.5 * (sl + sr);
    double bd = 0.0;
    for (int m = 0; m < 3; m++) bd += pm_bq_tick(&h->body[m], mono);
    bd = pm_bq_tick(&h->out_lp, bd);
    *out_l = pm_dc_tick(&h->dc_l, tanh((sl * 1.35 + bd * 0.90) * 1.15) * 0.84);
    *out_r = pm_dc_tick(&h->dc_r, tanh((sr * 1.35 + bd * 0.90) * 1.15) * 0.84);
}

/* ---------- 8. Hammered dulcimer (paired detuned struck courses) ---------- */

typedef struct {
    int active;
    PmMode m_a[4];
    PmMode m_b[4];
    double ham_env;
    double ham_val;
    double pan_l, pan_r;
    double age, max_age;
} PmDulcVoice;

typedef struct {
    PmDulcVoice v[PM_NUM_DULC];
    int next_slot;
    PmBiquad out_lp_l, out_lp_r;
} PmDulcimer;

static void pm_dulc_init(PmDulcimer *d) {
    memset(d, 0, sizeof(*d));
    pm_bq_set_lp(&d->out_lp_l, 3500.0, 0.70);
    pm_bq_set_lp(&d->out_lp_r, 3500.0, 0.70);
}

static void pm_dulc_trigger(PmDulcimer *d, PmRng *rng, double freq, double vel,
                            double pan, const PmControl *ctrl) {
    int slot = d->next_slot;
    d->next_slot = (d->next_slot + 1) % PM_NUM_DULC;
    PmDulcVoice *v = &d->v[slot];
    memset(v, 0, sizeof(*v));

    double f = pm_clamp(freq, 196.0, 1760.0);
    double det = 0.0024 + 0.0012 * pm_rng_uni(rng); /* subtle unison course beating */
    static const double g[4]  = { 0.56, 0.28, 0.14, 0.07 };
    static const double t0[4] = { 1.45, 0.85, 0.48, 0.24 };
    double inh = 0.00045 + 0.00025 * ctrl->tension;
    for (int k = 0; k < 4; k++) {
        double n = (double)(k + 1);
        double fn = f * n * sqrt(1.0 + inh * n * n);
        double t60 = t0[k] * pm_clamp(1.15 - 0.0003 * f, 0.45, 1.25);
        pm_mode_set(&v->m_a[k], fn * (1.0 - det), t60, g[k]);
        pm_mode_set(&v->m_b[k], fn * (1.0 + det), t60, g[k] * 0.92);
    }
    v->ham_env = pm_clamp(0.16 + 0.22 * vel, 0.08, 0.42);
    v->ham_val = 0.85 + 0.15 * pm_rng_sym(rng);
    double ang = (pm_clamp(pan, -1.0, 1.0) + 1.0) * (PM_PI * 0.25);
    v->pan_l = cos(ang);
    v->pan_r = sin(ang);
    v->max_age = 2.6;
    v->active = 1;
}

static void pm_dulc_sample(PmDulcimer *d, double *out_l, double *out_r) {
    double sl = 0.0, sr = 0.0;
    const double dt = 1.0 / PM_SR;
    for (int i = 0; i < PM_NUM_DULC; i++) {
        PmDulcVoice *v = &d->v[i];
        if (!v->active) continue;
        v->age += dt;
        double exc = 0.0;
        if (v->ham_env > 1e-4) {
            exc = v->ham_val * v->ham_env;
            v->ham_env *= 0.62;
        }
        double s = 0.0;
        for (int k = 0; k < 4; k++) {
            s += pm_mode_tick(&v->m_a[k], exc) + pm_mode_tick(&v->m_b[k], exc);
        }
        if (v->age < 0.003) s *= (v->age / 0.003);
        sl += s * v->pan_l;
        sr += s * v->pan_r;
        if (v->age >= v->max_age) v->active = 0;
    }
    double fl = pm_bq_tick(&d->out_lp_l, sl);
    double fr = pm_bq_tick(&d->out_lp_r, sr);
    *out_l = tanh(fl * 2.2) * 0.72;
    *out_r = tanh(fr * 2.2) * 0.72;
}

/* ---------- 9. Kalimba (cantilever metal tines + gourd) ---------- */

typedef struct {
    int active;
    PmMode m[3];    /* cantilever beam ratios: 1.0, ~5.65-6.0, 13.4 */
    double strike_env;
    double pan_l, pan_r;
    double age, max_age;
} PmKalVoice;

typedef struct {
    PmKalVoice v[PM_NUM_KAL];
    int next_slot;
    PmBiquad gourd[2];
    PmBiquad out_lp_l, out_lp_r;
} PmKalimba;

static void pm_kal_init(PmKalimba *k) {
    memset(k, 0, sizeof(*k));
    pm_bq_set_bp(&k->gourd[0], 240.0, 3.2, 0.34);
    pm_bq_set_bp(&k->gourd[1], 490.0, 3.8, 0.22);
    pm_bq_set_lp(&k->out_lp_l, 3400.0, 0.68);
    pm_bq_set_lp(&k->out_lp_r, 3400.0, 0.68);
}

static void pm_kal_trigger(PmKalimba *k, PmRng *rng, double freq, double vel,
                           double pan, const PmControl *ctrl) {
    int slot = k->next_slot;
    k->next_slot = (k->next_slot + 1) % PM_NUM_KAL;
    PmKalVoice *v = &k->v[slot];
    memset(v, 0, sizeof(*v));

    double f = pm_clamp(freq, 220.0, 1568.0);
    double r1 = 5.65 + 0.35 * pm_rng_uni(rng);
    pm_mode_set(&v->m[0], f,       1.35 + 0.45 * (1.0 - ctrl->energy), 0.72);
    pm_mode_set(&v->m[1], f * r1,  0.095,                              0.18 * (0.6 + 0.4 * vel));
    pm_mode_set(&v->m[2], f * 13.4, 0.040,                             0.07 * vel);
    v->strike_env = pm_clamp(0.18 + 0.26 * vel, 0.10, 0.46);
    double ang = (pm_clamp(pan, -1.0, 1.0) + 1.0) * (PM_PI * 0.25);
    v->pan_l = cos(ang);
    v->pan_r = sin(ang);
    v->max_age = 2.2;
    v->active = 1;
}

static void pm_kal_sample(PmKalimba *k, double *out_l, double *out_r) {
    double sl = 0.0, sr = 0.0;
    const double dt = 1.0 / PM_SR;
    for (int i = 0; i < PM_NUM_KAL; i++) {
        PmKalVoice *v = &k->v[i];
        if (!v->active) continue;
        v->age += dt;
        double exc = 0.0;
        if (v->strike_env > 1e-4) {
            exc = v->strike_env;
            v->strike_env *= 0.48;
        }
        double s = pm_mode_tick(&v->m[0], exc)
                 + pm_mode_tick(&v->m[1], exc)
                 + pm_mode_tick(&v->m[2], exc);
        if (v->age < 0.004) s *= 0.5 - 0.5 * cos(PM_PI * (v->age / 0.004));
        sl += s * v->pan_l;
        sr += s * v->pan_r;
        if (v->age >= v->max_age) v->active = 0;
    }
    double mono = 0.5 * (sl + sr);
    double g = pm_bq_tick(&k->gourd[0], mono) + pm_bq_tick(&k->gourd[1], mono);
    *out_l = pm_bq_tick(&k->out_lp_l, tanh((sl * 1.45 + g * 0.85) * 1.15) * 0.76);
    *out_r = pm_bq_tick(&k->out_lp_r, tanh((sr * 1.45 + g * 0.85) * 1.15) * 0.76);
}

/* ---------- 10. Sympathetic resonance bank (12 dual-bank crossfaded strings) ---------- */

typedef struct {
    PmMode a[PM_SYMP_STRINGS];
    PmMode b[PM_SYMP_STRINGS];
    double pan_l[PM_SYMP_STRINGS];
    double pan_r[PM_SYMP_STRINGS];
    int active_bank;     /* 0 = a, 1 = b */
    double xfade;        /* 0 -> a, 1 -> b */
    double xfade_tgt;
    PmBiquad out_lp_l, out_lp_r;
    PmDcBlock dc_l, dc_r;
} PmSympBank;

static void pm_symp_tune_bank(PmMode bank[PM_SYMP_STRINGS], const int chord[3],
                              const double key_field[12], double energy) {
    /* Pick top 3 tonal-center pitch classes alongside the 3 chord tones */
    int key_pcs[3] = { chord[0], (chord[0] + 7) % 12, (chord[0] + 5) % 12 };
    double best[3] = { -1.0, -1.0, -1.0 };
    for (int pc = 0; pc < 12; pc++) {
        double val = key_field[pc];
        for (int k = 0; k < 3; k++) {
            if (val > best[k]) {
                for (int j = 2; j > k; j--) { best[j] = best[j - 1]; key_pcs[j] = key_pcs[j - 1]; }
                best[k] = val; key_pcs[k] = pc;
                break;
            }
        }
    }
    double t60_base = 1.6 + 1.0 * (1.0 - energy);
    for (int i = 0; i < PM_SYMP_STRINGS; i++) {
        int pc = (i < 6) ? chord[i % 3] : key_pcs[(i - 6) % 3];
        int oct = (i % 3 == 0) ? 48 : ((i < 6) ? 60 : 60 + 12 * ((i & 1) ? 1 : 0));
        double hz = 440.0 * pow(2.0, ((double)(oct + pc) - 69.0) / 12.0);
        hz = pm_clamp(hz, 123.5, 988.0);
        double peak_g = (i < 6) ? 1.10 : 0.75;
        double t60 = pm_clamp(t60_base * (1.0 - 0.00032 * hz), 0.90, 2.50);
        pm_mode_set_cont(&bank[i], hz, t60, peak_g);
    }
}

static void pm_symp_init(PmSympBank *sb) {
    memset(sb, 0, sizeof(*sb));
    int def_c[3] = { 0, 4, 7 };
    double def_k[12] = { 1, 0, 0, 0, 0.5, 0.5, 0, 0.8, 0, 0, 0, 0 };
    pm_symp_tune_bank(sb->a, def_c, def_k, 0.6);
    pm_symp_tune_bank(sb->b, def_c, def_k, 0.6);
    for (int i = 0; i < PM_SYMP_STRINGS; i++) {
        double pan = (double)i / (double)(PM_SYMP_STRINGS - 1);
        sb->pan_l[i] = cos(pan * PM_PI * 0.5);
        sb->pan_r[i] = sin(pan * PM_PI * 0.5);
    }
    pm_bq_set_lp(&sb->out_lp_l, 2200.0, 0.70);
    pm_bq_set_lp(&sb->out_lp_r, 2200.0, 0.70);
    pm_dc_init(&sb->dc_l, 0.9972);
    pm_dc_init(&sb->dc_r, 0.9972);
}

/* Smooth click-free retuning on chord change: tune inactive bank and crossfade */
static void pm_symp_retune(PmSympBank *sb, const int chord[3],
                           const double key_field[12], double energy) {
    int next = sb->active_bank ^ 1;
    pm_symp_tune_bank(next ? sb->b : sb->a, chord, key_field, energy);
    sb->active_bank = next;
    sb->xfade_tgt = (double)next;
}

static void pm_symp_sample(PmSympBank *sb, double exc_l, double exc_r,
                           double *out_l, double *out_r) {
    double exc = tanh((exc_l + exc_r) * 0.85) * 0.90;
    sb->xfade += (sb->xfade_tgt - sb->xfade) * (3.2 / PM_SR);
    double ga = 1.0 - sb->xfade;
    double gb = sb->xfade;

    double sl = 0.0, sr = 0.0;
    for (int i = 0; i < PM_SYMP_STRINGS; i++) {
        double y = ga * pm_mode_tick(&sb->a[i], exc) + gb * pm_mode_tick(&sb->b[i], exc);
        sl += y * sb->pan_l[i];
        sr += y * sb->pan_r[i];
    }
    sl = pm_bq_tick(&sb->out_lp_l, sl * 1.15);
    sr = pm_bq_tick(&sb->out_lp_r, sr * 1.15);
    *out_l = pm_dc_tick(&sb->dc_l, tanh(sl * 1.4) * 0.78);
    *out_r = pm_dc_tick(&sb->dc_r, tanh(sr * 1.4) * 0.78);
}

/* ---------- unified physical modeling engine state ---------- */

typedef struct {
    PmConfig cfg;
    PmRng rng_guitar;
    PmRng rng_sitar;
    PmRng rng_harp;
    PmRng rng_dulc;
    PmRng rng_kal;
    PmRng rng_woodwind;
    PmRng rng_brass;
    PmRng rng_bass;
    PmRng rng_perc;

    PmGuitar guitar;
    PmSitar sitar;
    PmHarp harp;
    PmDulcimer dulc;
    PmKalimba kal;
    PmSympBank symp;
    PmWoodwind woodwind;
    PmBrass brass;
    PmBass bass;
    PmPerc perc;
} PmEngine;

static void pm_engine_init(PmEngine *pm, uint64_t seed, PmConfig cfg) {
    memset(pm, 0, sizeof(*pm));
    pm->cfg = cfg;
    pm->rng_guitar.s   = pm_hash_seed(seed, 0x11a7c0de90123451ULL);
    pm->rng_sitar.s    = pm_hash_seed(seed, 0x7711aa22bb334455ULL);
    pm->rng_harp.s     = pm_hash_seed(seed, 0x8822bb33cc445566ULL);
    pm->rng_dulc.s     = pm_hash_seed(seed, 0x9933cc44dd556677ULL);
    pm->rng_kal.s      = pm_hash_seed(seed, 0xaa44dd55ee667788ULL);
    pm->rng_woodwind.s = pm_hash_seed(seed, 0x22b8d1ef81234562ULL);
    pm->rng_brass.s    = pm_hash_seed(seed, 0x33c9e2f072345673ULL);
    pm->rng_bass.s     = pm_hash_seed(seed, 0x55eb041254567895ULL);
    pm->rng_perc.s     = pm_hash_seed(seed, 0x66fc1523456789a6ULL);

    pm_guitar_init(&pm->guitar);
    pm_sitar_init(&pm->sitar);
    pm_harp_init(&pm->harp);
    pm_dulc_init(&pm->dulc);
    pm_kal_init(&pm->kal);
    pm_symp_init(&pm->symp);
    pm_woodwind_init(&pm->woodwind);
    pm_brass_init(&pm->brass);
    pm_bass_init(&pm->bass);
    pm_perc_init(&pm->perc);
}

#endif /* !WTF_NO_PM */
#endif /* WTF_PM_H */
