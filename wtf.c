/*
 * wtf.c - What the Fugue?! (1.0.0)
 * Procedural music engine driven by Plomp-Levelt consonance, coupled Kuramoto
 * oscillators, relative-interval motif memory, and FitzHugh-Nagumo dynamics.
 *
 * Build: cc -std=c99 -O2 -Wall -Wextra -Wpedantic wtf.c -lm -o wtf
 *        Add -DWTF_NO_PM to omit the physical modeling module.
 * License: WTFPL (cyberspace7)
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#include "wtf_pm.h"
#include "wtf_fugue.h"
#include "wtf_input.h"

#define WTF_VERSION   "1.0.0"
#define SR             44100
#define TAU            (2.0 * M_PI)
#define MAX_WAV_FRAMES ((uint64_t)((0xFFFFFFFFu - 36u) / 4u))
#define MAX_WAV_SECS   ((double)MAX_WAV_FRAMES / (double)SR)
#define NUM_OSC     5       /* 0:chord, 1:bass, 2:motif, 3:lead, 4:shimmer */
#define NUM_PLUCK   10      /* polyphonic FM mallet/pluck pool */
#define MOTIF_LEN   16      /* circular motif memory slots */
#define NUM_COMBS   4
#define NUM_AP      2
#define DELAY_MAX   (SR * 2)

/* ---------- deterministic PRNG (SplitMix64) ---------- */

typedef struct {
    uint64_t s;
} Rng;

