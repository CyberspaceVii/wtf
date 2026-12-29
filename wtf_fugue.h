/*
 * wtf_fugue.h - Optional emergent fugue / imitative counterpoint mode for wtf.c
 *
 * Captures recurring motifs from the base engine into bounded subject records,
 * schedules real/tonal answers across 2 or 3 independent voices, tracks optional
 * countersubjects, and applies state-driven transformations (transposition,
 * augmentation, diminution, fragmentation, stretto, mutation). Melodic
 * inversion (FG_XFORM_INV) is disallowed to preserve tonal clarity.
 *
 * Inactive unless --fugue is passed (no RNG draws, events, or audio changes).
 * Uses an independent SplitMix64 stream and fixed static buffers.
 * License: WTFPL (cyberspace7)
 */

#ifndef WTF_FUGUE_H
#define WTF_FUGUE_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FG_MAX_SUBJ    12
#define FG_MAX_CS      8
#define FG_HIST_LEN    24
#define FG_MAX_VOICES  3
#define FG_QUEUE_LEN   20

/* ---------- independent deterministic PRNG ---------- */

typedef struct {
    uint64_t s;
} FgRng;

static uint64_t fg_rng_u64(FgRng *r) {
    uint64_t z = (r->s += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

static double fg_rng_uni(FgRng *r) {
    return (double)(fg_rng_u64(r) >> 11) * (1.0 / 9007199254740992.0);
}

static double fg_rng_sym(FgRng *r) {
    return fg_rng_uni(r) * 2.0 - 1.0;
}

static uint64_t fg_hash_seed(uint64_t seed) {
    uint64_t z = seed ^ 0xf060e57a7e12345ULL;
    z += 0x9e3779b97f4a7c15ULL;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    z = z ^ (z >> 31);
    return z ? z : 0x7a1b2c3d4e5f6071ULL;
}

static double fg_clamp(double x, double lo, double hi) {
    return x < lo ? lo : (x > hi ? hi : x);
}

static int fg_iclamp(int x, int lo, int hi) {
    return x < lo ? lo : (x > hi ? hi : x);
}

/* ---------- configuration ---------- */

typedef struct {
    int enabled;            /* --fugue (boolean flag, default 0) */
    int voices;             /* --fugue-voices N (2..3, default 3) */
    double strength;        /* --fugue-strength (0..1, default 0.72) */
    double stretto;         /* --stretto (0..1, default 0.35) */
    double subject_memory;  /* --subject-memory (0..1, default 0.72) */
    double subject_mutation;/* --subject-mutation (0..1, default 0.28) */
} FugueConfig;

/* ---------- thematic data structures ---------- */

typedef struct {
    int valid;
    int midi;
    double t;
    double vel;
    int chord_root;
    int slot;
    int matched_motif;
} FgObsEvent;

typedef struct {
    int active;
    int len;                        /* 4..10 formed (max FG_MAX_SUBJ) */
    int rel_semi[FG_MAX_SUBJ];      /* signed intervals relative to note 0 */
    double onset_beats[FG_MAX_SUBJ];/* relative onset spacing in beats */
    double dur_beats[FG_MAX_SUBJ];  /* rough duration / articulation */
    double vel_rel[FG_MAX_SUBJ];    /* velocity ratio vs mean */
    double total_beats;
    int origin_root;                /* chord root pitch class at formation */
    int origin_key;                 /* dominant key_field pc at formation */
    int origin_midi;                /* initial pitch of subject statement */
    double confidence;              /* 0..1 */
    double strength;                /* 0..1 persistence */
    double fatigue;                 /* 0..2 builds on repeated identical entries */
    int entries;                    /* total entries performed */
    int mutations;                  /* mutations applied */
    int id;                         /* monotonic subject ID */
    double formed_t;
    double last_entry_t;
} FgSubject;

typedef struct {
    int active;
    int len;
    int rel_semi[FG_MAX_CS];
    double onset_beats[FG_MAX_CS];
    double vel_rel[FG_MAX_CS];
    double total_beats;
    double strength;
    double fatigue;
    int uses;
    int paired_subject_id;
} FgCountersubject;

typedef enum {
    FG_ROLE_NONE = 0,
    FG_ROLE_SUBJECT = 1,
    FG_ROLE_ANSWER = 2,
    FG_ROLE_FRAG = 3,
    FG_ROLE_CS = 4
} FgRole;

typedef enum {
    FG_ANS_NONE = 0,
    FG_ANS_REAL = 1,
    FG_ANS_TONAL = 2
} FgAnswerType;

typedef enum {
    FG_XFORM_NONE = 0,
    FG_XFORM_INV = 1,
    FG_XFORM_AUG = 2,
    FG_XFORM_DIM = 3,
    FG_XFORM_FRAG = 4,
    FG_XFORM_MUT = 5,
    FG_XFORM_TRANSP = 6
} FgXform;

typedef struct {
    int valid;
    int voice;          /* 0, 1, or 2 */
    int midi;
    double vel;
    double due_t;
    double dur_s;
    FgRole role;
    int entry_seq;      /* index in subject entry */
    int entry_len;
    int entry_id;       /* identifies one thematic statement */
} FgQueuedNote;

typedef struct {
    int lo_midi;
    int hi_midi;
    int last_midi;
    double last_t;
    double vel_p;
    double fatigue;
    int active_entry_id;
    FgRole active_role;
    double entry_end_t;
    double last_entry_t;
    /* Countersubject observation window */
    FgObsEvent cs_buf[FG_MAX_CS];
    int cs_count;
} FgVoiceState;

typedef enum {
    FG_ST_GATHERING = 0,
    FG_ST_EXPOSITION = 1,
    FG_ST_DEVELOPMENT = 2,
    FG_ST_RETURN = 3
} FgMacroState;

/* Voice 2 FM synth (tenor/alto) */
typedef struct {
    double freq;
    double target_freq;
    double phase_c;
    double phase_m;
    double env;
    double amp;
    double age;
    double decay;
    double mod_idx;
    double vib_phase;
    double pan_l;
    double pan_r;
} FgVoice3Synth;

typedef struct {
    FugueConfig cfg;
    FgRng rng;
    FgMacroState state;

    /* History of spontaneously generated motif events */
    FgObsEvent hist[FG_HIST_LEN];
    int hist_pos;
    int hist_count;
    double last_eval_t;

    /* Active thematic material */
    FgSubject subj;
    FgCountersubject cs;
    int next_subject_id;
    int next_entry_id;

    /* Exposition progress */
    int expo_step;      /* 0=need answer, 1=need v3 entry (if 3 voices), 2=done */
    double expo_next_t;
    int last_entry_voice;

    /* Scheduling queue (fixed slot array) */
    FgQueuedNote queue[FG_QUEUE_LEN];

    /* Independent voice states */
    FgVoiceState v[FG_MAX_VOICES];
    FgVoice3Synth v3;

    /* Voice 2 autonomous phase oscillator */
    double v3_theta;
    int64_t v3_last_wrap;

    /* Diagnostics counters */
    int subjects_formed;
    int entries_total;
    int real_answers;
    int tonal_answers;
    int stretto_events;
    int cs_formed;
    int cs_entries;
    int xform_counts[7];
    int subject_decays;
} FugueEngine;

static void fg_init(FugueEngine *f, uint64_t seed, FugueConfig cfg) {
    memset(f, 0, sizeof(*f));
    if (cfg.voices < 2) cfg.voices = 2;
    if (cfg.voices > FG_MAX_VOICES) cfg.voices = FG_MAX_VOICES;
    cfg.strength         = fg_clamp(cfg.strength, 0.0, 1.0);
    cfg.stretto          = fg_clamp(cfg.stretto, 0.0, 1.0);
    cfg.subject_memory   = fg_clamp(cfg.subject_memory, 0.0, 1.0);
    cfg.subject_mutation = fg_clamp(cfg.subject_mutation, 0.0, 1.0);
    f->cfg = cfg;
    f->rng.s = fg_hash_seed(seed);
    f->state = FG_ST_GATHERING;
    f->next_subject_id = 1;
    f->next_entry_id = 1;
    f->last_entry_voice = -1;

    /* Voice register bounds */
    f->v[0].lo_midi = 55; f->v[0].hi_midi = 81; f->v[0].last_midi = 64; /* G3..A5 */
    f->v[1].lo_midi = 62; f->v[1].hi_midi = 86; f->v[1].last_midi = 72; /* D4..D6 */
    f->v[2].lo_midi = 48; f->v[2].hi_midi = 70; f->v[2].last_midi = 57; /* C3..Bb4 */

    f->v3.pan_l = 0.80;
    f->v3.pan_r = 0.46;
    f->v3.freq = 220.0;
    f->v3.target_freq = 220.0;
    f->v3.decay = 0.9;
    f->v3_last_wrap = -1;
}

static const char *fg_role_name(FgRole r) {
    switch (r) {
        case FG_ROLE_SUBJECT: return "SUBJECT";
        case FG_ROLE_ANSWER:  return "ANSWER";
        case FG_ROLE_FRAG:    return "FRAG";
        case FG_ROLE_CS:      return "CS";
        default:              return "FREE";
    }
}

static const char *fg_ans_name(FgAnswerType a) {
    switch (a) {
        case FG_ANS_REAL:  return "REAL";
        case FG_ANS_TONAL: return "TONAL";
        default:           return "NONE";
    }
}

static const char *fg_xform_name(FgXform x) {
    switch (x) {
        case FG_XFORM_INV:    return "INV";
        case FG_XFORM_AUG:    return "AUG";
        case FG_XFORM_DIM:    return "DIM";
        case FG_XFORM_FRAG:   return "FRAG";
        case FG_XFORM_MUT:    return "MUT";
        case FG_XFORM_TRANSP: return "TRANSP";
        default:              return "NONE";
    }
}

static int fg_pc(int m) {
    return ((m % 12) + 12) % 12;
}

static void fg_format_intervals(const FgSubject *s, char *buf, size_t cap) {
    size_t pos = 0;
    buf[0] = '\0';
    for (int i = 0; i < s->len && pos + 6 < cap; i++) {
        int n = snprintf(buf + pos, cap - pos, "%s%+d", i == 0 ? "" : ":", s->rel_semi[i]);
        if (n > 0) pos += (size_t)n;
    }
}

static int fg_queue_push(FugueEngine *f, FgQueuedNote q) {
    for (int i = 0; i < FG_QUEUE_LEN; i++) {
        if (!f->queue[i].valid) {
            q.valid = 1;
            f->queue[i] = q;
            return 1;
        }
    }
    /* Bounded fallback: replace farthest-future event if full */
    int far_i = 0;
    double far_t = -1.0;
    for (int i = 0; i < FG_QUEUE_LEN; i++) {
        if (f->queue[i].due_t > far_t) {
            far_t = f->queue[i].due_t;
            far_i = i;
        }
    }
    if (q.due_t < far_t) {
        q.valid = 1;
        f->queue[far_i] = q;
        return 1;
    }
    return 0;
}

static void fg_clear_voice_queue(FugueEngine *f, int voice) {
    for (int i = 0; i < FG_QUEUE_LEN; i++) {
        if (f->queue[i].valid && f->queue[i].voice == voice) {
            f->queue[i].valid = 0;
        }
    }
}

static int fg_voice_has_queued(const FugueEngine *f, int voice) {
    for (int i = 0; i < FG_QUEUE_LEN; i++) {
        if (f->queue[i].valid && f->queue[i].voice == voice) return 1;
    }
    return 0;
}

/* Measure directional contour similarity between two relative-interval spans */
static double fg_contour_sim(const int *a, int na, const int *b, int nb) {
    int n = na < nb ? na : nb;
    if (n < 3) return 0.0;
    int match_dir = 0;
    double idiff = 0.0;
    for (int i = 1; i < n; i++) {
        int da = a[i] - a[i - 1];
        int db = b[i] - b[i - 1];
        if ((da > 0 && db > 0) || (da < 0 && db < 0) || (da == 0 && db == 0)) {
            match_dir++;
        }
        idiff += fabs((double)(da - db));
    }
    double dir_s = (double)match_dir / (double)(n - 1);
    double int_s = fg_clamp(1.0 - idiff / (double)((n - 1) * 6.0), 0.0, 1.0);
    return 0.55 * dir_s + 0.45 * int_s;
}

/* Compute average consonance of candidate intervals against chord root */
static double fg_subject_harmony_score(const int *midi, int n, int root_pc,
                                       const double consonance[12]) {
    if (n <= 0) return 0.0;
    double sum = 0.0;
    for (int i = 0; i < n; i++) {
        sum += consonance[fg_pc(midi[i] - root_pc)];
    }
    return sum / (double)n;
}

/* ---------- 1. Subject formation ---------- */

static void fg_observe_motif(FugueEngine *f, int midi, double t, double vel,
                             int chord_root, int slot, int matched_motif) {
    FgObsEvent ev;
    ev.valid = 1;
    ev.midi = midi;
    ev.t = t;
    ev.vel = vel;
    ev.chord_root = chord_root;
    ev.slot = slot;
    ev.matched_motif = matched_motif;
    f->hist[f->hist_pos] = ev;
    f->hist_pos = (f->hist_pos + 1) % FG_HIST_LEN;
    if (f->hist_count < FG_HIST_LEN) f->hist_count++;
    f->v[0].last_midi = midi;
    f->v[0].last_t = t;
}

static int fg_get_recent(const FugueEngine *f, int back_idx, FgObsEvent *out) {
    if (back_idx < 0 || back_idx >= f->hist_count) return 0;
    int idx = (f->hist_pos - 1 - back_idx + FG_HIST_LEN) % FG_HIST_LEN;
    *out = f->hist[idx];
    return out->valid;
}

static int fg_try_form_subject(FugueEngine *f, double now_t, double bpm,
                               const double consonance[12],
                               const double key_field[12],
                               FILE *logf) {
    if (f->hist_count < 5) return 0;
    if (now_t - f->last_eval_t < 1.1) return 0;
    f->last_eval_t = now_t;

    /* Dominant tonal center estimate */
    int key_pc = 0;
    for (int i = 1; i < 12; i++) {
        if (key_field[i] > key_field[key_pc]) key_pc = i;
    }

    double best_score = -1e9;
    FgSubject best;
    memset(&best, 0, sizeof(best));

    int max_len = f->hist_count < 10 ? f->hist_count : 10;
    double beat_s = 60.0 / fg_clamp(bpm, 45.0, 160.0);

    for (int len = 4; len <= max_len; len++) {
        FgObsEvent evs[FG_MAX_SUBJ];
        int midis[FG_MAX_SUBJ];
        int rel[FG_MAX_SUBJ];
        int ok = 1;
        for (int i = 0; i < len; i++) {
            if (!fg_get_recent(f, len - 1 - i, &evs[i])) { ok = 0; break; }
            midis[i] = evs[i].midi;
        }
        if (!ok) continue;

        double span_s = evs[len - 1].t - evs[0].t;
        double span_beats = span_s / beat_s;
        if (span_beats < 1.8 || span_beats > 11.5) continue;

        int m0 = midis[0];
        int distinct_pc = 0;
        int seen_pc[12] = {0};
        int leaps = 0, steps = 0, reps = 0, echoes = 0;
        double ioi_sum = 0.0, ioi_sq = 0.0;
        double v_sum = 0.0;
        double contour_span = 0.0;
        int lo = m0, hi = m0;

        for (int i = 0; i < len; i++) {
            rel[i] = midis[i] - m0;
            if (midis[i] < lo) lo = midis[i];
            if (midis[i] > hi) hi = midis[i];
            int pc = fg_pc(midis[i]);
            if (!seen_pc[pc]) { seen_pc[pc] = 1; distinct_pc++; }
            if (evs[i].matched_motif) echoes++;
            v_sum += evs[i].vel;
            if (i > 0) {
                int step = abs(midis[i] - midis[i - 1]);
                if (step == 0) reps++;
                else if (step <= 2) steps++;
                else if (step <= 7) leaps++;
                double ioi = (evs[i].t - evs[i - 1].t) / beat_s;
                ioi_sum += ioi;
                ioi_sq += ioi * ioi;
            }
        }
        if (distinct_pc < 3) continue;
        contour_span = (double)(hi - lo);

        /* 1. Recurrence score (motif echoes + contour similarity to earlier window) */
        double echo_s = fg_clamp((double)echoes / (double)len, 0.0, 1.0);
        double self_sim = 0.0;
        if (f->hist_count >= len + 4) {
            int earlier[FG_MAX_SUBJ];
            FgObsEvent e0;
            if (fg_get_recent(f, len + 3, &e0)) {
                int em0 = e0.midi;
                int elen = len < 8 ? len : 8;
                int eok = 1;
                for (int i = 0; i < elen; i++) {
                    FgObsEvent ex;
                    if (!fg_get_recent(f, len + 3 - i, &ex)) { eok = 0; break; }
                    earlier[i] = ex.midi - em0;
                }
                if (eok) self_sim = fg_contour_sim(rel, len, earlier, elen);
            }
        }
        double recur_s = 0.55 * echo_s + 0.45 * self_sim;

        /* 2. Rhythmic identity (variety of spacings/rests beats flat stream) */
        double mean_ioi = ioi_sum / (double)(len - 1);
        double var_ioi = (ioi_sq / (double)(len - 1)) - mean_ioi * mean_ioi;
        double rhy_s = fg_clamp(sqrt(var_ioi > 0.0 ? var_ioi : 0.0) * 1.35, 0.0, 1.0);

        /* 3. Melodic contour (balanced steps + 1..2 expressive leaps, 4..14 st span) */
        double step_r = (double)steps / (double)(len - 1);
        double span_s_val = (contour_span >= 4.0 && contour_span <= 14.0) ? 1.0 :
                            (contour_span < 4.0 ? contour_span / 4.0 : 0.65);
        double leap_bonus = (leaps >= 1 && leaps <= 3) ? 0.30 : 0.0;
        double contour_s = fg_clamp(0.45 * step_r + 0.35 * span_s_val + leap_bonus - 0.15 * reps, 0.0, 1.0);

        /* 4. Harmonic compatibility */
        double harm_s = fg_subject_harmony_score(midis, len, evs[0].chord_root, consonance);

        /* 5. Length preference (5..8 events) */
        double len_s = (len >= 5 && len <= 8) ? 1.0 : 0.72;

        /* 6. Distinctiveness */
        double dist_s = fg_clamp((double)distinct_pc / (double)len + 0.25, 0.0, 1.0);

        double score = 0.26 * recur_s
                     + 0.16 * rhy_s
                     + 0.22 * contour_s
                     + 0.18 * harm_s
                     + 0.10 * len_s
                     + 0.08 * dist_s;

        if (score > best_score) {
            best_score = score;
            memset(&best, 0, sizeof(best));
            best.active = 1;
            best.len = len;
            double v_mean = (v_sum / (double)len) + 1e-6;
            for (int i = 0; i < len; i++) {
                best.rel_semi[i] = rel[i];
                best.onset_beats[i] = (evs[i].t - evs[0].t) / beat_s;
                if (i + 1 < len) {
                    best.dur_beats[i] = fg_clamp((evs[i + 1].t - evs[i].t) / beat_s, 0.35, 3.0);
                } else {
                    best.dur_beats[i] = 1.0;
                }
                best.vel_rel[i] = fg_clamp(evs[i].vel / v_mean, 0.65, 1.35);
            }
            best.total_beats = span_beats + 0.75;
            best.origin_root = evs[0].chord_root;
            best.origin_key = key_pc;
            best.origin_midi = m0;
            best.confidence = fg_clamp(score * 1.15, 0.0, 1.0);
            best.strength = fg_clamp(0.55 + 0.45 * f->cfg.subject_memory, 0.3, 1.0);
            best.fatigue = 0.0;
            best.entries = 0;
            best.formed_t = now_t;
            best.last_entry_t = now_t;
        }
    }

    /* Promote once score clears threshold (lower after 8s gathering) */
    double thresh = (now_t > 8.0) ? (0.48 - 0.08 * f->cfg.strength) : (0.56 - 0.06 * f->cfg.strength);
    if (best.active && best_score >= thresh) {
        best.id = f->next_subject_id++;
        f->subj = best;
        f->state = FG_ST_EXPOSITION;
        f->expo_step = 0;
        f->expo_next_t = now_t + 1.35 * beat_s;
        f->last_entry_voice = 0;
        f->subjects_formed++;

        if (logf) {
            char iv[96];
            fg_format_intervals(&f->subj, iv, sizeof(iv));
            fprintf(logf, "%.3f,FG_SUBJECT_FORM,id=%d,len=%d,root=%d,key=%d,conf=%.2f,iv=%s\n",
                    now_t, f->subj.id, f->subj.len, f->subj.origin_root,
                    f->subj.origin_key, f->subj.confidence, iv);
        }
        return 1;
    }
    return 0;
}

/* ---------- 2. Real vs. Tonal answer builder ---------- */

static int fg_fit_register(int midi, int lo, int hi) {
    while (midi < lo) midi += 12;
    while (midi > hi) midi -= 12;
    return fg_iclamp(midi, lo, hi);
}

static FgAnswerType fg_build_answer(const FgSubject *s, int target_voice_lo,
                                    int target_voice_hi, int shift_semi,
                                    int chord_root,
                                    const double consonance[12],
                                    const double key_field[12],
                                    int out_midi[FG_MAX_SUBJ],
                                    int *out_adj_count) {
    double ksum = 1e-6;
    for (int i = 0; i < 12; i++) ksum += key_field[i];

    int anchor = fg_fit_register(s->origin_midi + shift_semi, target_voice_lo, target_voice_hi);

    /* Real answer: literal interval-preserving transposition */
    int real_m[FG_MAX_SUBJ];
    double real_score = 0.0;
    for (int i = 0; i < s->len; i++) {
        real_m[i] = fg_fit_register(anchor + s->rel_semi[i], target_voice_lo - 2, target_voice_hi + 2);
        int pc = fg_pc(real_m[i]);
        real_score += 0.65 * consonance[fg_pc(pc - chord_root)] + 2.2 * (key_field[pc] / ksum);
    }

    /* Tonal answer: limited adjustments keeping prevailing tonal center & head 5th<->4th */
    int tonal_m[FG_MAX_SUBJ];
    double tonal_score = 0.0;
    int adjs = 0;
    for (int i = 0; i < s->len; i++) {
        int rm = real_m[i];
        int best_m = rm;
        double best_sc = 0.65 * consonance[fg_pc(rm - chord_root)] + 2.2 * (key_field[fg_pc(rm)] / ksum);

        /* Head-mutation check: +/-7 opening leap -> +/-5. */
        if (i == 1 && abs(s->rel_semi[1] - s->rel_semi[0]) == 7) {
            int cand = rm + (s->rel_semi[1] > 0 ? -2 : 2);
            double sc = 0.65 * consonance[fg_pc(cand - chord_root)]
                      + 2.2 * (key_field[fg_pc(cand)] / ksum) + 0.14;
            if (sc >= best_sc - 0.02) {
                best_m = cand;
                best_sc = sc;
            }
        } else {
            /* Gentle +/-1 semitone tonal pull only if it substantially improves key/chord fit */
            for (int d = -1; d <= 1; d += 2) {
                int cand = rm + d;
                /* Preserve contour direction relative to previous note */
                if (i > 0) {
                    int od = s->rel_semi[i] - s->rel_semi[i - 1];
                    int nd = cand - tonal_m[i - 1];
                    if ((od > 0 && nd <= 0) || (od < 0 && nd >= 0)) continue;
                }
                double sc = 0.65 * consonance[fg_pc(cand - chord_root)]
                          + 2.2 * (key_field[fg_pc(cand)] / ksum) - 0.14;
                if (sc > best_sc) {
                    best_sc = sc;
                    best_m = cand;
                }
            }
        }
        if (best_m != rm) adjs++;
        tonal_m[i] = best_m;
        tonal_score += best_sc;
    }

    if (adjs > 0 && tonal_score > real_score + 0.04) {
        for (int i = 0; i < s->len; i++) out_midi[i] = tonal_m[i];
        if (out_adj_count) *out_adj_count = adjs;
        return FG_ANS_TONAL;
    }
    for (int i = 0; i < s->len; i++) out_midi[i] = real_m[i];
    if (out_adj_count) *out_adj_count = 0;
    return FG_ANS_REAL;
}

/* ---------- 3. Countersubject capture ---------- */

static void fg_observe_counter_voice(FugueEngine *f, int voice, int midi,
                                     double t, double vel, int chord_root,
                                     const double consonance[12], FILE *logf) {
    if (voice < 0 || voice >= f->cfg.voices) return;
    FgVoiceState *vs = &f->v[voice];
    vs->last_midi = midi;
    vs->last_t = t;

    /* Capture countersubject candidates when ANOTHER voice is delivering subject/answer */
    if (!f->subj.active || vs->active_role == FG_ROLE_SUBJECT || vs->active_role == FG_ROLE_ANSWER) {
        return;
    }
    int other_delivering = 0;
    int other_midi = midi;
    for (int k = 0; k < f->cfg.voices; k++) {
        if (k == voice) continue;
        if ((f->v[k].active_role == FG_ROLE_SUBJECT || f->v[k].active_role == FG_ROLE_ANSWER)
            && t < f->v[k].entry_end_t) {
            other_delivering = 1;
            other_midi = f->v[k].last_midi;
            break;
        }
    }
    if (!other_delivering) {
        vs->cs_count = 0;
        return;
    }

    if (vs->cs_count < FG_MAX_CS) {
        FgObsEvent ev = { 1, midi, t, vel, chord_root, 0, 0 };
        vs->cs_buf[vs->cs_count++] = ev;
    }

    /* Promote countersubject once >= 5 consonant counter-notes accumulate */
    if (vs->cs_count >= 5 && (!f->cs.active || f->cs.fatigue > 0.85)) {
        double cons_sum = 0.0;
        int distinct = 0;
        int seen[12] = {0};
        double v_sum = 0.0;
        for (int i = 0; i < vs->cs_count; i++) {
            int pc = fg_pc(vs->cs_buf[i].midi);
            if (!seen[pc]) { seen[pc] = 1; distinct++; }
            cons_sum += 0.5 * consonance[fg_pc(pc - chord_root)]
                      + 0.5 * consonance[fg_pc(vs->cs_buf[i].midi - other_midi)];
            v_sum += vs->cs_buf[i].vel;
        }
        double avg_c = cons_sum / (double)vs->cs_count;
        if (distinct >= 3 && avg_c > 0.42) {
            double beat_s = 0.68; /* normalized approximate */
            int m0 = vs->cs_buf[0].midi;
            f->cs.active = 1;
            f->cs.len = vs->cs_count;
            double v_mean = v_sum / (double)vs->cs_count + 1e-6;
            for (int i = 0; i < vs->cs_count; i++) {
                f->cs.rel_semi[i] = vs->cs_buf[i].midi - m0;
                f->cs.onset_beats[i] = (vs->cs_buf[i].t - vs->cs_buf[0].t) / beat_s;
                f->cs.vel_rel[i] = fg_clamp(vs->cs_buf[i].vel / v_mean, 0.65, 1.30);
            }
            f->cs.total_beats = f->cs.onset_beats[f->cs.len - 1] + 0.8;
            f->cs.strength = 0.55 + 0.35 * f->cfg.strength;
            f->cs.fatigue = 0.0;
            f->cs.uses = 0;
            f->cs.paired_subject_id = f->subj.id;
            f->cs_formed++;
            if (logf) {
                fprintf(logf, "%.3f,FG_CS_FORM,voice=%d,subj_id=%d,len=%d,cons=%.2f\n",
                        t, voice, f->subj.id, f->cs.len, avg_c);
            }
        }
        vs->cs_count = 0;
    }
}

/* ---------- 4. Schedule subject, answer, fragment, or countersubject entry ---------- */

static void fg_schedule_entry(FugueEngine *f, int voice, double start_t,
                              double bpm, FgRole role, int shift_semi,
                              FgXform xform, int is_stretto,
                              int chord_root,
                              const double consonance[12],
                              const double key_field[12],
                              FILE *logf) {
    if (!f->subj.active || voice < 0 || voice >= f->cfg.voices) return;
    double beat_s = 60.0 / fg_clamp(bpm, 45.0, 160.0);
    FgVoiceState *vs = &f->v[voice];

    /* Build transformed melodic sequence */
    int midis[FG_MAX_SUBJ];
    double onsets[FG_MAX_SUBJ];
    double durs[FG_MAX_SUBJ];
    double vels[FG_MAX_SUBJ];
    int len = f->subj.len;
    FgAnswerType ans_type = FG_ANS_NONE;
    int adj_count = 0;

    if (role == FG_ROLE_CS && f->cs.active) {
        len = f->cs.len;
        int anchor = fg_fit_register(f->subj.origin_midi + shift_semi + 12,
                                     vs->lo_midi, vs->hi_midi);
        for (int i = 0; i < len; i++) {
            midis[i] = fg_fit_register(anchor + f->cs.rel_semi[i], vs->lo_midi, vs->hi_midi);
            onsets[i] = f->cs.onset_beats[i];
            durs[i] = 0.85;
            vels[i] = 0.62 * f->cs.vel_rel[i];
        }
        f->cs.uses++;
        f->cs.fatigue = fg_clamp(f->cs.fatigue + 0.32, 0.0, 1.8);
        f->cs_entries++;
    } else if (role == FG_ROLE_ANSWER) {
        ans_type = fg_build_answer(&f->subj, vs->lo_midi, vs->hi_midi, shift_semi,
                                   chord_root, consonance, key_field, midis, &adj_count);
        for (int i = 0; i < len; i++) {
            onsets[i] = f->subj.onset_beats[i];
            durs[i] = f->subj.dur_beats[i];
            vels[i] = 0.78 * f->subj.vel_rel[i];
        }
        if (ans_type == FG_ANS_REAL) f->real_answers++;
        else if (ans_type == FG_ANS_TONAL) f->tonal_answers++;
    } else {
        int anchor = fg_fit_register(f->subj.origin_midi + shift_semi, vs->lo_midi, vs->hi_midi);
        for (int i = 0; i < len; i++) {
            int iv = f->subj.rel_semi[i];
            midis[i] = fg_fit_register(anchor + iv, vs->lo_midi, vs->hi_midi);
            onsets[i] = f->subj.onset_beats[i];
            durs[i] = f->subj.dur_beats[i];
            vels[i] = 0.80 * f->subj.vel_rel[i];
        }
    }

    /* Apply rhythmic / developmental transformations */
    if (xform == FG_XFORM_AUG) {
        for (int i = 0; i < len; i++) { onsets[i] *= 1.5; durs[i] *= 1.45; }
    } else if (xform == FG_XFORM_DIM) {
        for (int i = 0; i < len; i++) { onsets[i] *= 0.67; durs[i] *= 0.72; }
    } else if (xform == FG_XFORM_FRAG && len >= 4) {
        int keep = fg_iclamp(len / 2 + 1, 3, len - 1);
        int from_tail = (fg_rng_uni(&f->rng) < 0.45);
        if (from_tail) {
            double t0 = onsets[len - keep];
            for (int i = 0; i < keep; i++) {
                midis[i] = midis[len - keep + i];
                onsets[i] = onsets[len - keep + i] - t0;
                durs[i] = durs[len - keep + i];
                vels[i] = vels[len - keep + i];
            }
        }
        len = keep;
    } else if (xform == FG_XFORM_MUT && len >= 3) {
        int mut_i = 1 + (int)(fg_rng_uni(&f->rng) * (double)(len - 2));
        int dir = (fg_rng_uni(&f->rng) < 0.5) ? 1 : -1;
        midis[mut_i] = fg_iclamp(midis[mut_i] + dir * (fg_rng_uni(&f->rng) < 0.6 ? 1 : 2),
                                 vs->lo_midi, vs->hi_midi);
        f->subj.mutations++;
    }

    /* Clear any stale queued events on this voice and enqueue fresh statement */
    fg_clear_voice_queue(f, voice);
    int eid = f->next_entry_id++;
    double end_t = start_t;
    for (int i = 0; i < len; i++) {
        FgQueuedNote q;
        memset(&q, 0, sizeof(q));
        q.voice = voice;
        q.midi = midis[i];
        q.vel = fg_clamp(vels[i], 0.25, 0.96);
        q.due_t = start_t + onsets[i] * beat_s;
        q.dur_s = fg_clamp(durs[i] * beat_s, 0.16, 2.6);
        q.role = role;
        q.entry_seq = i;
        q.entry_len = len;
        q.entry_id = eid;
        fg_queue_push(f, q);
        if (q.due_t + q.dur_s > end_t) end_t = q.due_t + q.dur_s;
    }

    vs->active_entry_id = eid;
    vs->active_role = role;
    vs->entry_end_t = end_t;
    vs->last_entry_t = start_t;
    vs->fatigue = fg_clamp(vs->fatigue + 0.35, 0.0, 1.8);

    f->last_entry_voice = voice;
    f->entries_total++;
    f->xform_counts[xform]++;
    if (is_stretto) f->stretto_events++;
    if (role == FG_ROLE_SUBJECT || role == FG_ROLE_ANSWER) {
        f->subj.entries++;
        f->subj.last_entry_t = start_t;
        double fat_add = (xform == FG_XFORM_NONE) ? 0.30 : 0.14;
        f->subj.fatigue = fg_clamp(f->subj.fatigue + fat_add * (1.2 - 0.55 * f->cfg.subject_memory),
                                   0.0, 2.0);
    }

    if (logf) {
        fprintf(logf,
                "%.3f,FG_ENTRY,id=%d,voice=V%d,role=%s,ans=%s,adj=%d,xform=%s,shift=%+d,len=%d,stretto=%d,fat=%.2f\n",
                start_t, f->subj.id, voice, fg_role_name(role),
                fg_ans_name(ans_type), adj_count, fg_xform_name(xform),
                shift_semi, len, is_stretto, f->subj.fatigue);
    }
}

/* ---------- 5. Control-rate fugal coordination (~100 Hz) ---------- */

static void fg_control_tick(FugueEngine *f, double now_t, double dt, double bpm,
                            double energy, double tension, int chord_root,
                            const double consonance[12],
                            const double key_field[12], FILE *logf) {
    /* Gentle recovery of voice/subject/cs fatigue */
    double df_v = exp(-dt / 8.0);
    for (int i = 0; i < FG_MAX_VOICES; i++) {
        f->v[i].fatigue *= df_v;
        if (f->v[i].active_role != FG_ROLE_NONE && now_t > f->v[i].entry_end_t + 0.35
            && !fg_voice_has_queued(f, i)) {
            f->v[i].active_role = FG_ROLE_NONE;
        }
    }
    if (f->subj.active) {
        double mem_tau = 18.0 + 42.0 * f->cfg.subject_memory;
        f->subj.fatigue *= exp(-dt / mem_tau);
        /* Retire heavily fatigued subject only when old enough so new motifs arise */
        double age = now_t - f->subj.formed_t;
        if (age > 24.0 + 36.0 * f->cfg.subject_memory &&
            f->subj.entries >= 6 && f->subj.fatigue > 1.35) {
            if (logf) {
                fprintf(logf, "%.3f,FG_SUBJECT_DECAY,id=%d,entries=%d,mut=%d,fat=%.2f\n",
                        now_t, f->subj.id, f->subj.entries, f->subj.mutations, f->subj.fatigue);
            }
            f->subj.active = 0;
            f->state = FG_ST_GATHERING;
            f->subject_decays++;
        }
    }
    if (f->cs.active) f->cs.fatigue *= exp(-dt / 16.0);

    double beat_s = 60.0 / fg_clamp(bpm, 45.0, 160.0);

    /* State transitions: emergent exposition -> development -> return */
    if (f->state == FG_ST_GATHERING) {
        fg_try_form_subject(f, now_t, bpm, consonance, key_field, logf);
        return;
    }

    if (f->state == FG_ST_EXPOSITION && now_t >= f->expo_next_t) {
        if (f->expo_step == 0) {
            /* Answer in Voice 1 at dominant (+7 semitones) */
            fg_schedule_entry(f, 1, now_t + 0.05, bpm, FG_ROLE_ANSWER, 7,
                              FG_XFORM_NONE, 0, chord_root, consonance, key_field, logf);
            f->expo_step = (f->cfg.voices >= 3) ? 1 : 2;
            f->expo_next_t = now_t + fg_clamp(f->subj.total_beats * (1.0 - 0.35 * f->cfg.stretto),
                                              2.0, 8.5) * beat_s;
        } else if (f->expo_step == 1 && f->cfg.voices >= 3) {
            /* V2 enters an octave below tonic */
            int is_str = (now_t < f->v[1].entry_end_t - 0.3);
            fg_schedule_entry(f, 2, now_t + 0.05, bpm, FG_ROLE_SUBJECT, -12,
                              FG_XFORM_NONE, is_str, chord_root, consonance, key_field, logf);
            if (f->cs.active && !fg_voice_has_queued(f, 1)) {
                fg_schedule_entry(f, 1, now_t + 0.15, bpm, FG_ROLE_CS, 0,
                                  FG_XFORM_NONE, 0, chord_root, consonance, key_field, logf);
            }
            f->expo_step = 2;
            f->expo_next_t = now_t + fg_clamp(f->subj.total_beats * 0.9, 2.5, 9.0) * beat_s;
        } else {
            f->state = FG_ST_DEVELOPMENT;
        }
        return;
    }

    if (f->state == FG_ST_DEVELOPMENT || f->state == FG_ST_RETURN) {
        double min_gap = (5.4 - 2.2 * f->cfg.stretto - 0.8 * f->cfg.strength) * beat_s;
        double gap_floor = (f->cfg.stretto > 0.70) ? 1.75 : 2.55;
        if (min_gap < gap_floor) min_gap = gap_floor;
        if (now_t - f->subj.last_entry_t < min_gap) return;

        /* Check if a voice is free (or stretto permits staggered overlap) */
        int delivering = 0;
        for (int i = 0; i < f->cfg.voices; i++) {
            if (now_t < f->v[i].entry_end_t) delivering++;
        }
        int allow_stretto = (delivering == 1) &&
                            (fg_rng_uni(&f->rng) < f->cfg.stretto * (0.40 + 0.50 * energy));
        if (delivering > 0 && !allow_stretto) return;

        /* Entry probability modulated by --fugue-strength and energy */
        double p_enter = (0.18 + 0.58 * f->cfg.strength + 0.18 * energy) * dt;
        if (fg_rng_uni(&f->rng) > p_enter) return;

        /* Pick least-recently-used eligible voice (different from last entry voice) */
        int voice = -1;
        double best_score = -1e9;
        for (int i = 0; i < f->cfg.voices; i++) {
            if (i == f->last_entry_voice) continue;
            if (fg_voice_has_queued(f, i) && !allow_stretto) continue;
            double idle = now_t - f->v[i].last_entry_t;
            double sc = idle - 4.0 * f->v[i].fatigue + 0.8 * fg_rng_uni(&f->rng);
            if (sc > best_score) { best_score = sc; voice = i; }
        }
        if (voice < 0) return;

        /* Choose transformation driven by live energy, tension, and fatigue */
        FgXform xform = FG_XFORM_NONE;
        FgRole role = (fg_rng_uni(&f->rng) < 0.48) ? FG_ROLE_ANSWER : FG_ROLE_SUBJECT;
        int shift = (role == FG_ROLE_ANSWER) ? 7 : 0;

        double r = fg_rng_uni(&f->rng);
        if (f->subj.fatigue > 0.55 && r < 0.28) {
            xform = FG_XFORM_FRAG;
            role = FG_ROLE_FRAG;
            shift = ((chord_root - f->subj.origin_root + 12) % 12);
            if (shift > 6) shift -= 12;
        } else if (energy > 0.68 && r < 0.46) {
            xform = FG_XFORM_DIM;
        } else if (energy < 0.48 && r < 0.46) {
            xform = FG_XFORM_AUG;
        } else if (tension > 0.34 && r < 0.62) {
            /* Redirect tension development to chord-aligned transposition instead of inversion. */
            shift = ((chord_root - f->subj.origin_root + 12) % 12);
            if (shift > 6) shift -= 12;
            role = FG_ROLE_SUBJECT;
            xform = (shift != 0) ? FG_XFORM_TRANSP : FG_XFORM_NONE;
        } else if (f->cfg.subject_mutation > 0.05 &&
                   r < 0.62 + 0.30 * f->cfg.subject_mutation) {
            xform = FG_XFORM_MUT;
        } else {
            static const int shifts[4] = { 0, 7, 5, -3 };
            shift = shifts[(int)(fg_rng_uni(&f->rng) * 4.0) % 4];
            if (shift != 0 && shift != 7) xform = FG_XFORM_TRANSP;
        }

        int is_str = (delivering > 0) ? 1 : 0;
        fg_schedule_entry(f, voice, now_t + 0.04, bpm, role, shift,
                          xform, is_str, chord_root, consonance, key_field, logf);

        /* Pair recurring countersubject on a different free voice when available */
        if (f->cs.active && f->cs.fatigue < 1.1 && fg_rng_uni(&f->rng) < 0.45 * f->cfg.strength) {
            for (int i = 0; i < f->cfg.voices; i++) {
                if (i == voice || i == f->last_entry_voice) continue;
                if (!fg_voice_has_queued(f, i) && now_t >= f->v[i].entry_end_t) {
                    fg_schedule_entry(f, i, now_t + 0.12, bpm, FG_ROLE_CS, 0,
                                      FG_XFORM_NONE, 0, chord_root, consonance, key_field, logf);
                    break;
                }
            }
        }
    }
}

static int fg_voice_delivering(const FugueEngine *f, int voice, double now_t) {
    if (!f->cfg.enabled || voice < 0 || voice >= f->cfg.voices) return 0;
    if (f->v[voice].active_role != FG_ROLE_NONE && now_t < f->v[voice].entry_end_t + 0.12) {
        return 1;
    }
    return fg_voice_has_queued(f, voice);
}

static int fg_pop_due(FugueEngine *f, int voice, double now_t, FgQueuedNote *out) {
    int best_i = -1;
    double best_t = 1e18;
    for (int i = 0; i < FG_QUEUE_LEN; i++) {
        FgQueuedNote *q = &f->queue[i];
        if (!q->valid || q->voice != voice || q->due_t > now_t) continue;
        if (q->due_t < best_t) {
            best_t = q->due_t;
            best_i = i;
        }
    }
    if (best_i < 0) return 0;
    *out = f->queue[best_i];
    f->queue[best_i].valid = 0;
    return 1;
}

/* Contrapuntal scoring bonus for free notes */
static double fg_counterpoint_bonus(const FugueEngine *f, int voice, int cand_midi,
                                    int prev_midi, const double consonance[12]) {
    if (!f->cfg.enabled) return 0.0;
    double bonus = 0.0;
    double w = 0.42 * f->cfg.strength;
    int step = cand_midi - prev_midi;
    for (int k = 0; k < f->cfg.voices; k++) {
        if (k == voice) continue;
        int om = f->v[k].last_midi;
        int dist = abs(cand_midi - om);
        /* Penalize unison/m2 spacing */
        if (dist < 2) bonus -= 0.75 * w;
        else if (dist >= 4 && dist <= 16) bonus += 0.25 * w;
        /* Contrary / oblique motion relative to active voice */
        if (step * f->v[k].vel_p < 0) bonus += 0.45 * w;
        else if (step == 0 && fabs(f->v[k].vel_p) > 0.5) bonus += 0.18 * w;
        /* Inter-voice harmonic consonance (Plomp-Levelt) */
        bonus += 0.55 * w * consonance[fg_pc(cand_midi - om)];
    }
    return bonus;
}

/* ---------- 6. Dedicated third contrapuntal voice synthesis ---------- */

static void fg_v3_trigger(FgVoice3Synth *v3, int midi, double vel, double dur_s, double energy) {
    v3->target_freq = 440.0 * pow(2.0, ((double)midi - 69.0) / 12.0);
    if (v3->freq < 40.0) v3->freq = v3->target_freq;
    v3->age = 0.0;
    v3->amp = (0.072 + 0.072 * vel) * (0.78 + 0.26 * energy);
    v3->decay = fg_clamp(dur_s * 1.10, 0.35, 1.8);
    v3->mod_idx = 0.35 + 0.65 * vel * energy;
    v3->env = fg_clamp(v3->env + 0.72, 0.0, 1.0);
}

static void fg_v3_sample(FgVoice3Synth *v3, double dt, double *out_l, double *out_r) {
    if (v3->env < 0.0005) { *out_l = 0.0; *out_r = 0.0; return; }
    v3->freq += (v3->target_freq - v3->freq) * (12.0 * dt);
    v3->vib_phase += 6.283185307179586 * 4.3 * dt;
    v3->age += dt;
    double vib = 1.0 + 0.0028 * fg_clamp((v3->age - 0.14) * 1.6, 0.0, 1.0) * sin(v3->vib_phase);
    v3->env *= exp(-dt / (v3->decay > 0.15 ? v3->decay : 0.8));
    double att = fg_clamp(v3->age / 0.022, 0.0, 1.0);
    att = att * att * (3.0 - 2.0 * att);
    /* 1:1 FM + 2nd harmonic tenor/alto voice */
    v3->phase_m += 6.283185307179586 * (v3->freq * vib * 1.0) * dt;
    v3->phase_c += 6.283185307179586 * (v3->freq * vib) * dt;
    double idx = v3->mod_idx * exp(-v3->age / 0.32);
    double s = (0.78 * sin(v3->phase_c + idx * sin(v3->phase_m))
              + 0.22 * sin(2.0 * v3->phase_c)) * v3->env * att * v3->amp;
    *out_l = s * v3->pan_l;
    *out_r = s * v3->pan_r;
}

#endif /* WTF_FUGUE_H */
