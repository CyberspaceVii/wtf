/*
 * wtf_input.h - File-based seeding (SHA-256) and structural input analysis
 *
 * Provides two independent, zero-dependency, bounded-memory streaming modules:
 *   1. FIPS 180-4 SHA-256 content hashing (--seed-file FILE | -)
 *      Uses the first 8 digest bytes (big-endian) as the uint64 seed,
 *      matching `sha256sum FILE | cut -c1-16`.
 *   2. 2D structural occupancy field (--input FILE | -)
 *      Single-pass fold into a 12x16 lattice (12 pitch-class rows x 16
 *      phase columns) plus spatial stats and column Fourier phase modes.
 *
 * Bounded O(1) memory; ignores filenames/metadata.
 *
 * License: WTFPL (cyberspace7)
 */

#ifndef WTF_INPUT_H
#define WTF_INPUT_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifndef WTF_INPUT_TAU
#define WTF_INPUT_TAU (2.0 * 3.14159265358979323846)
#endif

#define WTF_IN_ROWS      12
#define WTF_IN_COLS      16
#define WTF_IN_COLBITS   256   /* vertical-adjacency column bitmap width */
#define WTF_IN_HIST_LINES 8    /* recent non-empty line hashes for repetition */

/* ---------- FIPS 180-4 SHA-256 ---------- */

typedef struct {
    uint32_t state[8];
    uint64_t bitcount;
    uint8_t  buf[64];
    size_t   buflen;
} WtfSha256;

static const uint32_t wtf_sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static uint32_t wtf_rotr32(uint32_t x, unsigned int n) {
    return (x >> n) | (x << (32u - n));
}

static void wtf_sha256_block(WtfSha256 *ctx, const uint8_t blk[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)blk[i * 4]     << 24)
             | ((uint32_t)blk[i * 4 + 1] << 16)
             | ((uint32_t)blk[i * 4 + 2] <<  8)
             | ((uint32_t)blk[i * 4 + 3]);
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = wtf_rotr32(w[i - 15], 7) ^ wtf_rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = wtf_rotr32(w[i - 2], 17) ^ wtf_rotr32(w[i - 2], 19)  ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];

    for (int i = 0; i < 64; i++) {
        uint32_t S1 = wtf_rotr32(e, 6) ^ wtf_rotr32(e, 11) ^ wtf_rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + wtf_sha256_k[i] + w[i];
        uint32_t S0 = wtf_rotr32(a, 2) ^ wtf_rotr32(a, 13) ^ wtf_rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }

    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void wtf_sha256_init(WtfSha256 *ctx) {
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
    ctx->bitcount = 0;
    ctx->buflen = 0;
}

static void wtf_sha256_update(WtfSha256 *ctx, const uint8_t *data, size_t len) {
    ctx->bitcount += (uint64_t)len * 8u;
    while (len > 0) {
        size_t take = 64u - ctx->buflen;
        if (take > len) take = len;
        memcpy(ctx->buf + ctx->buflen, data, take);
        ctx->buflen += take;
        data += take;
        len -= take;
        if (ctx->buflen == 64u) {
            wtf_sha256_block(ctx, ctx->buf);
            ctx->buflen = 0;
        }
    }
}

static void wtf_sha256_final(WtfSha256 *ctx, uint8_t digest[32]) {
    uint64_t bits = ctx->bitcount;
    ctx->buf[ctx->buflen++] = 0x80u;
    if (ctx->buflen > 56u) {
        while (ctx->buflen < 64u) ctx->buf[ctx->buflen++] = 0u;
        wtf_sha256_block(ctx, ctx->buf);
        ctx->buflen = 0;
    }
    while (ctx->buflen < 56u) ctx->buf[ctx->buflen++] = 0u;
    for (int i = 0; i < 8; i++) {
        ctx->buf[56 + i] = (uint8_t)((bits >> (56 - 8 * i)) & 0xffu);
    }
    wtf_sha256_block(ctx, ctx->buf);
    for (int i = 0; i < 8; i++) {
        digest[i * 4]     = (uint8_t)((ctx->state[i] >> 24) & 0xffu);
        digest[i * 4 + 1] = (uint8_t)((ctx->state[i] >> 16) & 0xffu);
        digest[i * 4 + 2] = (uint8_t)((ctx->state[i] >>  8) & 0xffu);
        digest[i * 4 + 3] = (uint8_t)( ctx->state[i]        & 0xffu);
    }
}

static uint64_t wtf_sha256_u64_be(const uint8_t digest[32]) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) {
        v = (v << 8) | (uint64_t)digest[i];
    }
    return v;
}