static uint64_t rng_u64(Rng *r) {
    uint64_t z = (r->s += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

static double rng_uni(Rng *r) {
    return (double)(rng_u64(r) >> 11) * (1.0 / 9007199254740992.0);
}

static double rng_sym(Rng *r) {
    return rng_uni(r) * 2.0 - 1.0;
}

/* ---------- utility math ---------- */

static double clampd(double x, double lo, double hi) {
    return x < lo ? lo : (x > hi ? hi : x);
}

static double midi_hz(double midi) {
    return 440.0 * pow(2.0, (midi - 69.0) / 12.0);
}

static int pc_dist(int a, int b) {
    int d = abs(((a % 12) + 12) % 12 - ((b % 12) + 12) % 12);
    return d > 6 ? 12 - d : d;
}

static int softmax_pick(const double *scores, int n, double temp, Rng *rng) {
    double best = scores[0];
    double sum = 0.0;
    double probs[128];
    if (n <= 0) return 0;
    if (n > 128) n = 128;
    if (temp < 1e-4) temp = 1e-4;
    for (int i = 1; i < n; i++) {
        if (scores[i] > best) best = scores[i];
    }
    for (int i = 0; i < n; i++) {
        double e = exp((scores[i] - best) / temp);
        probs[i] = e;
        sum += e;
    }
    double target = rng_uni(rng) * sum;
    double acc = 0.0;
    for (int i = 0; i < n; i++) {
        acc += probs[i];
        if (acc >= target) return i;
    }
    return n - 1;
}

/* ---------- psychoacoustic consonance (Plomp-Levelt roughness) ---------- */

/*
 * Plomp-Levelt critical-band roughness across partials 1..H, averaged over
 * interval, octave compound (+12), and inversion (12 - semi).
 */
static double consonance[12];
static double interval_aff[12];

static double plomp_levelt_rough(double f1, double f2, double a1, double a2) {
    double fmin = f1 < f2 ? f1 : f2;
    double df = fabs(f2 - f1);
    double s = 0.24 / (0.021 * fmin + 19.0);
    double x = df * s;
    double amin = a1 < a2 ? a1 : a2;
    return amin * (exp(-3.5 * x) - exp(-5.75 * x));
}

static void init_psychoacoustics(void) {
    const int H = 8;
    const double f0 = 220.0;
    const double roll = 0.78;
    double dsum[12];
    double dmin = 1e9, dmax = 0.0;

    for (int semi = 0; semi < 12; semi++) {
        int shifts[3] = { semi, semi + 12, (12 - semi) % 12 };
        double ws[3]  = { 1.0,  0.45,      0.35 };
        double total = 0.0;
        for (int k = 0; k < 3; k++) {
            double f1 = f0 * pow(2.0, shifts[k] / 12.0);
            double d = 0.0;
            for (int a = 1; a <= H; a++) {
                double aa = pow(roll, (double)(a - 1));
                for (int b = 1; b <= H; b++) {
                    double ab = pow(roll, (double)(b - 1));
                    d += plomp_levelt_rough(a * f0, b * f1, aa, ab);
                }
            }
            total += ws[k] * d;
        }
        dsum[semi] = total;
        if (semi > 0) {
            if (total < dmin) dmin = total;
            if (total > dmax) dmax = total;
        }
    }

    consonance[0] = 1.0;
    for (int semi = 1; semi < 12; semi++) {
        double norm = 1.0 - (dsum[semi] - dmin) / (dmax - dmin + 1e-9);
        consonance[semi] = clampd(norm, 0.0, 1.0);
    }

    /* Overtone affinity between consecutive roots (unison lowered so harmony moves). */
    for (int semi = 0; semi < 12; semi++) {
        int s_inv = (12 - semi) % 12;
        interval_aff[semi] = 0.60 * consonance[semi] + 0.40 * consonance[s_inv];
    }
    interval_aff[0] = 0.25;
}

/* ---------- synthesis voices ---------- */

typedef struct {
    int active;
    double freq;
    double phase_c;
    double phase_m;
    double mod_ratio;
    double mod_idx0;
    double mod_decay;
    double amp;
    double env;
    double age;
    double attack;
    double decay;
    double pan_l;
    double pan_r;
} PluckVoice;

typedef struct {
    double freq;
    double target_freq;
    double phase1;
    double phase2;
    double amp;
    double target_amp;
    double env;
    double slide_rate;
} BassVoice;

typedef struct {
    double freq[3];
    double target_freq[3];
    double phase_a[3];
    double phase_b[3];
    double amp;
    double lfo_phase;
    double lpf[2];
} PadVoice;

typedef struct {
    double freq;
    double target_freq;
    double phase_c;
    double phase_m;
    double env;
    double amp;
    double age;
    double decay;
    double vib_phase;
    double mod_idx;
} LeadVoice;

typedef struct {
    double phase;
    double freq;
    double end_freq;
    double env;
    double amp;
    double pitch_decay;
    double amp_decay;
    double noise_lp;
    double is_tick;
} PulseVoice;

/* ---------- stereo space (bounded Schroeder reverb + ping-pong echo) ---------- */

typedef struct {
    float buf[NUM_COMBS][2000];
    int len[NUM_COMBS];
    int idx[NUM_COMBS];
    float lp[NUM_COMBS];

    float ap_buf[NUM_AP][600];
    int ap_len[NUM_AP];
    int ap_idx[NUM_AP];

    float dly_l[DELAY_MAX];
    float dly_r[DELAY_MAX];
    int dly_len_l;
    int dly_len_r;
    int dly_idx;
    float dly_lp_l;
    float dly_lp_r;
} SpaceFX;

static void space_init(SpaceFX *fx, double bpm) {
    static const int cl[NUM_COMBS] = {1557, 1617, 1491, 1422};
    static const int al[NUM_AP]    = {225, 556};
    memset(fx, 0, sizeof(*fx));
    for (int i = 0; i < NUM_COMBS; i++) fx->len[i] = cl[i];
    for (int i = 0; i < NUM_AP; i++)    fx->ap_len[i] = al[i];

    /* Tempo-coupled stereo delay (3/4 and 1 beat) */
    double beat_s = 60.0 / clampd(bpm, 40.0, 200.0);
    int dl = (int)(beat_s * 0.75 * SR);
    int dr = (int)(beat_s * 1.00 * SR);
    fx->dly_len_l = (dl < 200) ? 200 : (dl >= DELAY_MAX ? DELAY_MAX - 1 : dl);
    fx->dly_len_r = (dr < 200) ? 200 : (dr >= DELAY_MAX ? DELAY_MAX - 1 : dr);
}

static void space_process(SpaceFX *fx, double in_l, double in_r,
                          double echo_send, double rev_send,
                          double damp, double *out_l, double *out_r) {
    /* Ping-pong echo with lowpass damping */
    int rl = fx->dly_idx - fx->dly_len_l;
    if (rl < 0) rl += DELAY_MAX;
    int rr = fx->dly_idx - fx->dly_len_r;
    if (rr < 0) rr += DELAY_MAX;
    float el = fx->dly_l[rl];
    float er = fx->dly_r[rr];

    fx->dly_lp_l += (float)(0.25 * (el - fx->dly_lp_l));
    fx->dly_lp_r += (float)(0.25 * (er - fx->dly_lp_r));

    float fb = 0.42f;
    fx->dly_l[fx->dly_idx] = (float)(in_l * echo_send) + fx->dly_lp_r * fb;
    fx->dly_r[fx->dly_idx] = (float)(in_r * echo_send) + fx->dly_lp_l * fb;
    fx->dly_idx = (fx->dly_idx + 1) % DELAY_MAX;

    /* Schroeder reverb tank */
    float x = (float)(0.5 * (in_l + in_r) * rev_send + 0.25 * (fx->dly_lp_l + fx->dly_lp_r));
    float sum_l = 0.0f, sum_r = 0.0f;
    for (int i = 0; i < NUM_COMBS; i++) {
        float y = fx->buf[i][fx->idx[i]];
        fx->lp[i] = y * (float)(1.0 - damp) + fx->lp[i] * (float)damp;
        fx->buf[i][fx->idx[i]] = x + fx->lp[i] * 0.80f;
        fx->idx[i] = (fx->idx[i] + 1) % fx->len[i];
        if (i & 1) sum_r += y;
        else       sum_l += y;
    }
    for (int i = 0; i < NUM_AP; i++) {
        float bl = fx->ap_buf[i][fx->ap_idx[i]];
        float target = (i == 0) ? sum_l : sum_r;
        float out = -0.5f * target + bl;
        fx->ap_buf[i][fx->ap_idx[i]] = target + 0.5f * out;
        fx->ap_idx[i] = (fx->ap_idx[i] + 1) % fx->ap_len[i];
        if (i == 0) sum_l = out;
        else        sum_r = out;
    }

    *out_l = (double)(0.42f * fx->dly_lp_l + 0.36f * sum_l - 0.12f * sum_r);
    *out_r = (double)(0.42f * fx->dly_lp_r + 0.36f * sum_r - 0.12f * sum_l);
}

/* ---------- engine parameters and dynamic state ---------- */

typedef struct {
    uint64_t seed;
    double duration;
    double bpm;
    double energy_drive;    /* 0..1 */
    double chaos;           /* 0..1 */
    double rhythm_complex;  /* 0..1 */
    const char *out_path;
    const char *log_path;
    const char *seed_file;
    const char *input_path;
    double input_strength;  /* 0..1 */
    int trace_hash;
    FugueConfig fugue;
#ifndef WTF_NO_PM
    PmConfig pm_cfg;
#endif
} Params;

typedef struct {
    int valid;
    int rel_semi;       /* relative to chord root (transposes with chord root) */
    double strength;    /* decayed echo presence 0..1 */
    double vel;         /* rhythmic velocity echo */
    double fatigue;     /* grows on verbatim repeats -> drives mutation */
    int hits;
} MotifSlot;

typedef struct {
    Rng rng;
    Params p;

    /* Harmonic state */
    int chord[3];       /* chord[0] is harmonic root pitch class */
    int chord_midi[3];  /* voiced pad MIDI notes for smooth voice-leading */
    int prev_root;
    double pc_fatigue[12];
    double root_fatigue[12];
    double key_field[12];
    double tension;         /* 0..1 harmonic tension */
    double chord_age;       /* seconds since last change */
    int chord_changes;
    uint64_t rooted_seen[27]; /* 12*144=1728 bits for (r, sorted(a,b)) */
    uint64_t pcset_seen[4];   /* C(12,3)=220 bits for unordered 3-PC sets */
    int rooted_unique;
    int pcset_unique;
    int prev_pcset_id;
    int pcset_changes;
    int repeat_chords;
    int key_dom_ticks[12];
    int key_dom_total;

    /* Coupled phase oscillators (Kuramoto + integrate-and-fire) */
    double theta_ref;
    double theta[NUM_OSC];
    double ratio[NUM_OSC];
    double osc_fatigue[NUM_OSC];
    int64_t last_wrap[NUM_OSC];
    int motif_step;
    int motif_hits_total;
    int motif_repeats;
    int motif_mutations;

    /* Melodic state */
    int motif_pitch;
    double motif_vel_p;     /* pitch momentum */
    int lead_pitch;
    double lead_vel_p;
    double midi_fatigue[128];
    MotifSlot motif[MOTIF_LEN];
    int notes_fired;
    int pulse_hits;

    /* Slow macro dynamics (FitzHugh-Nagumo relaxation oscillator: v <-> w) */
    double energy;
    double fhn_v;
    double macro_fatigue;
    double recent_density;

    /* Voices & space */
    PluckVoice plucks[NUM_PLUCK];
    BassVoice bass;
    PadVoice pad;
    LeadVoice lead;
    PulseVoice thump;
    PulseVoice tick;
    SpaceFX fx;

    /* DC blocker & diagnostics */
    double dc_x[2], dc_y[2];
    double t;
    uint64_t event_hash;
    FILE *logf;
    FugueEngine fugue;
#ifndef WTF_NO_PM
    PmEngine pm;
    double pm_sync;
    double pm_last_motif_fat;
    int pm_sitar_slot;
#endif
} Engine;

static void trace_mix_u64(Engine *e, uint64_t v) {
    uint64_t h = e->event_hash;
    h ^= v;
    h *= 1099511628211ULL;
    e->event_hash = h;
}

static int triad_pcset_id(int a, int b, int c) {
    int x = ((a % 12) + 12) % 12;
    int y = ((b % 12) + 12) % 12;
    int z = ((c % 12) + 12) % 12;
    int t;
    if (x > y) { t = x; x = y; y = t; }
    if (y > z) { t = y; y = z; z = t; }
    if (x > y) { t = x; x = y; y = t; }
    return (z * (z - 1) * (z - 2)) / 6 + (y * (y - 1)) / 2 + x;
}

static void record_harmony_vocab(Engine *e, const int nc[3], int is_transition) {
    int r = ((nc[0] % 12) + 12) % 12;
    int a = ((nc[1] % 12) + 12) % 12;
    int b = ((nc[2] % 12) + 12) % 12;
    if (a > b) { int t = a; a = b; b = t; }
    int rid = r * 144 + a * 12 + b;
    int rw = rid >> 6, rb = rid & 63;
    int was_seen = (int)((e->rooted_seen[rw] >> rb) & 1ULL);
    if (!was_seen) {
        e->rooted_seen[rw] |= (1ULL << rb);
        e->rooted_unique++;
    } else if (is_transition) {
        e->repeat_chords++;
    }

    int pid = triad_pcset_id(r, a, b);
    int pw = pid >> 6, pb = pid & 63;
    if (!((e->pcset_seen[pw] >> pb) & 1ULL)) {
        e->pcset_seen[pw] |= (1ULL << pb);
        e->pcset_unique++;
    }
    if (is_transition && pid != e->prev_pcset_id) {
        e->pcset_changes++;
    }
    e->prev_pcset_id = pid;
}

#ifndef WTF_NO_PM
static PmControl pm_make_ctrl(const Engine *e) {
    PmControl c;
    c.energy    = e->energy;
    c.tension   = e->tension;
    c.motif_mom = clampd(fabs(e->motif_vel_p) / 10.0, 0.0, 1.0);
    c.lead_mom  = clampd(fabs(e->lead_vel_p) / 10.0, 0.0, 1.0);
    c.sync      = e->pm_sync;
    c.bpm       = e->p.bpm;
    return c;
}
#endif

/* ---------- chord voicing with smooth voice-leading ---------- */

static int nearest_in_range(int pc, int ref_midi, int lo, int hi) {
    int best = lo;
    int best_d = 999;
    for (int m = lo; m <= hi; m++) {
        if ((m % 12) == pc) {
            int d = abs(m - ref_midi);
            if (d < best_d) {
                best_d = d;
                best = m;
            }
        }
    }
    return best;
}

static void apply_chord_voicing(Engine *e, const int new_chord[3]) {
    e->prev_root = e->chord[0];
    for (int i = 0; i < 3; i++) e->chord[i] = new_chord[i];

    /* Warm pad tones (C3..G4) */
    int used[3] = {0, 0, 0};
    int next_midi[3] = {0, 0, 0};
    for (int i = 0; i < 3; i++) {
        /* Try to assign each new pc to closest existing pad voice */
        int best_v = -1, best_d = 999, best_m = 60;
        for (int v = 0; v < 3; v++) {
            if (used[v]) continue;
            int lo = (v == 0) ? 48 : ((v == 1) ? 52 : 55);
            int hi = (v == 0) ? 62 : ((v == 1) ? 67 : 72);
            int m = nearest_in_range(new_chord[i], e->chord_midi[v], lo, hi);
            int d = abs(m - e->chord_midi[v]);
            if (d < best_d) {
                best_d = d;
                best_v = v;
                best_m = m;
            }
        }
        if (best_v < 0) best_v = i;
        used[best_v] = 1;
        next_midi[best_v] = best_m;
    }
    for (int v = 0; v < 3; v++) {
        e->chord_midi[v] = next_midi[v];
        e->pad.target_freq[v] = midi_hz((double)next_midi[v]);
    }

    /* Update bass target (octave 2: E2..E3 range, smooth jump minimization) */
    int cur_bass = (int)llround(69.0 + 12.0 * log2(e->bass.target_freq / 440.0));
    int new_bass = nearest_in_range(new_chord[0], cur_bass, 36, 52);
    e->bass.target_freq = midi_hz((double)new_bass);
}

/* ---------- key field & harmonic evolution ---------- */

static void reinforce_key(Engine *e, int pc, double amount) {
    pc = ((pc % 12) + 12) % 12;
    e->key_field[pc] += amount;
    /* Acoustic harmonic halo: prime 5th and 4th */
    e->key_field[(pc + 7) % 12] += amount * 0.28;
    e->key_field[(pc + 5) % 12] += amount * 0.18;
}

static void step_harmony(Engine *e) {
    /* Normalize key_field for fair dot product */
    double ksum = 1e-6;
    for (int i = 0; i < 12; i++) ksum += e->key_field[i];

    /* Evaluate all 660 triads (r, a, b) with r in 0..11, a < b, a != r, b != r. */
    int best_c[12][3];
    double best_s[12];
    for (int r = 0; r < 12; r++) best_s[r] = -1e9;

    /* Tension modulates preference between pure consonance and color tones */
    double w_cons = 3.20 - 0.75 * e->tension;
    double w_vl   = 0.38;
    double w_key  = 4.80 - 1.60 * e->p.chaos;
    double w_fat  = 0.88 + 0.65 * e->p.chaos;
    double w_prog = 0.80;

    for (int r = 0; r < 12; r++) {
        double r_aff = interval_aff[((r - e->chord[0]) + 12) % 12];
        double r_fat = e->root_fatigue[r] + 0.35 * e->pc_fatigue[r];
        double r_key = e->key_field[r] / ksum;

        for (int a = 0; a < 12; a++) {
            if (a == r) continue;
            double c_ra = consonance[((a - r) + 12) % 12];
            double a_key = e->key_field[a] / ksum;
            double a_fat = e->pc_fatigue[a];
            for (int b = a + 1; b < 12; b++) {
                if (b == r) continue;
                double c_rb = consonance[((b - r) + 12) % 12];
                double c_ab = consonance[((b - a) + 12) % 12];
                /* Penalize semitone rubs (m2 < 0.18) */
                double min_c = c_ra < c_rb ? c_ra : c_rb;
                if (c_ab < min_c) min_c = c_ab;
                double cons = (0.40 * c_ra + 0.40 * c_rb + 0.20 * c_ab)
                            - (min_c < 0.18 ? (0.18 - min_c) * (6.5 - 2.0 * e->p.chaos) : 0.0);

                /* Voice-leading efficiency (shared tones cost 0) */
                double vl = 0.0;
                int cand[3] = {r, a, b};
                for (int i = 0; i < 3; i++) {
                    int md = 12;
                    for (int j = 0; j < 3; j++) {
                        int d = pc_dist(cand[i], e->chord[j]);
                        if (d < md) md = d;
                    }
                    vl += (double)md;
                }

                double key_s = (1.35 * r_key + a_key + (e->key_field[b] / ksum));
                double fat_s = 1.40 * r_fat + 0.30 * (a_fat + e->pc_fatigue[b]);

                /* Avoid stagnating on exact same triad once it has lingered */
                int same = (r == e->chord[0] &&
                            ((a == e->chord[1] && b == e->chord[2]) ||
                             (a == e->chord[2] && b == e->chord[1])));
                double stay_pen = same ? (0.95 + 0.35 * e->chord_age) : 0.0;

                double score = w_cons * cons
                             - w_vl * vl
                             + w_key * key_s
                             + w_prog * r_aff
                             - w_fat * fat_s
                             - stay_pen;

                if (score > best_s[r]) {
                    best_s[r] = score;
                    best_c[r][0] = r;
                    best_c[r][1] = a;
                    best_c[r][2] = b;
                }
            }
        }
    }

    double temp = 0.18 + 0.52 * e->p.chaos + 0.12 * e->energy;
    int pick_r = softmax_pick(best_s, 12, temp, &e->rng);
    int nc[3] = {best_c[pick_r][0], best_c[pick_r][1], best_c[pick_r][2]};

    /* Triad consonance (Sethares scale ~0.62..0.79) */
    double c01 = consonance[((nc[1] - nc[0]) + 12) % 12];
    double c02 = consonance[((nc[2] - nc[0]) + 12) % 12];
    double c12 = consonance[((nc[2] - nc[1]) + 12) % 12];
    double avg_c = 0.40 * c01 + 0.40 * c02 + 0.20 * c12;
    double new_tens = clampd((0.77 - avg_c) * 2.8, 0.0, 1.0);
    /* Tension release nudges energy upward */
    if (e->tension > 0.30 && new_tens < 0.18) {
        e->fhn_v = clampd(e->fhn_v + 0.16, -2.0, 2.0);
    }
    e->tension = clampd(0.42 * e->tension + 0.58 * new_tens, 0.0, 1.0);

    apply_chord_voicing(e, nc);
    e->chord_age = 0.0;
    e->chord_changes++;
    record_harmony_vocab(e, nc, 1);

    /* Moderate fatigue so home chords recover and cycle */
    e->root_fatigue[nc[0]] = clampd(e->root_fatigue[nc[0]] + 0.48, 0.0, 2.2);
    for (int i = 0; i < 3; i++) {
        e->pc_fatigue[nc[i]] = clampd(e->pc_fatigue[nc[i]] + (i == 0 ? 0.22 : 0.14), 0.0, 2.0);
        reinforce_key(e, nc[i], i == 0 ? 0.45 : 0.18);
    }

    /* Retrigger soft bass swell on harmonic root change */
    e->bass.env = clampd(e->bass.env + 0.55 + 0.30 * e->energy, 0.0, 1.0);
    e->bass.target_amp = 0.22 + 0.14 * e->energy;

    trace_mix_u64(e, 0xC001ULL ^ ((uint64_t)nc[0] << 16) ^ ((uint64_t)nc[1] << 8) ^ (uint64_t)nc[2]);
    trace_mix_u64(e, (uint64_t)llround(e->t * 1000.0));

#ifndef WTF_NO_PM
    if (e->pm.cfg.physical_bass > 0.0) {
        PmControl pc = pm_make_ctrl(e);
        pm_bass_trigger(&e->pm.bass, &e->pm.rng_bass, e->bass.target_freq,
                        0.45 + 0.35 * e->energy, &pc);
    }
    if (e->pm.cfg.brass > 0.0) {
        int bm = e->chord_midi[1];
        double bv = clampd(0.28 + 0.42 * e->energy + 0.24 * e->tension, 0.18, 0.88);
        pm_brass_accent(&e->pm.brass, midi_hz((double)bm), bv,
                        1.4 + 1.0 * (1.0 - e->energy));
    }
    if (e->pm.cfg.harp > 0.0) {
        PmControl pc = pm_make_ctrl(e);
        pm_harp_damp_all(&e->pm.harp);
        for (int hv = 0; hv < 3; hv++) {
            double hpan = (hv == 0) ? -0.35 : (hv == 1 ? 0.05 : 0.42);
            double hvel = clampd(0.32 + 0.30 * e->energy - 0.05 * hv, 0.18, 0.72);
            pm_harp_trigger(&e->pm.harp, &e->pm.rng_harp,
                            midi_hz((double)e->chord_midi[hv] + 12.0 * (hv == 2 ? 1.0 : 0.0)),
                            hvel, hpan, &pc);
        }
    }
    if (e->pm.cfg.sympathetic > 0.0) {
        pm_symp_retune(&e->pm.symp, e->chord, e->key_field, e->energy);
    }
#endif

    if (e->logf) {
        static const char *names[12] = {
            "C","C#","D","Eb","E","F","F#","G","Ab","A","Bb","B"
        };
        /* Dominant key estimate = max key_field bin */
        int key_pc = 0;
        for (int i = 1; i < 12; i++) {
            if (e->key_field[i] > e->key_field[key_pc]) key_pc = i;
        }
        fprintf(e->logf,
                "%.3f,CHORD,%s,%s-%s-%s,key=%s,E=%.3f,F=%.3f,T=%.3f\n",
                e->t, names[nc[0]], names[nc[0]], names[nc[1]], names[nc[2]],
                names[key_pc], e->energy, e->macro_fatigue, e->tension);
    }
}

/* ---------- trigger voices ---------- */

static void trigger_pluck(Engine *e, int midi, double vel, double bright, double pan) {
    int slot = 0;
    double lowest = 1e9;
    for (int i = 0; i < NUM_PLUCK; i++) {
        if (!e->plucks[i].active) { slot = i; break; }
        if (e->plucks[i].env < lowest) { lowest = e->plucks[i].env; slot = i; }
    }
    PluckVoice *v = &e->plucks[slot];
    v->active = 1;
    v->freq = midi_hz((double)midi);
    v->phase_c = 0.0;
    v->phase_m = 0.0;
    /* Integer FM carrier:modulator ratios (2:1, 1:1, 3:1). */
    double rr = rng_uni(&e->rng);
    v->mod_ratio = (rr < 0.60) ? 2.0 : ((rr < 0.85) ? 1.0 : 3.0);
    v->mod_idx0 = 0.65 + 2.05 * bright * vel;
    v->mod_decay = 0.11 + 0.30 * (1.0 - 0.45 * bright);
    v->amp = (0.14 + 0.14 * vel) * (0.75 + 0.35 * e->energy);
    v->env = 0.0;
    v->age = 0.0;
    v->attack = 0.004 + 0.006 * (1.0 - vel);
    v->decay = 0.45 + 0.95 * (1.0 - 0.45 * e->energy) + 0.25 * rng_uni(&e->rng);
    double ang = (clampd(pan, -1.0, 1.0) + 1.0) * (M_PI * 0.25);
    v->pan_l = cos(ang);
    v->pan_r = sin(ang);
#ifndef WTF_NO_PM
    if (e->pm.cfg.guitar > 0.0) {
        PmControl pc = pm_make_ctrl(e);
        pm_guitar_trigger(&e->pm.guitar, &e->pm.rng_guitar, slot, v->freq,
                          vel, bright, v->pan_l, v->pan_r, v->decay,
                          e->pm_last_motif_fat, &pc);
    }
#endif
}

static void trigger_lead(Engine *e, int midi, double vel) {
    e->lead.target_freq = midi_hz((double)midi);
    if (e->lead.freq < 40.0) e->lead.freq = e->lead.target_freq;
    e->lead.age = 0.0;
    e->lead.amp = 0.11 + 0.12 * vel;
    e->lead.decay = 1.1 + 1.2 * (1.0 - 0.4 * e->energy);
    e->lead.mod_idx = 0.18 + 0.55 * vel * e->energy;
    e->lead.env = clampd(e->lead.env + 0.65, 0.0, 1.0);
    trace_mix_u64(e, 0x1EADULL ^ ((uint64_t)midi << 8) ^ (uint64_t)llround(vel * 100.0));
#ifndef WTF_NO_PM
    if (e->pm.cfg.brass > 0.0 && vel > 0.55 && e->tension > 0.20) {
        double bm = (double)(midi > 74 ? midi - 12 : midi);
        pm_brass_accent(&e->pm.brass, midi_hz(bm), vel * 0.72, e->lead.decay * 0.92);
    }
    if (e->pm.cfg.sitar > 0.0) {
        PmControl pc = pm_make_ctrl(e);
        double sf = midi_hz((double)(midi > 79 ? midi - 12 : midi));
        pm_sitar_trigger(&e->pm.sitar, &e->pm.rng_sitar, e->pm_sitar_slot,
                         sf, vel, 0.56, 0.82, &pc);
        e->pm_sitar_slot = (e->pm_sitar_slot + 1) % PM_NUM_SITAR;
    }
    if (e->pm.cfg.kalimba > 0.0) {
        PmControl pc = pm_make_ctrl(e);
        double kpan = clampd(((midi - 72.0) / 14.0) * 0.55 - 0.18, -0.75, 0.75);
        pm_kal_trigger(&e->pm.kal, &e->pm.rng_kal, midi_hz((double)midi),
                       vel * 0.88, kpan, &pc);
    }
#endif
}

static void trigger_pulse(PulseVoice *pv, double f_start, double f_end,
                          double amp, double pdec, double adec, double is_tick) {
    pv->freq = f_start;
    pv->end_freq = f_end;
    pv->phase = 0.0;
    pv->amp = amp;
    pv->env = 1.0;
    pv->pitch_decay = pdec;
    pv->amp_decay = adec;
    pv->is_tick = is_tick;
}

/* ---------- melodic scoring & motif feedback ---------- */

static int choose_melody_pitch(Engine *e, int lo_midi, int hi_midi,
                               int prev_midi, double prev_vel_p,
                               int use_motif, int slot, int opposite_to_motif,
                               int *out_matched_motif) {
    double ksum = 1e-6;
    for (int i = 0; i < 12; i++) ksum += e->key_field[i];

    double scores[48];
    int n = hi_midi - lo_midi + 1;
    if (n > 48) n = 48;

    MotifSlot *ms = &e->motif[slot % MOTIF_LEN];
    MotifSlot *ms_half = &e->motif[(slot + MOTIF_LEN / 2) % MOTIF_LEN];
    int motif_pc = ms->valid ? (((e->chord[0] + ms->rel_semi) % 12) + 12) % 12 : -1;
    int half_pc  = ms_half->valid ? (((e->chord[0] + ms_half->rel_semi) % 12) + 12) % 12 : -1;

    for (int i = 0; i < n; i++) {
        int m = lo_midi + i;
        int pc = m % 12;

        /* 1. Harmonic compatibility with current chord (Plomp-Levelt) */
        double c_sum = 0.0;
        for (int k = 0; k < 3; k++) {
            double w = (k == 0) ? 0.50 : 0.25;
            c_sum += w * consonance[((pc - e->chord[k]) + 12) % 12];
        }
        int is_chord_tone = (pc == e->chord[0] || pc == e->chord[1] || pc == e->chord[2]);

        /* 2. Emergent tonal center affinity */
        double key_s = e->key_field[pc] / ksum;

        /* 3. Pitch proximity & momentum (gap-fill preference after leaps) */
        int step = m - prev_midi;
        int astep = abs(step);
        double prox = 0.0;
        if (astep == 0)      prox = -0.35; /* avoid stuck single-note drone */
        else if (astep <= 2) prox = 0.85;  /* stepwise motion favored */
        else if (astep <= 4) prox = 0.55;
        else if (astep <= 7) prox = 0.25;
        else                 prox = -0.18 * (astep - 7);

        /* Momentum with gap-fill: large leaps tend to reverse direction */
        double mom = 0.0;
        if (fabs(prev_vel_p) > 4.5 && step * prev_vel_p < 0) mom += 0.45;
        else if (fabs(prev_vel_p) <= 3.0 && step * prev_vel_p > 0) mom += 0.20;

        /* Contrary motion hint for lead voice */
        if (opposite_to_motif && step * e->motif_vel_p < 0) mom += 0.38;

        /* Register centering gravity */
        double center = 0.5 * (lo_midi + hi_midi);
        double reg_pen = 0.025 * (m - center) * (m - center);

        /* 4. Motif echo feedback (relative to chord root) */
        double echo = 0.0;
        if (use_motif && ms->valid) {
            double eff = ms->strength * (1.0 - 0.68 * clampd(ms->fatigue, 0.0, 1.0));
            if (pc == motif_pc) echo += 2.35 * eff;
            else if (pc_dist(pc, motif_pc) <= 2 && is_chord_tone) echo += 0.55 * eff;
        }
        if (use_motif && ms_half->valid) {
            /* Half-phrase call/response symmetry */
            double eff_h = ms_half->strength * (1.0 - 0.7 * clampd(ms_half->fatigue, 0.0, 1.0));
            if (pc == half_pc) echo += 0.65 * eff_h;
        }

        /* 5. Local pitch fatigue */
        double fat = 1.25 * e->midi_fatigue[m] + 0.35 * e->pc_fatigue[pc];

        double cp = 0.0;
        if (e->p.fugue.enabled) {
            cp = fg_counterpoint_bonus(&e->fugue, use_motif ? 0 : 1, m, prev_midi, consonance);
        }

        scores[i] = 2.6 * c_sum
                  + (is_chord_tone ? 0.55 : 0.0)
                  + 2.4 * key_s
                  + prox
                  + mom
                  + echo
                  + cp
                  - reg_pen
                  - fat;
    }

    double temp = 0.28 + 0.85 * e->p.chaos + 0.15 * e->tension;
    int pick = lo_midi + softmax_pick(scores, n, temp, &e->rng);

    if (out_matched_motif) {
        *out_matched_motif = (use_motif && ms->valid && (pick % 12) == motif_pc);
    }
    return pick;
}

static void on_motif_step(Engine *e) {
    int slot = e->motif_step % MOTIF_LEN;
    MotifSlot *ms = &e->motif[slot];

    /* Decay motif memory */
    for (int i = 0; i < MOTIF_LEN; i++) {
        e->motif[i].strength *= 0.985;
        e->motif[i].fatigue *= 0.955;
        if (e->motif[i].strength < 0.03) e->motif[i].valid = 0;
    }

    /* Integrate-and-fire gating: rests and rhythmic phrasing emerge here */
    double mem_boost = ms->valid ? 0.36 * ms->strength * (1.0 - 0.55 * clampd(ms->fatigue, 0.0, 1.0)) : 0.0;
    double accent = (slot % 4 == 0) ? 0.16 : ((slot % 2 == 0) ? 0.05 : -0.04);
    double drive = 0.24 + 0.58 * e->energy + mem_boost + accent
                 + 0.18 * rng_sym(&e->rng)
                 - 0.72 * e->osc_fatigue[2];

    if (drive > 0.68) {
        int matched = 0;
        int midi = choose_melody_pitch(e, 55, 81, e->motif_pitch, e->motif_vel_p,
                                       1, slot, 0, &matched);
        double vel = clampd(0.45 + 0.42 * e->energy + 0.18 * (ms->valid ? ms->vel : 0.4)
                            + 0.10 * rng_sym(&e->rng), 0.20, 1.0);
        double bright = clampd(0.25 + 0.65 * e->energy + 0.18 * e->tension, 0.1, 1.0);
        double pan = clampd(((midi - 68.0) / 18.0) * 0.65 + 0.18 * sin(e->t * 0.23), -0.8, 0.8);

        int fg_busy = fg_voice_delivering(&e->fugue, 0, e->t);
        if (!fg_busy) {
#ifndef WTF_NO_PM
            e->pm_last_motif_fat = ms->valid ? clampd(ms->fatigue, 0.0, 1.5) : 0.0;
#endif
            trigger_pluck(e, midi, vel, bright, pan);
#ifndef WTF_NO_PM
            {
                PmControl pctrl = pm_make_ctrl(e);
                if (e->pm.cfg.sitar > 0.0 && matched) {
                    double sf = midi_hz((double)(midi > 76 ? midi - 12 : midi));
                    pm_sitar_trigger(&e->pm.sitar, &e->pm.rng_sitar, e->pm_sitar_slot,
                                     sf, vel * 0.72, 0.62, 0.78, &pctrl);
                    e->pm_sitar_slot = (e->pm_sitar_slot + 1) % PM_NUM_SITAR;
                }
                if (e->pm.cfg.harp > 0.0 && (slot % 2 == 0)) {
                    pm_harp_trigger(&e->pm.harp, &e->pm.rng_harp, midi_hz((double)midi),
                                    vel * 0.65, -pan * 0.6, &pctrl);
                }
                if (e->pm.cfg.dulcimer > 0.0 && (vel > 0.58 || slot % 4 == 0)) {
                    pm_dulc_trigger(&e->pm.dulc, &e->pm.rng_dulc, midi_hz((double)midi),
                                    vel * 0.78, pan * 0.7, &pctrl);
                }
                if (e->pm.cfg.kalimba > 0.0 && (matched || slot % 4 == 2)) {
                    double km = (double)(midi < 64 ? midi + 12 : midi);
                    pm_kal_trigger(&e->pm.kal, &e->pm.rng_kal, midi_hz(km),
                                   vel * 0.80, -pan * 0.5, &pctrl);
                }
            }
#endif
            trace_mix_u64(e, 0x4071ULL ^ ((uint64_t)midi << 12) ^ ((uint64_t)slot << 4) ^ (uint64_t)matched);
            trace_mix_u64(e, (uint64_t)llround(e->t * 1000.0));
        }

        /* Update melodic momentum */
        e->motif_vel_p = 0.55 * e->motif_vel_p + 0.45 * (double)(midi - e->motif_pitch);
        e->motif_pitch = midi;

        /* Update motif memory (reinforce on match, mutate on fatigue) */
        int rel = ((midi - e->chord[0]) % 12 + 12) % 12;
        if (ms->valid && matched) {
            ms->strength = clampd(ms->strength + 0.22, 0.0, 1.0);
            ms->vel = 0.7 * ms->vel + 0.3 * vel;
            ms->fatigue = clampd(ms->fatigue + 0.24, 0.0, 1.5);
            ms->hits++;
            e->motif_repeats++;
        } else {
            if (ms->valid) e->motif_mutations++;
            ms->valid = 1;
            ms->rel_semi = rel;
            ms->strength = 0.62 + 0.22 * vel;
            ms->vel = vel;
            ms->fatigue = 0.08;
            ms->hits = 1;
        }

        e->motif_hits_total++;
        e->notes_fired++;
        e->recent_density += 1.0;
        e->midi_fatigue[midi] = clampd(e->midi_fatigue[midi] + 0.75, 0.0, 2.5);
        e->pc_fatigue[midi % 12] = clampd(e->pc_fatigue[midi % 12] + 0.16, 0.0, 2.5);
        e->osc_fatigue[2] = clampd(e->osc_fatigue[2] + 0.42, 0.0, 1.8);
        reinforce_key(e, midi % 12, 0.09);

        if (e->logf) {
            fprintf(e->logf, "%.3f,MOTIF,midi=%d,slot=%d,rel=%d,%s,vel=%.2f\n",
                    e->t, midi, slot, rel, matched ? "ECHO" : "NEW", vel);
        }
        if (e->p.fugue.enabled) {
            e->fugue.v[0].vel_p = e->motif_vel_p;
            fg_observe_motif(&e->fugue, midi, e->t, vel, e->chord[0], slot, matched);
            fg_observe_counter_voice(&e->fugue, 0, midi, e->t, vel, e->chord[0], consonance, e->logf);
        }
    }

    e->motif_step++;
}

static void on_lead_step(Engine *e) {
    double drive = 0.32 + 0.56 * e->energy + 0.20 * e->tension
                 + 0.18 * rng_sym(&e->rng) - 0.85 * e->osc_fatigue[3];
    if (drive > 0.54) {
        int matched = 0;
        int midi = choose_melody_pitch(e, 60, 86, e->lead_pitch, e->lead_vel_p,
                                       0, e->motif_step, 1, &matched);
        double vel = clampd(0.35 + 0.50 * e->energy + 0.15 * rng_sym(&e->rng), 0.2, 0.95);
        if (!fg_voice_delivering(&e->fugue, 1, e->t)) {
            trigger_lead(e, midi, vel);
        }
        e->lead_vel_p = 0.5 * e->lead_vel_p + 0.5 * (double)(midi - e->lead_pitch);
        e->lead_pitch = midi;
        e->notes_fired++;
        e->recent_density += 0.8;
        e->midi_fatigue[midi] = clampd(e->midi_fatigue[midi] + 0.65, 0.0, 2.5);
        e->osc_fatigue[3] = clampd(e->osc_fatigue[3] + 0.68, 0.0, 1.8);
        reinforce_key(e, midi % 12, 0.08);
        if (e->p.fugue.enabled) {
            e->fugue.v[1].vel_p = e->lead_vel_p;
            fg_observe_counter_voice(&e->fugue, 1, midi, e->t, vel, e->chord[0], consonance, e->logf);
        }
    }
}

static void on_bass_step(Engine *e) {
    double drive = 0.45 + 0.45 * e->energy + 0.15 * rng_sym(&e->rng) - 0.75 * e->osc_fatigue[1];
    if (drive > 0.42) {
        /* Occasionally touch the 5th of the current chord */
        int use_fifth = (e->energy > 0.45 && rng_uni(&e->rng) < 0.28 + 0.18 * e->p.chaos);
        int pc = use_fifth ? e->chord[2] : e->chord[0];
        int cur = (int)llround(69.0 + 12.0 * log2(e->bass.target_freq / 440.0));
        int m = nearest_in_range(pc, cur, 36, 52);
        e->bass.target_freq = midi_hz((double)m);
        e->bass.env = clampd(e->bass.env + 0.50 + 0.35 * e->energy, 0.0, 1.0);
        e->bass.target_amp = 0.22 + 0.14 * e->energy;
        e->osc_fatigue[1] = clampd(e->osc_fatigue[1] + 0.46, 0.0, 1.5);
        trace_mix_u64(e, 0xBA55ULL ^ ((uint64_t)m << 8) ^ (uint64_t)llround(e->t * 1000.0));

#ifndef WTF_NO_PM
        if (e->pm.cfg.physical_bass > 0.0) {
            PmControl pc = pm_make_ctrl(e);
            pm_bass_trigger(&e->pm.bass, &e->pm.rng_bass, e->bass.target_freq,
                            clampd(0.45 + 0.48 * e->energy, 0.25, 1.0), &pc);
        }
#endif

        /* Membrane thump during energetic passages */
        if (e->energy > 0.34) {
            double f0 = midi_hz((double)m) * 2.0;
            double f1 = midi_hz((double)m);
            double amp = 0.18 * clampd((e->energy - 0.25) * 1.15, 0.0, 0.85);
            trigger_pulse(&e->thump, clampd(f0, 88.0, 165.0), clampd(f1, 42.0, 72.0),
                          amp, 0.045, 0.19, 0.0);
#ifndef WTF_NO_PM
            if (e->pm.cfg.physical_percussion > 0.0) {
                PmControl pc = pm_make_ctrl(e);
                pm_perc_trigger_thump(&e->pm.perc, &e->pm.rng_perc, e->thump.end_freq, amp, &pc);
            }
#endif
            e->pulse_hits++;
        }
    }
}

static void on_shimmer_step(Engine *e) {
    double drive = 0.22 + 0.62 * e->energy + 0.24 * e->p.rhythm_complex
                 + 0.18 * rng_sym(&e->rng) - 0.82 * e->osc_fatigue[4];
    if (drive > 0.62) {
        double amp = 0.045 + 0.065 * e->energy;
        trigger_pulse(&e->tick, 2400.0 + 1200.0 * rng_uni(&e->rng), 1200.0,
                      amp, 0.02, 0.045 + 0.04 * rng_uni(&e->rng), 1.0);
        trace_mix_u64(e, 0x71CCULL ^ (uint64_t)llround(e->t * 1000.0));
#ifndef WTF_NO_PM
        if (e->pm.cfg.physical_percussion > 0.0) {
            PmControl pc = pm_make_ctrl(e);
            pm_perc_trigger_tick(&e->pm.perc, &e->pm.rng_perc, e->tick.freq, amp, &pc);
        }
#endif
        /* Occasional upper-octave harmonic accent */
        if (e->energy > 0.62 && rng_uni(&e->rng) < 0.32) {
            int pc = e->chord[(int)(rng_uni(&e->rng) * 3.0) % 3];
            int m = 72 + pc;
            double sv = 0.28 + 0.22 * e->energy;
            double sp = rng_sym(&e->rng) * 0.75;
            trigger_pluck(e, m, sv, 0.75, sp);
#ifndef WTF_NO_PM
            if (e->pm.cfg.dulcimer > 0.0) {
                PmControl pctrl = pm_make_ctrl(e);
                pm_dulc_trigger(&e->pm.dulc, &e->pm.rng_dulc, midi_hz((double)m), sv, sp, &pctrl);
            }
            if (e->pm.cfg.harp > 0.0) {
                PmControl pctrl = pm_make_ctrl(e);
                pm_harp_trigger(&e->pm.harp, &e->pm.rng_harp, midi_hz((double)m), sv * 0.80, -sp * 0.7, &pctrl);
            }
#endif
            e->notes_fired++;
        }
        e->pulse_hits++;
        e->osc_fatigue[4] = clampd(e->osc_fatigue[4] + 0.56, 0.0, 1.8);
        e->recent_density += 0.35;
    }
}

/* ---------- control-rate update (~100 Hz) ---------- */

static void engine_control_tick(Engine *e, double dt) {
    /* Decay pitch/root fatigue & key field across distinct slow timescales */
    double df_pc   = exp(-dt / 9.5);
    double df_root = exp(-dt / 14.0);
    double df_key  = exp(-dt / 65.0);
    double df_midi = exp(-dt / 5.0);

    for (int i = 0; i < 12; i++) {
        e->pc_fatigue[i]   *= df_pc;
        e->root_fatigue[i] *= df_root;
        e->key_field[i]     = e->key_field[i] * df_key + 0.0012;
    }
    {
        int key_pc = 0;
        for (int i = 1; i < 12; i++) {
            if (e->key_field[i] > e->key_field[key_pc]) key_pc = i;
        }
        e->key_dom_ticks[key_pc]++;
        e->key_dom_total++;
    }
    for (int i = 0; i < 128; i++) e->midi_fatigue[i] *= df_midi;

    /* Per-oscillator refractory recovery */
    static const double osc_rec_tau[NUM_OSC] = { 2.0, 0.85, 0.52, 1.35, 0.28 };
    for (int i = 0; i < NUM_OSC; i++) {
        e->osc_fatigue[i] *= exp(-dt / osc_rec_tau[i]);
    }

    e->chord_age += dt;
    e->recent_density *= exp(-dt / 2.2);

    /* FitzHugh-Nagumo relaxation oscillator (v = activity, w = slow fatigue) */
    double I_drive = 0.36 + 0.32 * e->p.energy_drive + 0.08 * e->tension;
    double dv = (e->fhn_v - (e->fhn_v * e->fhn_v * e->fhn_v) / 3.0
                 - e->macro_fatigue + I_drive) * 0.56;
    double dw = (e->fhn_v + 0.70 - 0.80 * e->macro_fatigue
                 + 0.04 * (e->recent_density * 0.25)) * (0.56 * 0.095);
    e->fhn_v = clampd(e->fhn_v + dv * dt, -2.2, 2.2);
    e->macro_fatigue = clampd(e->macro_fatigue + dw * dt, -1.0, 2.0);
    double e_target = clampd(e->p.energy_drive * 0.90 + 0.175 * e->fhn_v, 0.20, 0.96);
    e->energy += (e_target - e->energy) * (1.8 * dt);

    /* Tension drift while chords linger */
    e->tension = clampd(e->tension + 0.015 * dt * (0.35 + 0.65 * e->energy), 0.0, 1.0);

    /*
     * Coupled Kuramoto phase oscillators:
     * Global reference advances at base pulse rate (BPM / 60).
     * Individual oscillators track integer/polyrhythmic ratios modulated
     * gently by energy and rhythm_complex, while pulling toward phase lock.
     */
    double w_base = TAU * (e->p.bpm / 60.0);
    e->theta_ref += w_base * dt;

    /* Dynamic complexity: smooth shift of counter-voice toward 3:2 / 4:3 */
    double poly = e->p.rhythm_complex * (0.35 + 0.65 * e->energy);
    e->ratio[0] = 0.25;                              /* chord clock (~1 bar) */
    e->ratio[1] = 0.50;                              /* bass/low pulse */
    e->ratio[2] = 2.00;                              /* motif/arp (8th feel) */
    e->ratio[3] = (poly > 0.48) ? 0.75 : ((poly > 0.24) ? (2.0 / 3.0) : 0.50);
    e->ratio[4] = (poly > 0.42) ? 3.00 : 2.00;       /* shimmer polyrhythm */

    double k_lock = 1.65 * (1.0 - 0.55 * poly) + 0.35; /* weaker lock -> freer feel */
    double k_pair = 0.28 * (0.5 + 0.5 * e->energy);

    double dtheta[NUM_OSC];
    for (int i = 0; i < NUM_OSC; i++) {
        double pull_ref = k_lock * sin(e->ratio[i] * e->theta_ref - e->theta[i]);
        double pull_pair = 0.0;
        for (int j = 0; j < NUM_OSC; j++) {
            if (j == i) continue;
            pull_pair += sin(e->theta[j] - e->theta[i]);
        }
        pull_pair *= (k_pair / (NUM_OSC - 1));
        double drift = 0.08 * poly * sin(e->t * (0.17 + 0.09 * i) + i * 1.3);
        dtheta[i] = w_base * e->ratio[i] + pull_ref + pull_pair + drift;
    }

    for (int i = 0; i < NUM_OSC; i++) {
        e->theta[i] += dtheta[i] * dt;
        int64_t wrap = (int64_t)floor(e->theta[i] / TAU);
        if (wrap > e->last_wrap[i]) {
            e->last_wrap[i] = wrap;
            switch (i) {
                case 0: {
                    /* Hold chords for 1, 2, or occasionally 3 bars based on energy/tension */
                    double urge = e->chord_age * (0.10 + 0.07 * e->energy)
                                + 0.55 * e->tension
                                + 0.24 * rng_sym(&e->rng);
                    if (urge > 0.62 || e->chord_age > 10.5) {
                        step_harmony(e);
                    }
                    break;
                }
                case 1: on_bass_step(e); break;
                case 2: on_motif_step(e); break;
                case 3: on_lead_step(e); break;
                case 4: on_shimmer_step(e); break;
            }
        }
    }

    if (e->p.fugue.enabled) {
        fg_control_tick(&e->fugue, e->t, dt, e->p.bpm, e->energy, e->tension,
                        e->chord[0], consonance, e->key_field, e->logf);

        /* Dispatch scheduled thematic events across independent voices */
        FgQueuedNote qn;
        while (fg_pop_due(&e->fugue, 0, e->t, &qn)) {
            double bright = clampd(0.32 + 0.58 * e->energy + 0.16 * e->tension, 0.15, 1.0);
            double pan = clampd(((qn.midi - 68.0) / 18.0) * 0.65 + 0.12, -0.8, 0.8);
            trigger_pluck(e, qn.midi, qn.vel, bright, pan);
            e->fugue.v[0].vel_p = 0.5 * e->fugue.v[0].vel_p + 0.5 * (double)(qn.midi - e->fugue.v[0].last_midi);
            e->fugue.v[0].last_midi = qn.midi;
            e->fugue.v[0].last_t = e->t;
            e->motif_vel_p = e->fugue.v[0].vel_p;
            e->motif_pitch = qn.midi;
            e->notes_fired++;
            e->recent_density += 0.55;
            trace_mix_u64(e, 0xF000ULL ^ ((uint64_t)qn.midi << 8) ^ (uint64_t)qn.role);
        }
        while (fg_pop_due(&e->fugue, 1, e->t, &qn)) {
            trigger_lead(e, qn.midi, qn.vel);
            e->lead.decay = clampd(qn.dur_s * 1.35, 0.45, 2.2);
            e->fugue.v[1].vel_p = 0.5 * e->fugue.v[1].vel_p + 0.5 * (double)(qn.midi - e->fugue.v[1].last_midi);
            e->fugue.v[1].last_midi = qn.midi;
            e->fugue.v[1].last_t = e->t;
            e->lead_vel_p = e->fugue.v[1].vel_p;
            e->lead_pitch = qn.midi;
            e->notes_fired++;
            e->recent_density += 0.55;
            trace_mix_u64(e, 0xF001ULL ^ ((uint64_t)qn.midi << 8) ^ (uint64_t)qn.role);
        }
        if (e->fugue.cfg.voices >= 3) {
            while (fg_pop_due(&e->fugue, 2, e->t, &qn)) {
                fg_v3_trigger(&e->fugue.v3, qn.midi, qn.vel, qn.dur_s, e->energy);
                e->fugue.v[2].vel_p = 0.5 * e->fugue.v[2].vel_p + 0.5 * (double)(qn.midi - e->fugue.v[2].last_midi);
                e->fugue.v[2].last_midi = qn.midi;
                e->fugue.v[2].last_t = e->t;
                e->notes_fired++;
                e->recent_density += 0.45;
                trace_mix_u64(e, 0xF002ULL ^ ((uint64_t)qn.midi << 8) ^ (uint64_t)qn.role);
            }

            /* Independent phase oscillator for sparse free tenor counterpoint */
            e->fugue.v3_theta += (w_base * 0.625) * dt;
            int64_t w3 = (int64_t)floor(e->fugue.v3_theta / TAU);
            if (w3 > e->fugue.v3_last_wrap) {
                e->fugue.v3_last_wrap = w3;
                if (e->fugue.subj.active && !fg_voice_has_queued(&e->fugue, 2) &&
                    e->t > e->fugue.v[2].entry_end_t + 0.3 &&
                    fg_rng_uni(&e->fugue.rng) < 0.22 * e->energy) {
                    /* Pick consonant tenor tone moving contrary to V0/V1 */
                    int best_m = e->fugue.v[2].last_midi;
                    double best_sc = -1e9;
                    for (int m = e->fugue.v[2].lo_midi; m <= e->fugue.v[2].hi_midi; m++) {
                        int pc = m % 12;
                        double cs = 0.5 * consonance[((pc - e->chord[0]) + 12) % 12]
                                  + 0.25 * consonance[((pc - e->chord[1]) + 12) % 12]
                                  + 0.25 * consonance[((pc - e->chord[2]) + 12) % 12];
                        int st = abs(m - e->fugue.v[2].last_midi);
                        double prox = (st == 0) ? -0.5 : (st <= 2 ? 0.7 : (st <= 5 ? 0.3 : -0.1 * st));
                        double cp = fg_counterpoint_bonus(&e->fugue, 2, m, e->fugue.v[2].last_midi, consonance);
                        double sc = 2.0 * cs + prox + cp + 0.35 * fg_rng_sym(&e->fugue.rng);
                        if (sc > best_sc) { best_sc = sc; best_m = m; }
                    }
                    double v3_vel = clampd(0.32 + 0.36 * e->energy, 0.2, 0.72);
                    fg_v3_trigger(&e->fugue.v3, best_m, v3_vel, 0.85, e->energy);
                    fg_observe_counter_voice(&e->fugue, 2, best_m, e->t, v3_vel, e->chord[0], consonance, e->logf);
                    e->fugue.v[2].vel_p = 0.5 * e->fugue.v[2].vel_p + 0.5 * (double)(best_m - e->fugue.v[2].last_midi);
                    e->fugue.v[2].last_midi = best_m;
                    e->fugue.v[2].last_t = e->t;
                }
            }
        }
    }

#ifndef WTF_NO_PM
    /* Kuramoto phase coherence R in [0, 1] */
    {
        double sc = 0.0, ss = 0.0;
        for (int i = 0; i < NUM_OSC; i++) {
            sc += cos(e->theta[i]);
            ss += sin(e->theta[i]);
        }
        e->pm_sync = sqrt(sc * sc + ss * ss) / (double)NUM_OSC;
    }
#endif
}

/* ---------- engine init ---------- */

static void engine_init(Engine *e, Params p, const WtfInputField *inp) {
    memset(e, 0, sizeof(*e));
    e->p = p;
    e->rng.s = p.seed ? p.seed : 0x9e3779b97f4a7c15ULL;
    init_psychoacoustics();

    if (p.log_path && p.log_path[0]) {
        e->logf = fopen(p.log_path, "w");
        if (e->logf) fprintf(e->logf, "time,event,detail1,detail2,meta1,meta2,meta3,meta4\n");
    }

    /* Seed tonal field acoustically from root, fifth, fourth, and one third */
    int r0 = (int)(rng_u64(&e->rng) % 12);
    for (int i = 0; i < 12; i++) e->key_field[i] = 0.02 + 0.03 * rng_uni(&e->rng);
    reinforce_key(e, r0, 1.65);
    int base_is_maj = (rng_uni(&e->rng) < 0.52);
    int third = base_is_maj ? ((r0 + 4) % 12) : ((r0 + 3) % 12);
    int fifth = (r0 + 7) % 12;
    reinforce_key(e, fifth, 0.70);
    reinforce_key(e, (r0 + 5) % 12, 0.55);
    reinforce_key(e, third, 0.65);

    double base_fhn_v = -0.25 + 0.30 * rng_sym(&e->rng);
    e->fhn_v = base_fhn_v;
    e->macro_fatigue = 0.0;
    e->tension = 0.12;

    for (int i = 0; i < NUM_OSC; i++) {
        e->theta[i] = 0.0;
        e->last_wrap[i] = -1;
    }

    /* Apply optional structural file initialization (no extra RNG draws). */
    double alpha = (inp && inp->has_ink) ? clampd(p.input_strength, 0.0, 1.0) : 0.0;
    if (alpha > 0.0) {
        double base_key[12];
        double base_sum = 0.0;
        for (int i = 0; i < 12; i++) {
            base_key[i] = e->key_field[i];
            base_sum += base_key[i];
        }

        /*
         * Adaptive softmax sharpening around the row peak prevents uniform
         * files from flattening key_field; 5th/4th halo keeps it continuous.
         */
        double r_mean = 1.0 / 12.0;
        double peak_r = inp->row_share[0];
        for (int i = 1; i < 12; i++) {
            if (inp->row_share[i] > peak_r) peak_r = inp->row_share[i];
        }
        double spread = clampd((peak_r - r_mean) / (r_mean + 1e-9), 0.0, 2.0);
        double beta = 2.6 / (0.20 + spread);
        double sharp[12], s_sum = 0.0;
        for (int i = 0; i < 12; i++) {
            double z = (inp->row_share[i] - peak_r) * beta * 12.0;
            sharp[i] = exp(clampd(z, -16.0, 0.0));
            s_sum += sharp[i];
        }
        double in_key[12];
        double in_sum = 0.0;
        for (int i = 0; i < 12; i++) {
            double p_i = sharp[i] / (s_sum + 1e-12);
            double p_4 = sharp[(i + 5) % 12] / (s_sum + 1e-12);
            double p_5 = sharp[(i + 7) % 12] / (s_sum + 1e-12);
            in_key[i] = p_i + 0.30 * p_5 + 0.22 * p_4 + 0.015;
            in_sum += in_key[i];
        }
        for (int i = 0; i < 12; i++) {
            double scaled = in_key[i] * (base_sum / in_sum);
            e->key_field[i] = (1.0 - alpha) * base_key[i] + alpha * scaled;
        }

        /* Align initial tonal center to the dominant peak of the blended field */
        int dom_pc = r0;
        for (int i = 0; i < 12; i++) {
            if (e->key_field[i] > e->key_field[dom_pc]) dom_pc = i;
        }
        if (dom_pc != r0) {
            r0 = dom_pc;
            int maj = (r0 + 4) % 12;
            int min = (r0 + 3) % 12;
            third = (e->key_field[maj] > e->key_field[min]) ? maj :
                    ((e->key_field[min] > e->key_field[maj]) ? min :
                     (base_is_maj ? maj : min));
            fifth = (r0 + 7) % 12;
        }

        /* Slight initial fatigue on heavily over-represented rows */
        for (int i = 0; i < 12; i++) {
            double excess = clampd(inp->row_share[i] * 12.0 - 1.0, 0.0, 2.0);
            e->pc_fatigue[i] = alpha * 0.45 * excess;
        }

        for (int i = 0; i < NUM_OSC; i++) {
            e->theta[i] = alpha * inp->osc_phase[i];
        }

        double target_v = clampd(
            -0.60 + 1.45 * inp->density + 0.55 * inp->h_cluster - 0.65 * inp->empty_ratio,
            -1.6, 1.6);
        e->fhn_v = (1.0 - alpha) * base_fhn_v + alpha * target_v;

        double target_mf = clampd(
            0.45 * inp->line_repeat + 0.30 * fabs(inp->vert_asym) + 0.20 * inp->v_cluster,
            0.0, 0.95);
        e->macro_fatigue = alpha * target_mf;

        double target_tens = clampd(
            0.08 + 0.26 * inp->sym_ratio + 0.12 * fabs(inp->horiz_asym)
                 + 0.12 * (1.0 - inp->h_cluster) - 0.14 * inp->anchor_density,
            0.04, 0.60);
        e->tension = (1.0 - alpha) * 0.12 + alpha * target_tens;
    }

    e->chord[0] = r0;
    e->chord[1] = third;
    e->chord[2] = fifth;
    e->prev_root = r0;
    e->chord_midi[0] = nearest_in_range(r0, 52, 48, 60);
    e->chord_midi[1] = nearest_in_range(third, 59, 52, 67);
    e->chord_midi[2] = nearest_in_range(fifth, 64, 55, 72);
    for (int v = 0; v < 3; v++) {
        e->pad.freq[v] = e->pad.target_freq[v] = midi_hz((double)e->chord_midi[v]);
    }
    e->pad.amp = 0.0;

    int b0 = nearest_in_range(r0, 42, 36, 52);
    e->bass.freq = e->bass.target_freq = midi_hz((double)b0);
    e->bass.env = 0.45;
    e->bass.target_amp = 0.24;
    e->bass.slide_rate = 14.0;

    e->motif_pitch = 60 + third;
    e->lead_pitch = 67 + fifth;
    e->lead.freq = e->lead.target_freq = midi_hz((double)e->lead_pitch);

    e->energy = clampd(p.energy_drive * 0.90 + 0.175 * e->fhn_v, 0.20, 0.96);

    record_harmony_vocab(e, e->chord, 0);

    space_init(&e->fx, p.bpm);
    e->event_hash = 14695981039346656037ULL;
    if (p.fugue.enabled) {
        fg_init(&e->fugue, p.seed, p.fugue);
    }
#ifndef WTF_NO_PM
    pm_engine_init(&e->pm, p.seed, p.pm_cfg);
    if (p.pm_cfg.sympathetic > 0.0) {
        pm_symp_retune(&e->pm.symp, e->chord, e->key_field, e->energy);
    }
    e->pm_sync = 1.0;
#endif
}

/* ---------- per-sample synthesis ---------- */

static void engine_sample(Engine *e, double *out_l, double *out_r) {
    const double dt = 1.0 / (double)SR;
    double l = 0.0, r = 0.0;

    /* 1. Harmonic pad bed (3 voice-led tones) */
    e->pad.lfo_phase += TAU * 0.11 * dt;
    double lfo = sin(e->pad.lfo_phase);
    double pad_target = 0.058 + 0.052 * e->energy;
    e->pad.amp += (pad_target - e->pad.amp) * (1.8 * dt);
    double pl_s = 0.0, pr_s = 0.0;
    for (int v = 0; v < 3; v++) {
        e->pad.freq[v] += (e->pad.target_freq[v] - e->pad.freq[v]) * (2.6 * dt);
        double det = 1.0 + 0.0022 * (v - 1) + 0.0008 * lfo;
        e->pad.phase_a[v] += TAU * e->pad.freq[v] * dt;
        e->pad.phase_b[v] += TAU * e->pad.freq[v] * det * dt;
        double s = 0.50 * sin(e->pad.phase_a[v])
                 + 0.32 * sin(e->pad.phase_b[v])
                 + 0.12 * sin(2.0 * e->pad.phase_a[v])
                 + 0.04 * (0.4 + 0.6 * e->energy) * sin(3.0 * e->pad.phase_a[v]);
        double pan = (v == 0) ? 0.50 : (v == 1 ? 0.12 : 0.88);
        pl_s += s * cos(pan * M_PI * 0.5);
        pr_s += s * sin(pan * M_PI * 0.5);
    }
    double cut = 0.032 + 0.155 * e->energy;
    e->pad.lpf[0] += cut * (pl_s - e->pad.lpf[0]);
    e->pad.lpf[1] += cut * (pr_s - e->pad.lpf[1]);
    double pad_out_l = e->pad.lpf[0] * e->pad.amp;
    double pad_out_r = e->pad.lpf[1] * e->pad.amp;
    l += pad_out_l;
    r += pad_out_r;

    /* 2. Sub/bass voice (portamento + 2nd harmonic) */
    e->bass.freq += (e->bass.target_freq - e->bass.freq) * (e->bass.slide_rate * dt);
    e->bass.amp += (e->bass.target_amp - e->bass.amp) * (4.0 * dt);
    e->bass.env *= exp(-dt / (0.85 + 0.55 * (1.0 - e->energy)));
    e->bass.phase1 += TAU * e->bass.freq * dt;
    e->bass.phase2 += TAU * (e->bass.freq * 2.0) * dt;
    double b_sig = tanh((sin(e->bass.phase1) + (0.16 + 0.18 * e->energy) * sin(e->bass.phase2)) * 1.15);
    b_sig *= (0.28 + 0.72 * e->bass.env) * e->bass.amp;
#ifndef WTF_NO_PM
    if (e->pm.cfg.physical_bass > 0.0) {
        PmControl pc = pm_make_ctrl(e);
        double b_pm = pm_bass_sample(&e->pm.bass, e->bass.freq, e->bass.env, e->bass.amp, &pc);
        b_sig = pm_mix(b_sig, b_pm, e->pm.cfg.physical_bass);
    }
#endif
    l += b_sig * 0.72;
    r += b_sig * 0.72;

    /* 3. Polyphonic FM mallet/pluck motif pool */
    double pl_l = 0.0, pl_r = 0.0;
    for (int i = 0; i < NUM_PLUCK; i++) {
        PluckVoice *v = &e->plucks[i];
        if (!v->active) continue;
        v->age += dt;
        if (v->age < v->attack) {
            v->env = v->age / v->attack;
        } else {
            v->env *= exp(-dt / v->decay);
        }
        double idx = v->mod_idx0 * exp(-v->age / v->mod_decay);
        v->phase_m += TAU * (v->freq * v->mod_ratio) * dt;
        v->phase_c += TAU * v->freq * dt;
        double s = sin(v->phase_c + idx * sin(v->phase_m)) * v->env * v->amp;
        pl_l += s * v->pan_l;
        pl_r += s * v->pan_r;
        if (v->age > v->attack && v->env < 0.0004) v->active = 0;
    }
#ifndef WTF_NO_PM
    if (e->pm.cfg.guitar > 0.0) {
        double gl = 0.0, gr = 0.0;
        pm_guitar_sample(&e->pm.guitar, e->pm.cfg.guitar_drive, &gl, &gr);
        pl_l = pm_mix(pl_l, gl, e->pm.cfg.guitar);
        pl_r = pm_mix(pl_r, gr, e->pm.cfg.guitar);
    }
#endif
    l += pl_l;
    r += pl_r;

    /* 4. Sustained counter-melody lead (portamento + vibrato) */
    e->lead.freq += (e->lead.target_freq - e->lead.freq) * (10.5 * dt);
    e->lead.vib_phase += TAU * 4.8 * dt;
    e->lead.age += dt;
    double vib = 1.0 + 0.0038 * clampd((e->lead.age - 0.18) * 1.4, 0.0, 1.0) * sin(e->lead.vib_phase);
    e->lead.env *= exp(-dt / (e->lead.decay > 0.1 ? e->lead.decay : 1.0));
    double lead_att = clampd(e->lead.age / 0.045, 0.0, 1.0);
    e->lead.phase_m += TAU * (e->lead.freq * vib * 2.0) * dt;
    e->lead.phase_c += TAU * (e->lead.freq * vib) * dt;
    double l_sig = sin(e->lead.phase_c + (e->lead.mod_idx * 1.45) * exp(-e->lead.age / 0.55) * sin(e->lead.phase_m))
                 * e->lead.env * lead_att * e->lead.amp;
#ifndef WTF_NO_PM
    if (e->pm.cfg.woodwind > 0.0) {
        PmControl pc = pm_make_ctrl(e);
        double w_pm = pm_woodwind_sample(&e->pm.woodwind, &e->pm.rng_woodwind,
                                         e->lead.freq, e->lead.amp, e->lead.env,
                                         e->lead.age, e->pm.cfg.wood_type, &pc);
        l_sig = pm_mix(l_sig, w_pm, e->pm.cfg.woodwind);
    }
    if (e->pm.cfg.lead_mix < 1.0) {
        l_sig *= e->pm.cfg.lead_mix;
    }
    double brass_sig = 0.0;
    if (e->pm.cfg.brass > 0.0) {
        PmControl pc = pm_make_ctrl(e);
        brass_sig = pm_brass_sample(&e->pm.brass, &e->pm.rng_brass,
                                    e->pm.cfg.brass_type, &pc) * e->pm.cfg.brass;
    }
#endif
    l += l_sig * 0.62;
    r += l_sig * 0.80;
#ifndef WTF_NO_PM
    if (e->pm.cfg.brass > 0.0) {
        l += brass_sig * 0.78;
        r += brass_sig * 0.62;
    }
#endif

    /* 5. Rhythmic pulse resonators */
    double thump_sig = 0.0;
    if (e->thump.env > 0.0005) {
        double f = e->thump.end_freq + (e->thump.freq - e->thump.end_freq) * e->thump.env;
        e->thump.phase += TAU * f * dt;
        thump_sig = tanh(sin(e->thump.phase) * 1.35) * e->thump.env * e->thump.amp;
        e->thump.env *= exp(-dt / e->thump.amp_decay);
    }
#ifndef WTF_NO_PM
    if (e->pm.cfg.physical_percussion > 0.0) {
        double pt = pm_perc_thump_sample(&e->pm.perc);
        thump_sig = pm_mix(thump_sig, pt, e->pm.cfg.physical_percussion);
    }
#endif
    l += thump_sig * 0.72;
    r += thump_sig * 0.72;

    double tick_sig = 0.0;
    if (e->tick.env > 0.0005) {
        /* Advance main PRNG and tick state regardless of percussion blend. */
        double n = rng_sym(&e->rng);
        e->tick.noise_lp += 0.32 * (n - e->tick.noise_lp);
        double bp = n - e->tick.noise_lp;
        e->tick.phase += TAU * e->tick.freq * dt;
        tick_sig = (0.55 * sin(e->tick.phase) + 0.45 * bp) * e->tick.env * e->tick.amp;
        e->tick.env *= exp(-dt / e->tick.amp_decay);
    }
#ifndef WTF_NO_PM
    if (e->pm.cfg.physical_percussion > 0.0) {
        double pk = pm_perc_tick_sample(&e->pm.perc, &e->pm.rng_perc);
        tick_sig = pm_mix(tick_sig, pk, e->pm.cfg.physical_percussion);
    }
#endif
    l += tick_sig * 0.68;
    r += tick_sig * 0.86;

    /* 5b. Optional 3rd contrapuntal voice (only active in --fugue with >=3 voices) */
    double v3_l = 0.0, v3_r = 0.0;
    if (e->p.fugue.enabled && e->fugue.cfg.voices >= 3) {
        fg_v3_sample(&e->fugue.v3, dt, &v3_l, &v3_r);
        l += v3_l;
        r += v3_r;
    }

#ifndef WTF_NO_PM
    /* 5c. Resonant ensemble instruments & shared sympathetic string bank */
    double res_l = 0.0, res_r = 0.0;
    double res_send_l = 0.0, res_send_r = 0.0;
    if (e->pm.cfg.sitar > 0.0) {
        double sl = 0.0, sr = 0.0;
        pm_sitar_sample(&e->pm.sitar, &sl, &sr);
        double g = e->pm.cfg.sitar * 0.95;
        res_l += sl * g; res_r += sr * g;
        res_send_l += sl * g * 0.65; res_send_r += sr * g * 0.65;
    }
    if (e->pm.cfg.harp > 0.0) {
        double hl = 0.0, hr = 0.0;
        pm_harp_sample(&e->pm.harp, &hl, &hr);
        double g = e->pm.cfg.harp * 0.85;
        res_l += hl * g; res_r += hr * g;
        res_send_l += hl * g * 0.72; res_send_r += hr * g * 0.72;
    }
    if (e->pm.cfg.dulcimer > 0.0) {
        double dl = 0.0, dr = 0.0;
        pm_dulc_sample(&e->pm.dulc, &dl, &dr);
        double g = e->pm.cfg.dulcimer * 0.75;
        res_l += dl * g; res_r += dr * g;
        res_send_l += dl * g * 0.75; res_send_r += dr * g * 0.75;
    }
    if (e->pm.cfg.kalimba > 0.0) {
        double kl = 0.0, kr = 0.0;
        pm_kal_sample(&e->pm.kal, &kl, &kr);
        double g = e->pm.cfg.kalimba * 0.78;
        res_l += kl * g; res_r += kr * g;
        res_send_l += kl * g * 0.65; res_send_r += kr * g * 0.65;
    }
    if (e->pm.cfg.sympathetic > 0.0) {
        double yl = 0.0, yr = 0.0;
        double exc_l = pl_l * 0.95 + l_sig * 0.40 + res_l * 0.95;
        double exc_r = pl_r * 0.95 + l_sig * 0.40 + res_r * 0.95;
        pm_symp_sample(&e->pm.symp, exc_l, exc_r, &yl, &yr);
        double g = e->pm.cfg.sympathetic * 0.75;
        res_l += yl * g; res_r += yr * g;
        res_send_l += yl * g * 0.55; res_send_r += yr * g * 0.55;
    }
    l += res_l;
    r += res_r;
#endif

    /* 6. Stereo ping-pong echo & Schroeder reverb */
    double wet_l, wet_r;
#ifndef WTF_NO_PM
    double dry_send_l = pl_l * 0.78 + l_sig * 0.55 + pad_out_l * 0.48 + brass_sig * 0.62 + v3_l * 0.60 + res_send_l;
    double dry_send_r = pl_r * 0.78 + l_sig * 0.90 + pad_out_r * 0.48 + brass_sig * 0.48 + v3_r * 0.60 + res_send_r;
#else
    double dry_send_l = pl_l * 0.78 + l_sig * 0.55 + pad_out_l * 0.48 + v3_l * 0.60;
    double dry_send_r = pl_r * 0.78 + l_sig * 0.90 + pad_out_r * 0.48 + v3_r * 0.60;
#endif
    space_process(&e->fx, dry_send_l, dry_send_r,
                  0.48 + 0.22 * (1.0 - e->energy),
                  0.40 + 0.22 * (1.0 - e->energy),
                  0.34, &wet_l, &wet_r);
    l += wet_l;
    r += wet_r;

    /* 7. DC blocker (~20 Hz) */
    const double R = 0.9972;
    double yl = l - e->dc_x[0] + R * e->dc_y[0];
    double yr = r - e->dc_x[1] + R * e->dc_y[1];
    e->dc_x[0] = l; e->dc_y[0] = yl;
    e->dc_x[1] = r; e->dc_y[1] = yr;

    /* 8. Master gain + soft clip */
    *out_l = tanh(yl * 1.15) * 0.86;
    *out_r = tanh(yr * 1.15) * 0.86;
}

/* ---------- WAV writer ---------- */

static void write_u32_le(FILE *f, uint32_t v) {
    unsigned char b[4] = {
        (unsigned char)(v & 0xff), (unsigned char)((v >> 8) & 0xff),
        (unsigned char)((v >> 16) & 0xff), (unsigned char)((v >> 24) & 0xff)
    };
    fwrite(b, 1, 4, f);
}

static void write_u16_le(FILE *f, uint16_t v) {
    unsigned char b[2] = { (unsigned char)(v & 0xff), (unsigned char)((v >> 8) & 0xff) };
    fwrite(b, 1, 2, f);
}

static void write_wav_header(FILE *f, uint32_t frames) {
    uint32_t data_bytes = frames * 4u;
    fwrite("RIFF", 1, 4, f);
    write_u32_le(f, 36u + data_bytes);
    fwrite("WAVEfmt ", 1, 8, f);
    write_u32_le(f, 16u);
    write_u16_le(f, 1u);       /* PCM */
    write_u16_le(f, 2u);       /* stereo */
    write_u32_le(f, SR);
    write_u32_le(f, SR * 4u);  /* byte rate */
    write_u16_le(f, 4u);       /* block align */
    write_u16_le(f, 16u);      /* bits per sample */
    fwrite("data", 1, 4, f);
    write_u32_le(f, data_bytes);
}

/* ---------- CLI ---------- */

static void usage(const char *prog) {
    fprintf(stderr,
        "What the Fugue?! — %s\n"
        "Usage: %s [options]\n"
        "  -s SEED                 deterministic seed (uint64, default 42)\n"
        "  --seed-file FILE        derive uint64 seed from SHA-256 of FILE ('-' for stdin)\n"
        "  --input FILE            structural 2D initial-condition file ('-' for stdin)\n"
        "  --input-strength FLOAT  structural input influence 0.0..1.0 (default 0.65)\n"
        "  -d SECS                 duration in seconds 1..%.0f (default 90)\n"
        "  -t BPM                  base pulse tempo 45..160 (default 88)\n"
        "  -e ENERGY               activity/energy drive 0.1..1.0 (default 0.62)\n"
        "  -c CHAOS                exploration/harmonic novelty 0.0..1.0 (default 0.35)\n"
        "  -r RHYTHM               polyrhythmic freedom 0.0..1.0 (default 0.45)\n"
        "  -o FILE                 output PCM WAV path (default out.wav)\n"
        "  -l FILE                 optional CSV event/state log path\n"
        "  --classic               force pure original synthesis (all blends 0.0)\n"
        "  --trace-hash            print deterministic event sequence & harmony stats\n"
        "\nEmergent fugal / imitative counterpoint mode:\n"
        "  --fugue                      enable emergent fugue mode (boolean flag)\n"
        "  --fugue-voices N             active contrapuntal voices 2..3 (default 3)\n"
        "  --fugue-strength FLOAT       imitation preference 0.0..1.0 (default 0.72)\n"
        "  --stretto FLOAT              overlapping entry likelihood 0.0..1.0 (default 0.35)\n"
        "  --subject-memory FLOAT       subject persistence 0.0..1.0 (default 0.72)\n"
        "  --subject-mutation FLOAT     permitted variation 0.0..1.0 (default 0.28)\n"
#ifndef WTF_NO_PM
        "\nPhysical modeling & resonant ensemble (0.0 = off/synth, 1.0 = full):\n"
        "  --ensemble NAME              preset: classic | resonant (overridable)\n"
        "  --guitar FLOAT               nylon-string waveguide guitar (default 0.0)\n"
        "  --guitar-drive FLOAT         optional amp saturation 0..1 (default 0.0)\n"
        "  --sitar FLOAT                jawari-buzz waveguide sitar (default 0.0)\n"
        "  --harp FLOAT                 long-decay damped harp (default 0.0)\n"
        "  --dulcimer FLOAT             paired detuned struck dulcimer (default 0.0)\n"
        "  --kalimba FLOAT              modal cantilever metal-tine kalimba (default 0.0)\n"
        "  --sympathetic FLOAT          shared 12-string sympathetic bank (default 0.0)\n"
        "  --woodwind FLOAT             flute/clarinet lead blend (default 0.0)\n"
        "  --woodwind-type TYPE         blend | flute | clarinet (default blend)\n"
        "  --lead-mix FLOAT             sustained gliding lead level 0..1 (default 1.0)\n"
        "  --brass FLOAT                lip-reed horn/trumpet accents (default 0.0)\n"
        "  --brass-type TYPE            horn | trumpet | blend (default horn)\n"
        "  --physical-bass FLOAT        waveguide bass guitar blend (default 0.0)\n"
        "  --physical-percussion FLOAT  modal membrane + metallic shimmer (default 0.0)\n"
#endif
        ,
        WTF_VERSION, prog, floor(MAX_WAV_SECS));
}

static int parse_double_strict(const char *s, double *out) {
    if (!s || !s[0]) return -1;
    errno = 0;
    char *end = NULL;
    double v = strtod(s, &end);
    if (errno == ERANGE || end == s || *end != '\0' || !isfinite(v)) return -1;
    *out = v;
    return 0;
}

static int parse_u64_strict(const char *s, uint64_t *out) {
    if (!s || !s[0] || s[0] == '-' || s[0] == '+') return -1;
    errno = 0;
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, 10);
    if (errno == ERANGE || end == s || *end != '\0') return -1;
    *out = (uint64_t)v;
    return 0;
}

int main(int argc, char **argv) {
    Params p = {
        .seed = 42ULL,
        .duration = 90.0,
        .bpm = 88.0,
        .energy_drive = 0.62,
        .chaos = 0.35,
        .rhythm_complex = 0.45,
        .out_path = "out.wav",
        .log_path = NULL,
        .seed_file = NULL,
        .input_path = NULL,
        .input_strength = 0.65,
        .trace_hash = 0,
        .fugue = {
            .enabled = 0,
            .voices = 3,
            .strength = 0.72,
            .stretto = 0.35,
            .subject_memory = 0.72,
            .subject_mutation = 0.28
        }
#ifndef WTF_NO_PM
        ,
        .pm_cfg = {
            .guitar = 0.0,
            .sitar = 0.0,
            .harp = 0.0,
            .dulcimer = 0.0,
            .kalimba = 0.0,
            .sympathetic = 0.0,
            .woodwind = 0.0,
            .lead_mix = 1.0,
            .brass = 0.0,
            .physical_bass = 0.0,
            .physical_percussion = 0.0,
            .guitar_drive = 0.0,
            .wood_type = PM_WOOD_BLEND,
            .brass_type = PM_BRASS_HORN
        }
#endif
    };
#ifndef WTF_NO_PM
    int ens_resonant = 0;
    int ens_classic = 0;
    unsigned int pm_set = 0;
#define PM_SET_GTR   (1u << 0)
#define PM_SET_SIT   (1u << 1)
#define PM_SET_HRP   (1u << 2)
#define PM_SET_DUL   (1u << 3)
#define PM_SET_KAL   (1u << 4)
#define PM_SET_SYM   (1u << 5)
#define PM_SET_WW    (1u << 6)
#define PM_SET_BRS   (1u << 7)
#define PM_SET_BAS   (1u << 9)
#define PM_SET_PRC   (1u << 10)
#define PM_SET_DRV   (1u << 11)
#define PM_SET_LEAD  (1u << 12)
#endif

    int seed_set = 0;
    int input_strength_set = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage(argv[0]);
            return 0;
        }
        if (!strcmp(argv[i], "--trace-hash")) {
            p.trace_hash = 1;
            continue;
        }
        if (!strcmp(argv[i], "--fugue")) {
            p.fugue.enabled = 1;
            continue;
        }
        if (!strcmp(argv[i], "--classic")) {
#ifndef WTF_NO_PM
            ens_classic = 1;
            ens_resonant = 0;
            memset(&p.pm_cfg, 0, sizeof(p.pm_cfg));
            p.pm_cfg.lead_mix = 1.0;
            p.pm_cfg.wood_type = PM_WOOD_BLEND;
            p.pm_cfg.brass_type = PM_BRASS_HORN;
            pm_set = 0;
#endif
            continue;
        }
        if (i + 1 >= argc) {
            fprintf(stderr, "error: missing argument for %s\n", argv[i]);
            return 1;
        }
        const char *flag = argv[i++];
        const char *val  = argv[i];
        if (!strcmp(flag, "-s")) {
            if (parse_u64_strict(val, &p.seed) != 0) {
                fprintf(stderr, "error: invalid seed '%s'\n", val);
                return 1;
            }
            seed_set = 1;
        } else if (!strcmp(flag, "--seed-file")) {
            p.seed_file = val;
        } else if (!strcmp(flag, "--input")) {
            p.input_path = val;
        } else if (!strcmp(flag, "--input-strength")) {
            double s = 0.0;
            if (parse_double_strict(val, &s) != 0 || s < 0.0 || s > 1.0) {
                fprintf(stderr, "error: invalid --input-strength '%s' (expected 0.0..1.0)\n", val);
                return 1;
            }
            p.input_strength = s;
            input_strength_set = 1;
        } else if (!strcmp(flag, "-d")) {
            double d = 0.0;
            if (parse_double_strict(val, &d) != 0 || d <= 0.0) {
                fprintf(stderr, "error: invalid duration '%s'\n", val);
                return 1;
            }
            if (d > MAX_WAV_SECS) {
                fprintf(stderr,
                        "error: duration %.1fs exceeds standard RIFF/WAV 4 GiB limit "
                        "(max %.0fs / %llu frames at %d Hz)\n",
                        d, floor(MAX_WAV_SECS), (unsigned long long)MAX_WAV_FRAMES, SR);
                return 1;
            }
            p.duration = d < 1.0 ? 1.0 : d;
        }
        else if (!strcmp(flag, "-t")) p.bpm = clampd(atof(val), 45.0, 160.0);
        else if (!strcmp(flag, "-e")) p.energy_drive = clampd(atof(val), 0.1, 1.0);
        else if (!strcmp(flag, "-c")) p.chaos = clampd(atof(val), 0.0, 1.0);
        else if (!strcmp(flag, "-r")) p.rhythm_complex = clampd(atof(val), 0.0, 1.0);
        else if (!strcmp(flag, "-o")) p.out_path = val;
        else if (!strcmp(flag, "-l")) p.log_path = val;
        else if (!strcmp(flag, "--fugue-voices"))     p.fugue.voices = (int)clampd(atof(val), 2.0, 3.0);
        else if (!strcmp(flag, "--fugue-strength"))   p.fugue.strength = clampd(atof(val), 0.0, 1.0);
        else if (!strcmp(flag, "--stretto"))          p.fugue.stretto = clampd(atof(val), 0.0, 1.0);
        else if (!strcmp(flag, "--subject-memory"))   p.fugue.subject_memory = clampd(atof(val), 0.0, 1.0);
        else if (!strcmp(flag, "--subject-mutation")) p.fugue.subject_mutation = clampd(atof(val), 0.0, 1.0);
#ifndef WTF_NO_PM
        else if (!strcmp(flag, "--ensemble")) {
            if (!strcmp(val, "resonant"))      { ens_resonant = 1; ens_classic = 0; }
            else if (!strcmp(val, "classic"))  { ens_classic = 1; ens_resonant = 0; }
            else { fprintf(stderr, "invalid --ensemble: %s (use classic|resonant)\n", val); return 1; }
        }
        else if (!strcmp(flag, "--guitar"))              { p.pm_cfg.guitar = clampd(atof(val), 0.0, 1.0); pm_set |= PM_SET_GTR; }
        else if (!strcmp(flag, "--guitar-drive"))        { p.pm_cfg.guitar_drive = clampd(atof(val), 0.0, 1.0); pm_set |= PM_SET_DRV; }
        else if (!strcmp(flag, "--sitar"))               { p.pm_cfg.sitar = clampd(atof(val), 0.0, 1.0); pm_set |= PM_SET_SIT; }
        else if (!strcmp(flag, "--harp"))                { p.pm_cfg.harp = clampd(atof(val), 0.0, 1.0); pm_set |= PM_SET_HRP; }
        else if (!strcmp(flag, "--dulcimer"))            { p.pm_cfg.dulcimer = clampd(atof(val), 0.0, 1.0); pm_set |= PM_SET_DUL; }
        else if (!strcmp(flag, "--kalimba"))             { p.pm_cfg.kalimba = clampd(atof(val), 0.0, 1.0); pm_set |= PM_SET_KAL; }
        else if (!strcmp(flag, "--sympathetic"))         { p.pm_cfg.sympathetic = clampd(atof(val), 0.0, 1.0); pm_set |= PM_SET_SYM; }
        else if (!strcmp(flag, "--woodwind"))            { p.pm_cfg.woodwind = clampd(atof(val), 0.0, 1.0); pm_set |= PM_SET_WW; }
        else if (!strcmp(flag, "--lead-mix"))            { p.pm_cfg.lead_mix = clampd(atof(val), 0.0, 1.0); pm_set |= PM_SET_LEAD; }
        else if (!strcmp(flag, "--brass"))               { p.pm_cfg.brass = clampd(atof(val), 0.0, 1.0); pm_set |= PM_SET_BRS; }
        else if (!strcmp(flag, "--physical-bass"))       { p.pm_cfg.physical_bass = clampd(atof(val), 0.0, 1.0); pm_set |= PM_SET_BAS; }
        else if (!strcmp(flag, "--physical-percussion")) { p.pm_cfg.physical_percussion = clampd(atof(val), 0.0, 1.0); pm_set |= PM_SET_PRC; }
        else if (!strcmp(flag, "--woodwind-type")) {
            if (!strcmp(val, "blend"))         p.pm_cfg.wood_type = PM_WOOD_BLEND;
            else if (!strcmp(val, "flute"))    p.pm_cfg.wood_type = PM_WOOD_FLUTE;
            else if (!strcmp(val, "clarinet")) p.pm_cfg.wood_type = PM_WOOD_CLARINET;
            else { fprintf(stderr, "invalid --woodwind-type: %s\n", val); return 1; }
        }
        else if (!strcmp(flag, "--brass-type")) {
            if (!strcmp(val, "horn"))          p.pm_cfg.brass_type = PM_BRASS_HORN;
            else if (!strcmp(val, "trumpet"))  p.pm_cfg.brass_type = PM_BRASS_TRUMPET;
            else if (!strcmp(val, "blend"))    p.pm_cfg.brass_type = PM_BRASS_BLEND;
            else { fprintf(stderr, "invalid --brass-type: %s\n", val); return 1; }
        }
#else
        else if (!strcmp(flag, "--ensemble") && strcmp(val, "classic")) {
            fprintf(stderr, "error: --ensemble %s requires physical modeling build (recompile without -DWTF_NO_PM)\n", val);
            return 1;
        }
#endif
        else { usage(argv[0]); return 1; }
    }