typedef struct {
    int      valid;
    uint64_t bytes;
    uint8_t  digest[32];
    uint64_t seed;
} WtfSeedResult;

/* ---------- 2D structural input field ---------- */

typedef struct {
    /* Raw bounded counters */
    uint64_t bytes;
    uint64_t lines;
    uint64_t non_empty_lines;
    uint64_t empty_lines;
    uint64_t occupied;
    uint64_t internal_ws;
    uint64_t anchors;       /* '#' attractors */
    uint64_t sym_chars;     /* non-alnum ASCII punctuation/operators (excluding '#') */
    uint64_t non_ascii;     /* bytes >= 0x80 */
    uint64_t h_adj;         /* horizontally adjacent occupied pairs */
    uint64_t v_adj;         /* vertically adjacent occupied pairs (cols 0..255) */
    uint64_t line_repeats;  /* non-empty lines matching recent 8 lines */
    uint64_t max_col;       /* 1-based max ink column */
    uint64_t indent_diff_sum;
    uint64_t indent_samples;

    /* Bounded 2D field: 12 pitch-class rows x 16 rhythmic-phase columns */
    double   field[WTF_IN_ROWS][WTF_IN_COLS];
    double   coarse_row[WTF_IN_ROWS]; /* order-preserving dyadic vertical envelope */
    uint64_t coarse_h;
    uint64_t anchor_row[WTF_IN_ROWS];

    /* Weighted spatial moments */
    double   sum_x;
    double   sum_y;
    double   sum_w;

    /* Streaming scanner state */
    uint64_t cur_row;
    uint64_t cur_col;
    int      cur_saw_cr;
    int      cur_has_ink;
    int      cur_in_indent;
    int      cur_prev_ink;
    uint64_t cur_indent;
    uint64_t cur_ws_pending;
    uint8_t  prev_col_ink[WTF_IN_COLBITS / 8];
    uint8_t  cur_col_ink[WTF_IN_COLBITS / 8];
    uint64_t cur_line_hash;
    uint64_t last_ink_hash;
    uint64_t recent_hashes[WTF_IN_HIST_LINES];
    int      recent_pos;
    int      recent_count;
    uint64_t prev_indent;
    int      has_prev_indent;

    /* Finalized normalized features */
    int      has_ink;
    double   density;
    double   empty_ratio;
    double   anchor_density;
    double   sym_ratio;
    double   h_cluster;
    double   v_cluster;
    double   line_repeat;
    double   indent_activity;
    double   horiz_asym;
    double   vert_asym;
    double   row_share[WTF_IN_ROWS];
    double   col_share[WTF_IN_COLS];
    double   row_entropy;
    double   col_entropy;
    double   osc_phase[5];  /* negative-wrapped phase offsets in [-0.75*TAU, 0] */
} WtfInputField;

static double wtf_in_clamp(double x, double lo, double hi) {
    return x < lo ? lo : (x > hi ? hi : x);
}

static void wtf_input_init(WtfInputField *st) {
    memset(st, 0, sizeof(*st));
    st->coarse_h = 1u;
    st->cur_in_indent = 1;
    st->cur_line_hash = 14695981039346656037ULL;
    st->last_ink_hash = 14695981039346656037ULL;
}

static void wtf_input_end_line(WtfInputField *st) {
    st->lines++;
    if (st->cur_has_ink) {
        st->non_empty_lines++;
        if (st->has_prev_indent) {
            uint64_t diff = (st->cur_indent >= st->prev_indent)
                ? (st->cur_indent - st->prev_indent)
                : (st->prev_indent - st->cur_indent);
            st->indent_diff_sum += (diff > 32u ? 32u : diff);
            st->indent_samples++;
        }
        st->prev_indent = st->cur_indent;
        st->has_prev_indent = 1;

        /* Check against recent non-empty line hashes (trimmed of trailing ws) */
        int found = 0;
        for (int i = 0; i < st->recent_count; i++) {
            if (st->recent_hashes[i] == st->last_ink_hash) {
                found = 1;
                break;
            }
        }
        if (found) st->line_repeats++;
        st->recent_hashes[st->recent_pos] = st->last_ink_hash;
        st->recent_pos = (st->recent_pos + 1) % WTF_IN_HIST_LINES;
        if (st->recent_count < WTF_IN_HIST_LINES) st->recent_count++;
    } else {
        st->empty_lines++;
    }

    memcpy(st->prev_col_ink, st->cur_col_ink, sizeof(st->prev_col_ink));
    memset(st->cur_col_ink, 0, sizeof(st->cur_col_ink));
    st->cur_row++;
    st->cur_col = 0;
    st->cur_has_ink = 0;
    st->cur_in_indent = 1;
    st->cur_prev_ink = 0;
    st->cur_indent = 0;
    st->cur_ws_pending = 0;
    st->cur_line_hash = 14695981039346656037ULL;
    st->last_ink_hash = 14695981039346656037ULL;
}