#ifndef WTF_NO_PM
    /* Apply --ensemble preset only to parameters not explicitly overridden */
    if (ens_resonant) {
        if (!(pm_set & PM_SET_GTR))  p.pm_cfg.guitar = 0.42;
        if (!(pm_set & PM_SET_SIT))  p.pm_cfg.sitar = 0.28;
        if (!(pm_set & PM_SET_HRP))  p.pm_cfg.harp = 0.24;
        if (!(pm_set & PM_SET_DUL))  p.pm_cfg.dulcimer = 0.22;
        if (!(pm_set & PM_SET_KAL))  p.pm_cfg.kalimba = 0.26;
        if (!(pm_set & PM_SET_SYM))  p.pm_cfg.sympathetic = 0.28;
        if (!(pm_set & PM_SET_LEAD)) p.pm_cfg.lead_mix = 0.25;
    } else if (ens_classic) {
        if (!(pm_set & PM_SET_GTR))  p.pm_cfg.guitar = 0.0;
        if (!(pm_set & PM_SET_SIT))  p.pm_cfg.sitar = 0.0;
        if (!(pm_set & PM_SET_HRP))  p.pm_cfg.harp = 0.0;
        if (!(pm_set & PM_SET_DUL))  p.pm_cfg.dulcimer = 0.0;
        if (!(pm_set & PM_SET_KAL))  p.pm_cfg.kalimba = 0.0;
        if (!(pm_set & PM_SET_SYM))  p.pm_cfg.sympathetic = 0.0;
        if (!(pm_set & PM_SET_WW))   p.pm_cfg.woodwind = 0.0;
        if (!(pm_set & PM_SET_BRS))  p.pm_cfg.brass = 0.0;
        if (!(pm_set & PM_SET_BAS))  p.pm_cfg.physical_bass = 0.0;
        if (!(pm_set & PM_SET_PRC))  p.pm_cfg.physical_percussion = 0.0;
        if (!(pm_set & PM_SET_DRV))  p.pm_cfg.guitar_drive = 0.0;
        if (!(pm_set & PM_SET_LEAD)) p.pm_cfg.lead_mix = 1.0;
    }