static void wtf_input_add_coarse(WtfInputField *st, uint64_t row, double w) {
    while (row >= (uint64_t)WTF_IN_ROWS * st->coarse_h && st->coarse_h < (1ULL << 58)) {
        for (int k = 0; k < WTF_IN_ROWS / 2; k++) {
            st->coarse_row[k] = st->coarse_row[2 * k] + st->coarse_row[2 * k + 1];
        }
        for (int k = WTF_IN_ROWS / 2; k < WTF_IN_ROWS; k++) {
            st->coarse_row[k] = 0.0;
        }
        st->coarse_h *= 2u;
    }
    uint64_t b = row / st->coarse_h;
    if (b >= WTF_IN_ROWS) b = WTF_IN_ROWS - 1u;
    st->coarse_row[b] += w;
}

static void wtf_input_update(WtfInputField *st, const uint8_t *data, size_t len) {
    st->bytes += (uint64_t)len;
    for (size_t i = 0; i < len; i++) {
        uint8_t ch = data[i];

        /* Collapse CRLF to a single line break; treat bare CR as line break. */
        if (st->cur_saw_cr) {
            st->cur_saw_cr = 0;
            if (ch == '\n') continue;
        }
        if (ch == '\r') {
            wtf_input_end_line(st);
            st->cur_saw_cr = 1;
            continue;
        }
        if (ch == '\n') {
            wtf_input_end_line(st);
            continue;
        }

        if (ch == '\t') {
            uint64_t adv = 4u - (st->cur_col % 4u);
            st->cur_col += adv;
            if (st->cur_in_indent) st->cur_indent += adv;
            else st->cur_ws_pending += adv;
            st->cur_prev_ink = 0;
            st->cur_line_hash ^= 0x09u;
            st->cur_line_hash *= 1099511628211ULL;
            continue;
        }

        if (ch == ' ' || ch < 0x20u || ch == 0x7fu) {
            /* Spaces advance column; other control bytes count as inert space. */
            if (ch == ' ') {
                st->cur_col++;
                if (st->cur_in_indent) st->cur_indent++;
                else st->cur_ws_pending++;
                st->cur_line_hash ^= 0x20u;
                st->cur_line_hash *= 1099511628211ULL;
            }
            st->cur_prev_ink = 0;
            continue;
        }

        /* Occupied printable or non-ASCII byte */
        if (!st->cur_has_ink) {
            st->cur_has_ink = 1;
            st->cur_in_indent = 0;
        } else if (st->cur_ws_pending > 0) {
            st->internal_ws += st->cur_ws_pending;
            st->cur_ws_pending = 0;
        }

        double w = 1.0;
        if (ch == '#') {
            st->anchors++;
            st->anchor_row[st->cur_row % WTF_IN_ROWS]++;
            w = 2.5;
        } else if (ch >= 0x80u) {
            st->non_ascii++;
        } else {
            int is_alnum = ((ch >= '0' && ch <= '9') ||
                            (ch >= 'A' && ch <= 'Z') ||
                            (ch >= 'a' && ch <= 'z') ||
                            ch == '_');
            if (!is_alnum) st->sym_chars++;
        }

        st->occupied++;
        if (st->cur_prev_ink) st->h_adj++;
        if (st->cur_col < WTF_IN_COLBITS) {
            uint8_t mask = (uint8_t)(1u << (st->cur_col & 7u));
            size_t idx = (size_t)(st->cur_col >> 3);
            st->cur_col_ink[idx] |= mask;
            if (st->prev_col_ink[idx] & mask) st->v_adj++;
        }

        int r = (int)(st->cur_row % WTF_IN_ROWS);
        int c = (int)(st->cur_col % WTF_IN_COLS);
        st->field[r][c] += w;
        wtf_input_add_coarse(st, st->cur_row, w);

        st->sum_x += w * (double)st->cur_col;
        st->sum_y += w * (double)st->cur_row;
        st->sum_w += w;

        st->cur_col++;
        if (st->cur_col > st->max_col) st->max_col = st->cur_col;
        st->cur_prev_ink = 1;
        st->cur_line_hash ^= (uint64_t)ch;
        st->cur_line_hash *= 1099511628211ULL;
        st->last_ink_hash = st->cur_line_hash;
    }
}

static void wtf_input_finalize(WtfInputField *st) {
    /* Flush final line if not terminated by newline */
    if (st->cur_has_ink || st->cur_col > 0 || (st->bytes > 0 && st->lines == 0)) {
        wtf_input_end_line(st);
    }

    if (st->occupied == 0 || st->sum_w <= 0.0) {
        st->has_ink = 0;
        for (int r = 0; r < WTF_IN_ROWS; r++) st->row_share[r] = 1.0 / (double)WTF_IN_ROWS;
        for (int c = 0; c < WTF_IN_COLS; c++) st->col_share[c] = 1.0 / (double)WTF_IN_COLS;
        return;
    }

    st->has_ink = 1;
    st->density = wtf_in_clamp(
        (double)st->occupied / (double)(st->occupied + st->internal_ws), 0.0, 1.0);
    st->empty_ratio = (st->lines > 0)
        ? wtf_in_clamp((double)st->empty_lines / (double)st->lines, 0.0, 1.0)
        : 0.0;
    st->anchor_density = wtf_in_clamp((double)st->anchors / (double)st->occupied, 0.0, 1.0);
    st->sym_ratio = wtf_in_clamp((double)st->sym_chars / (double)st->occupied, 0.0, 1.0);
    st->h_cluster = wtf_in_clamp((double)st->h_adj / (double)st->occupied, 0.0, 1.0);
    st->v_cluster = wtf_in_clamp((double)st->v_adj / (double)st->occupied, 0.0, 1.0);
    st->line_repeat = (st->non_empty_lines > 0)
        ? wtf_in_clamp((double)st->line_repeats / (double)st->non_empty_lines, 0.0, 1.0)
        : 0.0;
    st->indent_activity = (st->indent_samples > 0)
        ? wtf_in_clamp(((double)st->indent_diff_sum / (double)st->indent_samples) / 8.0, 0.0, 1.0)
        : 0.0;

    double x_mean = st->sum_x / st->sum_w;
    double y_mean = st->sum_y / st->sum_w;
    double x_span = (st->max_col > 1u) ? (double)(st->max_col - 1u) : 1.0;
    double y_span = (st->lines > 1u)   ? (double)(st->lines - 1u)   : 1.0;
    st->horiz_asym = wtf_in_clamp(2.0 * (x_mean / x_span) - 1.0, -1.0, 1.0);
    st->vert_asym  = wtf_in_clamp(2.0 * (y_mean / y_span) - 1.0, -1.0, 1.0);

    /* Marginal row profile: periodic mod-12 lattice blended with coarse envelope */
    double mod_row[WTF_IN_ROWS];
    double mod_sum = 0.0, coarse_sum = 0.0;
    for (int r = 0; r < WTF_IN_ROWS; r++) {
        double s = 0.0;
        for (int c = 0; c < WTF_IN_COLS; c++) s += st->field[r][c];
        mod_row[r] = s;
        mod_sum += s;
        coarse_sum += st->coarse_row[r];
    }
    if (mod_sum <= 0.0) mod_sum = 1.0;
    if (coarse_sum <= 0.0) coarse_sum = 1.0;

    double coarse_w = (st->lines >= (uint64_t)WTF_IN_ROWS) ? 0.30 : 0.0;
    double mod_w = 1.0 - coarse_w;
    double r_ent = 0.0;
    for (int r = 0; r < WTF_IN_ROWS; r++) {
        double p = mod_w * (mod_row[r] / mod_sum) + coarse_w * (st->coarse_row[r] / coarse_sum);
        st->row_share[r] = p;
        if (p > 1e-12) r_ent -= p * log(p);
    }
    st->row_entropy = wtf_in_clamp(r_ent / log((double)WTF_IN_ROWS), 0.0, 1.0);

    /* Marginal column profile across 16 rhythmic-phase slots */
    double col_sum[WTF_IN_COLS];
    double c_tot = 0.0;
    for (int c = 0; c < WTF_IN_COLS; c++) {
        double s = 0.0;
        for (int r = 0; r < WTF_IN_ROWS; r++) s += st->field[r][c];
        col_sum[c] = s;
        c_tot += s;
    }
    if (c_tot <= 0.0) c_tot = 1.0;

    double c_ent = 0.0;
    for (int c = 0; c < WTF_IN_COLS; c++) {
        double p = col_sum[c] / c_tot;
        st->col_share[c] = p;
        if (p > 1e-12) c_ent -= p * log(p);
    }
    st->col_entropy = wtf_in_clamp(c_ent / log((double)WTF_IN_COLS), 0.0, 1.0);

    /*
     * Derive continuous negative oscillator phase offsets in [-0.75*TAU, 0.0]
     * from spatial Fourier modes k = 1..5 of the 16-column occupancy profile.
     * Keeping offsets <= 0 preserves continuity at --input-strength 0+ and
     * avoids spurious burst wraps at t=0.
     */
    for (int k = 0; k < 5; k++) {
        double freq_k = (double)(k + 1);
        double re = 0.0, im = 0.0;
        for (int c = 0; c < WTF_IN_COLS; c++) {
            double ang = WTF_INPUT_TAU * freq_k * ((double)c / (double)WTF_IN_COLS);
            re += st->col_share[c] * cos(ang);
            im += st->col_share[c] * sin(ang);
        }
        double mag = sqrt(re * re + im * im);
        double ang = atan2(im, re);
        double norm_01 = (ang + (WTF_INPUT_TAU * 0.5)) / WTF_INPUT_TAU;
        /* Blend harmonic phase with magnitude so uniform profiles barely shift */
        double depth = wtf_in_clamp(0.20 + 1.80 * mag, 0.0, 1.0);
        if (k == 0) {
            /* Chord oscillator uses gentler offset modulated by horizontal asymmetry */
            double a0 = 0.5 * (st->horiz_asym + 1.0);
            st->osc_phase[k] = -0.35 * WTF_INPUT_TAU * (0.35 * a0 + 0.65 * norm_01) * depth;
        } else {
            st->osc_phase[k] = -0.75 * WTF_INPUT_TAU * norm_01 * depth;
        }
    }
}