#endif

    if (seed_set && p.seed_file) {
        fprintf(stderr, "error: -s and --seed-file are mutually exclusive\n");
        return 1;
    }
    if (input_strength_set && !p.input_path) {
        fprintf(stderr, "error: --input-strength requires --input FILE\n");
        return 1;
    }

    uint64_t total_frames = (uint64_t)llround(p.duration * SR);
    if (total_frames > MAX_WAV_FRAMES) {
        fprintf(stderr,
                "error: duration %.1fs exceeds standard RIFF/WAV 4 GiB limit "
                "(max %.0fs / %llu frames at %d Hz)\n",
                p.duration, floor(MAX_WAV_SECS), (unsigned long long)MAX_WAV_FRAMES, SR);
        return 1;
    }

    static WtfSeedResult seed_res;
    static WtfInputField input_field;
    if (p.seed_file || p.input_path) {
        char err[256];
        if (wtf_load_files(p.seed_file, p.input_path, &seed_res, &input_field, err, sizeof(err)) != 0) {
            fprintf(stderr, "error: %s\n", err);
            return 1;
        }
        if (seed_res.valid) {
            p.seed = seed_res.seed;
        }
    } else {
        memset(&seed_res, 0, sizeof(seed_res));
        memset(&input_field, 0, sizeof(input_field));
    }

    static Engine eng;
    engine_init(&eng, p, p.input_path ? &input_field : NULL);

    int    init_chord[3] = { eng.chord[0], eng.chord[1], eng.chord[2] };
    double init_energy = eng.energy;
    double init_tension = eng.tension;
    double init_fhn_v = eng.fhn_v;
    double init_macro_fatigue = eng.macro_fatigue;
    double init_theta[NUM_OSC];
    double init_key[12];
    for (int i = 0; i < NUM_OSC; i++) init_theta[i] = eng.theta[i];
    for (int i = 0; i < 12; i++) init_key[i] = eng.key_field[i];

    FILE *wav = fopen(p.out_path, "wb");
    if (!wav) {
        perror("fopen output");
        return 1;
    }

    write_wav_header(wav, (uint32_t)total_frames);

    const double fade_in_s  = p.duration < 8.0 ? p.duration * 0.15 : 2.2;
    const double fade_out_s = p.duration < 8.0 ? p.duration * 0.25 : 4.0;
    const int ctrl_div = SR / 100;

    unsigned char buf[1024 * 4];
    int bpos = 0;
    double peak = 0.0;
    double sq_sum = 0.0;

    for (uint64_t n = 0; n < total_frames; n++) {
        eng.t = (double)n / (double)SR;
        if ((n % (uint64_t)ctrl_div) == 0) {
            engine_control_tick(&eng, (double)ctrl_div / (double)SR);
        }

        double l, r;
        engine_sample(&eng, &l, &r);

        double env = 1.0;
        if (eng.t < fade_in_s) {
            double x = eng.t / fade_in_s;
            env = 0.5 - 0.5 * cos(M_PI * x);
        } else if (eng.t > p.duration - fade_out_s) {
            double x = clampd((p.duration - eng.t) / fade_out_s, 0.0, 1.0);
            env = 0.5 - 0.5 * cos(M_PI * x);
        }
        l *= env;
        r *= env;

        if (fabs(l) > peak) peak = fabs(l);
        if (fabs(r) > peak) peak = fabs(r);
        sq_sum += 0.5 * (l * l + r * r);

        int16_t sl = (int16_t)llround(clampd(l, -1.0, 1.0) * 32767.0);
        int16_t sr = (int16_t)llround(clampd(r, -1.0, 1.0) * 32767.0);
        buf[bpos++] = (unsigned char)(sl & 0xff);
        buf[bpos++] = (unsigned char)((sl >> 8) & 0xff);
        buf[bpos++] = (unsigned char)(sr & 0xff);
        buf[bpos++] = (unsigned char)((sr >> 8) & 0xff);

        if (bpos == sizeof(buf)) {
            fwrite(buf, 1, (size_t)bpos, wav);
            bpos = 0;
        }
    }
    if (bpos > 0) fwrite(buf, 1, (size_t)bpos, wav);
    fclose(wav);
    if (eng.logf) fclose(eng.logf);

    static const char *pc_names[12] = {
        "C","C#","D","Eb","E","F","F#","G","Ab","A","Bb","B"
    };
    if (seed_res.valid) {
        printf("seed_file: %s | bytes=%llu | sha256_64=%016llx | seed=%llu\n",
               p.seed_file,
               (unsigned long long)seed_res.bytes,
               (unsigned long long)seed_res.seed,
               (unsigned long long)seed_res.seed);
    }
    if (p.input_path) {
        printf("input: %s | strength=%.2f | bytes=%llu | lines=%llu (empty=%llu) | "
               "occ=%llu | anchors=%llu | dens=%.3f | sym=%.3f | hcl=%.3f | vcl=%.3f | "
               "rep=%.3f | asym=(%+.3f,%+.3f) | init=%s-%s-%s | E0=%.4f | T0=%.4f | "
               "v0=%+.4f | w0=%.4f\n",
               p.input_path, p.input_strength,
               (unsigned long long)input_field.bytes,
               (unsigned long long)input_field.lines,
               (unsigned long long)input_field.empty_lines,
               (unsigned long long)input_field.occupied,
               (unsigned long long)input_field.anchors,
               input_field.density, input_field.sym_ratio,
               input_field.h_cluster, input_field.v_cluster,
               input_field.line_repeat,
               input_field.horiz_asym, input_field.vert_asym,
               pc_names[init_chord[0]], pc_names[init_chord[1]], pc_names[init_chord[2]],
               init_energy, init_tension, init_fhn_v, init_macro_fatigue);
        printf("input_theta:");
        for (int i = 0; i < NUM_OSC; i++) printf(" %+.5f", init_theta[i]);
        printf("\ninput_key:");
        for (int i = 0; i < 12; i++) printf(" %.5f", init_key[i]);
        printf("\n");
    }

    double rms = sqrt(sq_sum / (double)(total_frames ? total_frames : 1));
    printf("wrote %s | %.1fs | seed=%llu | bpm=%.0f | chords=%d | notes=%d | "
           "motif=%d echo / %d mut | pulses=%d | peak=%.3f | rms=%.3f (%.1f dBFS)\n",
           p.out_path, p.duration, (unsigned long long)p.seed, p.bpm,
           eng.chord_changes, eng.notes_fired, eng.motif_repeats,
           eng.motif_mutations, eng.pulse_hits, peak, rms,
           20.0 * log10(rms + 1e-12));
    if (p.trace_hash || seed_res.valid || p.input_path) {
        int dom_k = 0;
        for (int i = 1; i < 12; i++) {
            if (eng.key_dom_ticks[i] > eng.key_dom_ticks[dom_k]) dom_k = i;
        }
        double dom_pct = eng.key_dom_total > 0
            ? (100.0 * (double)eng.key_dom_ticks[dom_k] / (double)eng.key_dom_total)
            : 0.0;
        printf("harmony: transitions=%d | rooted=%d | pcsets=%d | pcset_changes=%d | "
               "repeats=%d | key=%s (%.1f%%)\n",
               eng.chord_changes, eng.rooted_unique, eng.pcset_unique,
               eng.pcset_changes, eng.repeat_chords, pc_names[dom_k], dom_pct);
    }
    if (p.trace_hash) {
        printf("trace_hash=%016llx\n", (unsigned long long)eng.event_hash);
    }
    if (p.fugue.enabled) {
        printf("fugue: voices=%d | subjects=%d (decays=%d) | entries=%d "
               "(real=%d tonal=%d) | stretto=%d | cs=%d formed/%d entries | "
               "xforms: none=%d inv=%d aug=%d dim=%d frag=%d mut=%d transp=%d\n",
               eng.fugue.cfg.voices, eng.fugue.subjects_formed, eng.fugue.subject_decays,
               eng.fugue.entries_total, eng.fugue.real_answers, eng.fugue.tonal_answers,
               eng.fugue.stretto_events, eng.fugue.cs_formed, eng.fugue.cs_entries,
               eng.fugue.xform_counts[FG_XFORM_NONE], eng.fugue.xform_counts[FG_XFORM_INV],
               eng.fugue.xform_counts[FG_XFORM_AUG], eng.fugue.xform_counts[FG_XFORM_DIM],
               eng.fugue.xform_counts[FG_XFORM_FRAG], eng.fugue.xform_counts[FG_XFORM_MUT],
               eng.fugue.xform_counts[FG_XFORM_TRANSP]);
    }
    return 0;
}