/* ---------- streaming file / stdin loader ---------- */

static int wtf_stream_open_and_read(const char *path,
                                     WtfSha256 *sha,
                                     WtfInputField *inp,
                                     uint64_t *bytes_out,
                                     char *err, size_t err_sz) {
    int is_stdin = (strcmp(path, "-") == 0);
    FILE *f = is_stdin ? stdin : fopen(path, "rb");
    if (!f) {
        snprintf(err, err_sz, "cannot open '%s'", path);
        return -1;
    }

    uint8_t buf[8192];
    uint64_t total = 0;
    for (;;) {
        size_t n = fread(buf, 1, sizeof(buf), f);
        if (n > 0) {
            if (sha) wtf_sha256_update(sha, buf, n);
            if (inp) wtf_input_update(inp, buf, n);
            total += (uint64_t)n;
        }
        if (n < sizeof(buf)) {
            if (ferror(f)) {
                if (!is_stdin) fclose(f);
                snprintf(err, err_sz, "read error on '%s'", path);
                return -1;
            }
            break;
        }
    }

    if (!is_stdin) fclose(f);
    if (bytes_out) *bytes_out = total;
    return 0;
}

static int wtf_load_files(const char *seed_path,
                           const char *input_path,
                           WtfSeedResult *seed_out,
                           WtfInputField *input_out,
                           char *err, size_t err_sz) {
    if (seed_out) memset(seed_out, 0, sizeof(*seed_out));
    if (input_out) wtf_input_init(input_out);

    int seed_stdin  = (seed_path && strcmp(seed_path, "-") == 0);
    int input_stdin = (input_path && strcmp(input_path, "-") == 0);

    if (seed_stdin && input_stdin) {
        WtfSha256 sha;
        wtf_sha256_init(&sha);
        uint64_t total = 0;
        if (wtf_stream_open_and_read("-", &sha, input_out, &total, err, err_sz) != 0) {
            return -1;
        }
        wtf_sha256_final(&sha, seed_out->digest);
        seed_out->bytes = total;
        seed_out->seed = wtf_sha256_u64_be(seed_out->digest);
        seed_out->valid = 1;
        wtf_input_finalize(input_out);
        return 0;
    }

    if (seed_path) {
        WtfSha256 sha;
        wtf_sha256_init(&sha);
        uint64_t total = 0;
        if (wtf_stream_open_and_read(seed_path, &sha, NULL, &total, err, err_sz) != 0) {
            return -1;
        }
        wtf_sha256_final(&sha, seed_out->digest);
        seed_out->bytes = total;
        seed_out->seed = wtf_sha256_u64_be(seed_out->digest);
        seed_out->valid = 1;
    }

    if (input_path) {
        if (wtf_stream_open_and_read(input_path, NULL, input_out, NULL, err, err_sz) != 0) {
            return -1;
        }
        wtf_input_finalize(input_out);
    }

    return 0;
}

#endif /* WTF_INPUT_H */
