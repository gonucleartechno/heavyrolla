/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* HEAVY ROLLA 3D view (see bb_view.h).
 *
 * Memory is tight (a 240x240 RGB565 frame would be 115 KB), so the frame is
 * drawn into a 2-bit buffer (black, dim, mid, bright: 14 KB) and sent to the
 * screen 16 rows at a time through an RGB565 band (shared with the text
 * screen), in the theme colour.
 *
 * Terrain: an 8-bit height map at one map unit per cell, a soft hill on each
 * of the pack's anchors (named ones the peaks). It is drawn as ridge lines
 * from near to far with a floating horizon, which hides what nearer ridges
 * cover. Then the diamonds over the named peaks, the tank (its parts blanked,
 * then its edges) and the big vector words. */
#include "bb_view.h"
#include <string.h>

enum { W = FM1_SCREEN_WIDTH, H = FM1_SCREEN_HEIGHT, BAND = BB_BAND_ROWS, MAX_MAP = 96 * 96, MAX_FLAGS = 48 };
enum { BLACK, DIM, MID, BRIGHT };

/* Camera and terrain, as in the simulator (map units). */
static const float FOCAL = 171.4f, HORIZON = 84.0f, CAM_BACK = 8.0f, CAM_UP = 3.6f, HS = 8.0f;
static const float NEAR = 1.5f, FAR = 70.0f, TANK_SCALE = 1.45f;
/* Ridge lines sit on a grid of ground distances along the heading, so they
 * travel toward you as you drive: LINE_STEP apart up close, doubling every
 * LINE_BAND steps of distance (about 26 lines in all). Every 4th is brighter. */
static const float LINE_STEP = 1.0f;
enum { LINE_BAND = 12 };
enum { COL = 3 };                                /* a terrain sample every 3 columns */

static uint32_t fb_words[W * H / 16];             /* 2 bits per pixel; also scratch for bb_view_init */
#define fb ((uint8_t *)fb_words)
uint16_t bb_band[W * BB_BAND_ROWS];              /* shared with the text screen */
#define band bb_band
static uint8_t height[MAX_MAP];
static unsigned tw, th;
static float lx, hy, mw, mh;                     /* map bounds: left, top, width, height */
static const struct bb_pack *pk;

/* ── Height map ─────────────────────────────────────────────────────────── */
static float wrapf(float v, float span)
{
    while (v < 0) v += span;
    while (v >= span) v -= span;
    return v;
}
/* The terrain is built a few rows per call (bb_view_build), so the control
 * task never blocks for long. Each row sums a soft hill, (1 - (d/r)^2)^3
 * inside r = 3 sigma, from only the anchors that reach it. The anchors are
 * cached as x, y, r, amp in the frame buffer, unused until the build is done.
 * Two passes: find the highest point, then store heights scaled to 0..255. */
static struct { unsigned n, row, pass, done; float top; unsigned nx, ny; float cw, ch; } build;
static void sin_cos(float a, float *s, float *c);

/* Rolling ground under the hills: value noise on a lattice that divides the
 * map exactly (so it wraps), two octaves. Deterministic: same map every boot. */
#ifndef BB_NOISE_AMP
#define BB_NOISE_AMP 1.3f                        /* relative to a named peak */
#endif
#ifndef BB_HILL_VARY
#define BB_HILL_VARY 0.35f                       /* +- share of hill size and height */
#endif
#ifndef BB_STRETCH
#define BB_STRETCH 1.2f                          /* hills up to 1 + this times longer than wide */
#endif
#ifndef BB_RANGE
#define BB_RANGE 1.0f                            /* hills on high ground grow up to 1 + this */
#endif
#ifndef BB_HILL_R
#define BB_HILL_R 1.2f                           /* hill radius, in beat spacings */
#endif
#ifndef BB_CELL
#define BB_CELL 4.0f                             /* coarsest noise cell, in beat spacings */
#endif
static uint32_t hash2(uint32_t x, uint32_t y)
{
    uint32_t h = x * 0x9e3779b1U ^ y * 0x85ebca77U;
    h ^= h >> 15; h *= 0x2c1b3c6dU; h ^= h >> 12; h *= 0x297a2d39U; h ^= h >> 15;
    return h;
}
static float unit(uint32_t h) { return (float)(h >> 8) * (1.0f / 16777216.0f); }
static float lattice(float u, float v, unsigned nx, unsigned ny, unsigned salt)
{
    unsigned i0 = (unsigned)u, j0 = (unsigned)v;
    float fu = u - (float)i0, fv = v - (float)j0;
    fu = fu * fu * (3 - 2 * fu); fv = fv * fv * (3 - 2 * fv);
    unsigned i1 = (i0 + 1) % nx, j1 = (j0 + 1) % ny;
    i0 %= nx; j0 %= ny;
    float a = unit(hash2(i0 + salt, j0)), b = unit(hash2(i1 + salt, j0));
    float c = unit(hash2(i0 + salt, j1)), d = unit(hash2(i1 + salt, j1));
    return (a + (b - a) * fu) * (1 - fv) + (c + (d - c) * fu) * fv;
}
static float ground(float x, float y)            /* x, y: map units from the top-left */
{
    float u = x / build.cw, v = y / build.ch;
    return BB_NOISE_AMP * (0.57f * lattice(u, v, build.nx, build.ny, 0)
                         + 0.29f * lattice(u * 2, v * 2, build.nx * 2, build.ny * 2, 7919)
                         + 0.14f * lattice(u * 4, v * 4, build.nx * 4, build.ny * 4, 104729));
}

static void build_row(unsigned j, float acc[])
{
    const float *a = (const float *)fb_words;
    float y = hy - (float)j;
    for (unsigned i = 0; i < tw; ++i) acc[i] = ground((float)i, (float)j);
    for (unsigned k = 0; k < build.n; ++k, a += 8) {
        /* a: x, y, reach (long semi-axis), amp, cos, sin, 1/long^2, 1/short^2 */
        float r = a[2], dy = y - a[1];
        while (dy > mh / 2) dy -= mh;
        while (dy < -mh / 2) dy += mh;
        if (dy >= r || dy <= -r) continue;
        float cx = a[0] - lx;                       /* anchor column, map units from the left */
        for (int i = (int)(cx - r); i <= (int)(cx + r) + 1; ++i) {
            float dx = (float)i - cx, u = dx * a[4] + dy * a[5], v = dy * a[4] - dx * a[5];
            float q = 1.0f - (u * u * a[6] + v * v * a[7]);
            if (q > 0) acc[((i % (int)tw) + (int)tw) % (int)tw] += a[3] * q * q * q;
        }
    }
}

void bb_view_init(const struct bb_pack *pack)
{
    pk = pack;
    tw = th = 0;
    memset(&build, 0, sizeof build);
    if (!pack || !pack->base) return;
    lx = pack->bounds[0] / 10.0f; hy = pack->bounds[3] / 10.0f;
    mw = (pack->bounds[1] - pack->bounds[0]) / 10.0f; mh = (pack->bounds[3] - pack->bounds[2]) / 10.0f;
    tw = (unsigned)mw; th = (unsigned)mh;
    if (tw > 128) tw = 128;
    if (tw * th > MAX_MAP) th = MAX_MAP / tw;
    memset(height, 0, sizeof height);
    float *a = (float *)fb_words;
    build.n = pack->count < sizeof fb_words / 32 ? pack->count : sizeof fb_words / 32;
    /* Hills sized to the beats' spacing (map area per beat), so each beat is
     * its own hill: named beats the taller, wider peaks. */
    float spacing = bb_pack_spacing(pack);
    /* Noise lattice: a whole number of cells per map side, so it wraps. */
    build.nx = (unsigned)(mw / (spacing * BB_CELL) + 0.5f); if (build.nx < 2) build.nx = 2;
    build.ny = (unsigned)(mh / (spacing * BB_CELL) + 0.5f); if (build.ny < 2) build.ny = 2;
    build.cw = (float)tw / build.nx; build.ch = (float)th / build.ny;
    for (unsigned i = 0; i < build.n; ++i, a += 8) {
        char name[13];
        bb_anchor(pack, i, &a[0], &a[1], name);
        float vr = 1 + BB_HILL_VARY * (2 * unit(hash2(i, 101)) - 1), va = 1 + BB_HILL_VARY * (2 * unit(hash2(i, 202)) - 1);
        float r = spacing * BB_HILL_R * (name[0] ? 1.3f : 1.0f) * vr;
        float st = 1 + BB_STRETCH * unit(hash2(i, 303)), ang = 6.2831853f * unit(hash2(i, 404));
        float high = ground(a[0] - lx, hy - a[1]) / (BB_NOISE_AMP > 0 ? BB_NOISE_AMP : 1);   /* 0..1 */
        float amp = (name[0] ? 1.0f + (va - 1) * 0.4f : 0.5f * va) * (1 + BB_RANGE * high);
        float lng = r * st, sht = r / st;
        sin_cos(ang, &a[5], &a[4]);
        a[2] = lng; a[3] = amp; a[6] = 1 / (lng * lng); a[7] = 1 / (sht * sht);
    }
}

int bb_view_build(unsigned budget_ms)
{
    if (!tw || build.done) return 100;
    static float acc[128];                       /* static: the control task stack is small */
    uint32_t t0 = fm1_millis();
    for (unsigned step = 0; !build.done && (step == 0 || fm1_millis() - t0 < budget_ms); ++step) {
        build_row(build.row, acc);
        for (unsigned i = 0; i < tw; ++i)
            if (!build.pass) { if (acc[i] > build.top) build.top = acc[i]; }
            else height[build.row * tw + i] = (uint8_t)(acc[i] / build.top * 255.0f + 0.5f);
        if (++build.row >= th) {
            build.row = 0;
            if (build.pass++) { build.done = 1; memset(fb_words, 0, sizeof fb_words); }
            else if (build.top <= 0) build.top = 1;
        }
    }
    return build.done ? 100 : (int)((build.pass * th + build.row) * 100U / (2U * th));
}

float bb_view_height(float x, float y)
{
    if (!tw) return 0;
    float u = wrapf(x - lx, mw), v = wrapf(hy - y, mh);
    unsigned i0 = (unsigned)u % tw, j0 = (unsigned)v % th, i1 = (i0 + 1) % tw, j1 = (j0 + 1) % th;
    float fu = u - (float)(unsigned)u, fv = v - (float)(unsigned)v;
    float a = height[j0 * tw + i0] * (1 - fu) + height[j0 * tw + i1] * fu;
    float b = height[j1 * tw + i0] * (1 - fu) + height[j1 * tw + i1] * fu;
    return (a * (1 - fv) + b * fv) * (HS / 255.0f);
}

/* ── 2-bit drawing ─────────────────────────────────────────────────────── */
static void px(int x, int y, unsigned level)
{
    if ((unsigned)x >= W || (unsigned)y >= H) return;
    unsigned i = (unsigned)y * W + (unsigned)x, shift = (i & 3U) * 2U;
    uint8_t *b = fb + (i >> 2);
    if (((*b >> shift) & 3U) < level) *b = (uint8_t)((*b & ~(3U << shift)) | (level << shift));
}
static void clear_px(int x, int y)
{
    if ((unsigned)x >= W || (unsigned)y >= H) return;
    unsigned i = (unsigned)y * W + (unsigned)x;
    fb[i >> 2] &= (uint8_t)~(3U << ((i & 3U) * 2U));
}
static void line(int x0, int y0, int x1, int y1, unsigned level)
{
    if ((x0 < 0 && x1 < 0) || (x0 >= W && x1 >= W) || (y0 < 0 && y1 < 0) || (y0 >= H && y1 >= H)) return;
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1, err = dx + dy;
    for (int n = 0; n < 2 * (W + H); ++n) {
        px(x0, y0, level);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}
static void fill_rect(int x, int y, int w, int h, unsigned level)
{
    for (int j = y; j < y + h; ++j)
        for (int i = x; i < x + w; ++i) {
            clear_px(i, j);
            if (level) px(i, j, level);
        }
}
/* Stroke font: each glyph is pen strokes on a 4 x 6 grid ("xy" digit pairs,
 * a space lifts the pen), so words come at any size. Characters '-' (0x2d) to 'Z'. */
static const char *const strokes[] = {
    "1333",
    "",
    "",
    "103041453616050110 0541",
    "112026 1636",
    "01103041420646",
    "004022324345361605",
    "36300444",
    "4000023243453606",
    "30100105163645443303",
    "004016",
    "13020110304142331304051636454433",
    "43130201103041453616",
    "",
    "",
    "",
    "",
    "",
    "",
    "",
    "0602204246 0444",
    "06003041423303 3344453606",
    "4130100105163645",
    "00063645413000",
    "40000646 0333",
    "400006 0333",
    "41301001051636454323",
    "0006 4046 0343",
    "1030 2026 1636",
    "4045361605",
    "0006 4004 1346",
    "000646",
    "0600234046",
    "06004640",
    "103041453616050110",
    "06003041423303",
    "103041453616050110 2446",
    "06003041423303 2346",
    "413010010213334445361605",
    "0040 2026",
    "000516364540",
    "002640",
    "0016233640",
    "0046 4006",
    "002340 2326",
    "00400646"
};

/* A line with a square pen of radius r: bright, or black (level 0) to clear
 * the picture behind a word. */
static void pen(int x0, int y0, int x1, int y1, int r, unsigned level)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y1 - y0 : y0 - y1, n = dx > dy ? dx : dy;
    if (n > 600) return;
    int hop = r > 1 && n ? r : 1;                    /* the pen is wide: no need to stamp every pixel */
    for (int i = 0;; i += hop) {
        if (i > n) i = n;
        int x = x0 + (n ? (x1 - x0) * i / n : 0), y = y0 + (n ? (y1 - y0) * i / n : 0);
        if (level) { for (int b = y - r; b <= y + r; ++b) for (int a = x - r; a <= x + r; ++a) px(a, b, level); }
        else fill_rect(x - r, y - r, 2 * r + 1, 2 * r + 1, BLACK);
        if (i == n) break;
    }
}
/* One letter, centred on x, y. */
struct glyph { float x, y, w, h; };
static void glyph_point(const struct glyph *g, const char *xy, int *px0, int *py0)
{
    *px0 = (int)(g->x + ((float)(xy[0] - '0') / 4 - 0.5f) * g->w + 1000.5f) - 1000;
    *py0 = (int)(g->y + ((float)(xy[1] - '0') / 6 - 0.5f) * g->h + 1000.5f) - 1000;
}
static const char *glyph_strokes(char c) { return c >= 0x2d && c <= 'Z' ? strokes[c - 0x2d] : ""; }
static void draw_glyph(const struct glyph *g, char c, int r, unsigned level)
{
    int x0 = 0, y0 = 0, down = 0;
    for (const char *s = glyph_strokes(c); *s;) {
        if (*s == ' ') { down = 0; ++s; continue; }
        int x1, y1;
        glyph_point(g, s, &x1, &y1);
        if (down) pen(x0, y0, x1, y1, r, level);
        x0 = x1; y0 = y1; down = 1; s += 2;
    }
}

/* Every other pixel of a line: the markers' tethers. */
static void dotted(int x0, int y0, int x1, int y1, unsigned level)
{
    int n = (x1 > x0 ? x1 - x0 : x0 - x1) > (y1 > y0 ? y1 - y0 : y0 - y1) ? (x1 > x0 ? x1 - x0 : x0 - x1) : (y1 > y0 ? y1 - y0 : y0 - y1);
    for (int i = 0; i <= n; i += 3) px(x0 + (x1 - x0) * i / (n ? n : 1), y0 + (y1 - y0) * i / (n ? n : 1), level);
}
/* Fill a convex polygon with black (blanks the terrain behind the tank). */
static void blank_hull(const float (*p)[2], unsigned n)
{
    float top = 1e9f, bottom = -1e9f;
    for (unsigned i = 0; i < n; ++i) { if (p[i][1] < top) top = p[i][1]; if (p[i][1] > bottom) bottom = p[i][1]; }
    for (int y = (int)top; y <= (int)bottom; ++y) {
        float l = 1e9f, r = -1e9f, fy = y + 0.5f;
        for (unsigned i = 0; i < n; ++i) {
            const float *a = p[i], *b = p[(i + 1) % n];
            if ((a[1] <= fy && b[1] > fy) || (b[1] <= fy && a[1] > fy)) {
                float x = a[0] + (fy - a[1]) / (b[1] - a[1]) * (b[0] - a[0]);
                if (x < l) l = x;
                if (x > r) r = x;
            }
        }
        for (int x = (int)l; x <= (int)r; ++x) clear_px(x, y);
    }
}
/* Convex hull (monotone chain) of up to 8 points, in place; returns the count. */
static unsigned hull(float (*p)[2], unsigned n)
{
    for (unsigned i = 1; i < n; ++i)                  /* sort by x, then y */
        for (unsigned j = i; j > 0 && (p[j][0] < p[j - 1][0] || (p[j][0] == p[j - 1][0] && p[j][1] < p[j - 1][1])); --j) {
            float t0 = p[j][0], t1 = p[j][1];
            p[j][0] = p[j - 1][0]; p[j][1] = p[j - 1][1]; p[j - 1][0] = t0; p[j - 1][1] = t1;
        }
    static float h[16][2];
    unsigned k = 0;
    for (int pass = 0; pass < 2; ++pass) {
        unsigned start = k;
        for (unsigned t = 0; t < n; ++t) {
            const float *q = p[pass ? n - 1 - t : t];
            while (k >= start + 2) {
                float cr = (h[k - 1][0] - h[k - 2][0]) * (q[1] - h[k - 2][1]) - (h[k - 1][1] - h[k - 2][1]) * (q[0] - h[k - 2][0]);
                if (cr > 0) break;
                --k;
            }
            h[k][0] = q[0]; h[k][1] = q[1]; ++k;
        }
        --k;
    }
    for (unsigned i = 0; i < k; ++i) { p[i][0] = h[i][0]; p[i][1] = h[i][1]; }
    return k;
}

/* ── Tank ───────────────────────────────────────────────────────────────── */
static const float tank_v[20][3] = {
    {-1.1f, 0, -1.5f}, {1.1f, 0, -1.5f}, {1.1f, 0, 1.5f}, {-1.1f, 0, 1.5f},              /* hull bottom */
    {-1.0f, 0.6f, -1.35f}, {1.0f, 0.6f, -1.35f}, {1.0f, 0.6f, 1.0f}, {-1.0f, 0.6f, 1.0f}, /* hull top */
    {-0.6f, 0.6f, -0.7f}, {0.6f, 0.6f, -0.7f}, {0.6f, 0.6f, 0.45f}, {-0.6f, 0.6f, 0.45f}, /* turret base */
    {-0.42f, 1.0f, -0.55f}, {0.42f, 1.0f, -0.55f}, {0.42f, 1.0f, 0.25f}, {-0.42f, 1.0f, 0.25f},
    {-0.08f, 0.82f, 0.35f}, {0.08f, 0.82f, 0.35f}, {0.08f, 0.82f, 2.4f}, {-0.08f, 0.82f, 2.4f}}; /* barrel */
static const uint8_t tank_e[27][2] = {
    {0, 1}, {1, 2}, {2, 3}, {3, 0}, {4, 5}, {5, 6}, {6, 7}, {7, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7},
    {8, 9}, {9, 10}, {10, 11}, {11, 8}, {12, 13}, {13, 14}, {14, 15}, {15, 12}, {8, 12}, {9, 13}, {10, 14}, {11, 15},
    {16, 19}, {17, 18}, {18, 19}};
static const uint8_t tank_parts[3][2] = {{0, 8}, {8, 16}, {16, 20}};

/* sin and cos without libm (the firmware links none): angle in radians. */
static void sin_cos(float a, float *s, float *c)
{
    while (a > 3.14159265f) a -= 6.2831853f;
    while (a < -3.14159265f) a += 6.2831853f;
    float a2 = a * a;
    *s = a * (1 - a2 / 6 * (1 - a2 / 20 * (1 - a2 / 42 * (1 - a2 / 72 * (1 - a2 / 110)))));
    *c = 1 - a2 / 2 * (1 - a2 / 12 * (1 - a2 / 30 * (1 - a2 / 56 * (1 - a2 / 90 * (1 - a2 / 132)))));
}

/* ── Frame ──────────────────────────────────────────────────────────────── */
static const uint8_t theme_rgb[BB_VIEW_THEMES][3] = {
    {99, 242, 122}, {255, 180, 58}, {255, 90, 78}, {185, 201, 185}, {111, 155, 255}};

static uint16_t rgb565(const uint8_t *c, unsigned pct)
{
    unsigned r = c[0] * pct / 100U, g = c[1] * pct / 100U, b = c[2] * pct / 100U;
    return (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
}

struct cam { float cx, cy, camh, fx, fy, rx, ry; };
/* Screen position of a map point at height h (map units); 0 if behind the camera. */
static int project(const struct cam *k, float x, float y, float h, float out[3])
{
    float dx = x - k->cx, dy = y - k->cy;
    if (dx > mw / 2) dx -= mw; else if (dx < -mw / 2) dx += mw;
    if (dy > mh / 2) dy -= mh; else if (dy < -mh / 2) dy += mh;
    float z = dx * k->fx + dy * k->fy;
    if (z < 0.2f) return 0;
    out[0] = W / 2 + (dx * k->rx + dy * k->ry) / z * FOCAL;
    out[1] = HORIZON + (k->camh - h) / z * FOCAL;
    out[2] = z;
    return 1;
}

/* A frame is drawn in steps, one per call, so no control tick runs long:
 * set up, ridge lines a few slices at a time, flags + tank + HUD, then the
 * screen a few bands at a time. The view and its strings are copied when a
 * frame starts. */
enum { SEND_BUDGET_MS = 24, BANDS = H / BAND };
_Static_assert(H % BB_BAND_ROWS == 0 && BB_BAND_ROWS % 2 == 0, "whole bands, even rows");
static struct {
    int stage;
    struct bb_view v;
    struct cam k;
    float ground, z, ymin[W / COL + 1];
    unsigned flags, next_flag, y0;
    unsigned render_ms, transfer_ms, max_ms, sent;
    uint32_t hash[BANDS];                        /* what each band showed last time sent */
    int hash_ok;
} fr;
/* Named beats: a wireframe diamond hovering over the hill, tethered to it. */
static const float MARK_R = 0.9f, MARK_H = 1.35f, HOVER = 2.8f;
static struct { float p[3], x, y, g; int shown; } flag[MAX_FLAGS];
static void flag_check(float upto)
{
    for (; fr.next_flag < fr.flags && flag[fr.next_flag].p[2] <= upto; ++fr.next_flag) {
        float fx = flag[fr.next_flag].p[0];
        unsigned c = fx <= 0 ? 0 : (unsigned)(fx / COL + 0.5f);
        flag[fr.next_flag].shown = flag[fr.next_flag].p[1] <= fr.ymin[c > W / COL ? W / COL : c] + 3;
    }
}

static void frame_start(const struct bb_view *v)
{
    fr.v = *v;
    memset(fb_words, 0, sizeof fb_words);
    struct cam *k = &fr.k;
    sin_cos(v->heading * 0.017453293f, &k->fx, &k->fy);
    k->rx = k->fy; k->ry = -k->fx;
    k->cx = v->x - k->fx * CAM_BACK; k->cy = v->y - k->fy * CAM_BACK;
    float behind = bb_view_height(k->cx, k->cy);
    fr.ground = bb_view_height(v->x, v->y);
    k->camh = (behind > fr.ground ? behind : fr.ground) + CAM_UP;

    /* Flags on the named peaks in view, nearest first; checked as the ridge lines reach them. */
    fr.flags = fr.next_flag = 0;
    if (pk && tw)
        for (unsigned i = 0; i < pk->count && fr.flags < MAX_FLAGS; ++i) {
            char name[13];
            float ax, ay;
            bb_anchor(pk, i, &ax, &ay, name);
            unsigned f = fr.flags;
            if (!name[0]) continue;
            float g = bb_view_height(ax, ay);
            if (!project(k, ax, ay, g + HOVER, flag[f].p)) continue;
            if (flag[f].p[2] < NEAR || flag[f].p[2] > FAR || flag[f].p[0] < -30 || flag[f].p[0] > W + 30) continue;
            flag[f].x = ax; flag[f].y = ay; flag[f].g = g;
            flag[f].shown = 0;
            unsigned j = fr.flags++;
            while (j > 0 && flag[j - 1].p[2] > flag[j].p[2]) {     /* keep them sorted by depth */
                char tmp[sizeof flag[0]];
                memcpy(tmp, &flag[j], sizeof tmp); memcpy(&flag[j], &flag[j - 1], sizeof tmp); memcpy(&flag[j - 1], tmp, sizeof tmp);
                --j;
            }
        }
    for (unsigned c = 0; c <= W / COL; ++c) fr.ymin[c] = H;
    fr.z = NEAR;
}

/* Terrain: ridge lines near to far, a floating horizon hiding what is covered.
 * Returns 1 when the far plane is reached. */
static float fceil(float v) { float t = (float)(int)v; return t < v ? t + 1 : t; }

static int frame_terrain(unsigned slices)
{
    const struct cam *k = &fr.k;
    float along = k->cx * k->fx + k->cy * k->fy;     /* camera's ground position along the heading */
    for (; slices; --slices) {
        float st = LINE_STEP, edge = LINE_STEP * LINE_BAND;
        while (fr.z >= edge) { st *= 2; edge *= 2; }
        float w = fceil((along + fr.z + 0.01f) / st) * st;   /* next grid line ahead */
        float z = w - along;
        if (z >= FAR) { fr.z = FAR; break; }
        fr.z = z;
        int idx = (int)(w / LINE_STEP + (w < 0 ? -0.5f : 0.5f));
        flag_check(z);
        unsigned level = z < FAR * 0.25f ? BRIGHT : z < FAR * 0.55f ? MID : DIM;
        if (level < BRIGHT && idx % 4 == 0) ++level;
        float psx = 0, psy = 0;
        int pvis = 0;
        for (unsigned c = 0; c <= W / COL; ++c) {
            float sx = (float)(c * COL), lat = (sx - W / 2) / FOCAL * z;
            float wx = k->cx + k->fx * z + k->rx * lat, wy = k->cy + k->fy * z + k->ry * lat;
            float sy = HORIZON + (k->camh - bb_view_height(wx, wy)) / z * FOCAL;
            int vis = sy < fr.ymin[c];
            if (vis) {
                if (pvis) line((int)psx, (int)psy, (int)sx, (int)sy, level);
                fr.ymin[c] = sy;
            }
            psx = sx; psy = sy; pvis = vis;
        }
    }
    return fr.z >= FAR;
}

/* Markers: a spinning, bobbing wireframe diamond over each named beat,
 * tethered to its hill. Drawn far to near, then the tank, then any between
 * the tank and the camera, so nearer things cover farther ones. */
static float marker_h(unsigned n, float t)
{
    float bs, bc;
    sin_cos(2 * t + (float)n, &bs, &bc);
    return flag[n].g + HOVER + 0.15f * bs;
}

static void draw_marker(unsigned n, float t)
{
    const struct cam *k = &fr.k;
    float cx = flag[n].x, cy = flag[n].y, h = marker_h(n, t);
    static float m[6][3];
    int ok = project(k, cx, cy, h + MARK_H, m[0]) && project(k, cx, cy, h - MARK_H, m[1]);
    for (unsigned q = 0; q < 4 && ok; ++q) {
        float s, c;
        sin_cos(t + q * 1.5707963f, &s, &c);
        ok = project(k, cx + c * MARK_R, cy + s * MARK_R, h, m[2 + q]);
    }
    if (!ok) return;
    unsigned level = m[0][2] < FAR * 0.5f ? BRIGHT : MID;
    float ground[3];
    if (project(k, cx, cy, flag[n].g, ground))
        dotted((int)m[1][0], (int)m[1][1], (int)ground[0], (int)ground[1], MID);
    static float poly[6][2];
    for (unsigned q = 0; q < 6; ++q) { poly[q][0] = m[q][0]; poly[q][1] = m[q][1]; }
    blank_hull((const float (*)[2])poly, hull(poly, 6));
    for (unsigned q = 0; q < 4; ++q) {
        const float *a = m[2 + q], *b = m[2 + (q + 1) % 4];
        line((int)a[0], (int)a[1], (int)b[0], (int)b[1], level);
        line((int)a[0], (int)a[1], (int)m[0][0], (int)m[0][1], level);
        line((int)a[0], (int)a[1], (int)m[1][0], (int)m[1][1], level);
    }
}

/* ── Words and FX drawings ───────────────────────────────────────────────── */
static float wave(float cycles) { float s, c; sin_cos((cycles - (float)(int)cycles) * 6.2831853f, &s, &c); return s; }
static float frac(float v) { v -= (float)(int)v; return v < 0 ? v + 1 : v; }

/* How a thing arrives and leaves: it slams in, and goes like a switched-off CRT. */
static void entrance(const struct bb_word *w, float *sx, float *sy)
{
    *sx = *sy = 1;
    if (w->in_ms < 180) { float q = 1 - (float)w->in_ms / 180.0f; *sx = *sy = 1 + 1.4f * q * q; }
    if (w->out_ms >= 0) { float q = (float)w->out_ms / BB_WORD_OUT_MS; *sy *= 1 - q; *sx *= 1 + 0.35f * q; }
}

/* Centre cx, cy, letters up to h high, squeezed to the screen's width. */
static void draw_text(const struct bb_word *w, float cx, float cy, float h)
{
    unsigned len = (unsigned)strlen(w->text);
    if (!len) return;
    float adv = 226.0f / (float)len, sx, sy;
    if (adv > h * 0.95f) adv = h * 0.95f;
    entrance(w, &sx, &sy);
    int bw = (int)((float)len * adv * sx) + 4, bh = (int)(h * sy) + 9;
    fill_rect((int)cx - bw / 2, (int)cy - bh / 2, bw, bh, BLACK);
    for (unsigned i = 0; i < len; ++i) {
        struct glyph g = {cx + ((float)i - ((float)len - 1) / 2) * adv * sx, cy, adv * 0.7f * sx, h * sy};
        draw_glyph(&g, w->text[i], 0, BRIGHT);
    }
}

/* A drawing is a list of lines in a box of +-80 by +-28, y down. */
enum { MAX_LINES = 96 };
static struct { int16_t x0, y0, x1, y1; uint8_t level; } ink[MAX_LINES];
static unsigned inked;
static void put_line(float x0, float y0, float x1, float y1, unsigned level)
{
    if (inked >= MAX_LINES) return;
    ink[inked].x0 = (int16_t)x0; ink[inked].y0 = (int16_t)y0; ink[inked].x1 = (int16_t)x1; ink[inked].y1 = (int16_t)y1;
    ink[inked++].level = (uint8_t)level;
}
static void put_box(float x, float y, float w, float h, unsigned level)       /* centre, half sizes */
{
    put_line(x - w, y - h, x + w, y - h, level); put_line(x + w, y - h, x + w, y + h, level);
    put_line(x + w, y + h, x - w, y + h, level); put_line(x - w, y + h, x - w, y - h, level);
}
static void put_wheel(float x, float y, float r, float turn, unsigned level)  /* eight sides, four spokes */
{
    float px0 = 0, py0 = 0;
    for (unsigned i = 0; i <= 8; ++i) {
        float s, c;
        sin_cos((turn + (float)i / 8) * 6.2831853f, &s, &c);
        if (i) put_line(px0, py0, x + r * c, y + r * s, level);
        if (i < 8 && i % 2 == 0) put_line(x, y, x + r * c, y + r * s, level);
        px0 = x + r * c; py0 = y + r * s;
    }
}
/* A triangle wave across the box, shifted by phase (in periods). */
static void put_zigzag(float period, float height, float phase, unsigned level)
{
    float half = period / 2, x = -80, at = frac(phase) * 2;       /* half periods into the wave at the left edge */
    float up = at < 1 ? -1 + 2 * at : 3 - 2 * at;
    while (x < 80) {
        float step = 1 - frac(at), nx = x + step * half, to = ((int)at & 1) ? -1 : 1;
        if (nx > 80) { to = up + (to - up) * (80 - x) / (nx - x); nx = 80; }
        put_line(x, up * height, nx, to * height, level);
        x = nx; up = to; at = (float)(((int)at + 1) & 1);
    }
}
static void put_filter(float cut, int high)                       /* a filter's curve: flat, a peak, down */
{
    float d = high ? -1 : 1;
    put_line(-80, 26, 80, 26, MID);
    put_line(-80 * d, -8, cut - 14 * d, -8, BRIGHT);
    put_line(cut - 14 * d, -8, cut, -24, BRIGHT);
    put_line(cut, -24, cut + 24 * d, 26, BRIGHT);
}

static void draw_sign(const struct bb_word *w, int cx, int cy)
{
    float t = (float)w->in_ms / 1000.0f, a = (float)w->amount / 100.0f;
    unsigned beat = w->in_ms / 94U;                               /* a 16th at 160 BPM */
    inked = 0;
    switch (w->sign) {
    case BB_SIGN_BRAKE: {                                         /* a wheel spins down and stops */
        float q = t > 1.4f ? 1.4f : t;
        put_wheel(0, 0, 26, 2.4f * (q - q * q / 2.8f), BRIGHT);
        put_line(-80, 27, 80, 27, MID); break; }
    case BB_SIGN_STUTTER4: case BB_SIGN_STUTTER8: {               /* the same slice, again and again */
        unsigned n = w->sign == BB_SIGN_STUTTER4 ? 4 : 8, on = w->sign == BB_SIGN_STUTTER4 ? beat % 4U : (beat * 3U) % 8U;
        for (unsigned i = 0; i < n; ++i) {
            float x = ((float)i + 0.5f) * 160 / (float)n - 80, half = 56 / (float)n;
            if (i == on) put_box(x, 0, half, 26, BRIGHT); else put_line(x - half, 26, x + half, 26, BRIGHT);
        } break; }
    case BB_SIGN_STUTTER3:                                        /* in threes: triangles */
        for (unsigned i = 0; i < 3; ++i) {
            float x = ((float)i - 1) * 54, top = i == (w->in_ms / 125U) % 3U ? -26 : 20;
            put_line(x - 22, 26, x + 22, 26, BRIGHT); put_line(x - 22, 26, x, top, BRIGHT); put_line(x, top, x + 22, 26, BRIGHT);
        } break;
    case BB_SIGN_FALL: case BB_SIGN_RISE: {                       /* a ball on the stairs */
        float d = w->sign == BB_SIGN_FALL ? 1 : -1;
        for (int i = 0; i < 6; ++i) {
            float x = -72 + (float)i * 24, y = d * ((float)i - 2.5f) * 7 + 9;
            put_line(x, y, x + 24, y, MID);
            if (i < 5) put_line(x + 24, y, x + 24, y + d * 7, MID);
        }
        float x = -60 + (float)(beat % 6U) * 24, y = d * ((float)(beat % 6U) - 2.5f) * 7 + 1;
        put_line(x - 7, y, x, y - 7, BRIGHT); put_line(x, y - 7, x + 7, y, BRIGHT); put_line(x + 7, y, x, y + 7, BRIGHT); put_line(x, y + 7, x - 7, y, BRIGHT);
        break; }
    case BB_SIGN_GATE: {                                          /* two jaws, open and shut */
        float y = beat & 1U ? 3 : 20;
        for (int d = -1; d <= 1; d += 2) {
            put_line(-70, (float)d * y, 70, (float)d * y, BRIGHT);
            put_line(-70, (float)d * y, -80, (float)d * 27, BRIGHT); put_line(70, (float)d * y, 80, (float)d * 27, BRIGHT);
        } break; }
    case BB_SIGN_CLOSE: put_filter(56 - 112 * (t > 1.5f ? 1 : t / 1.5f), 0); break;
    case BB_SIGN_OPEN: put_filter(-56 + 112 * (t > 1.5f ? 1 : t / 1.5f), 1); break;
    case BB_SIGN_LOPASS: put_filter(56 - 112 * a, 0); break;
    case BB_SIGN_HIPASS: put_filter(-56 + 112 * a, 1); break;
    case BB_SIGN_ECHO:                                            /* the same shape, further and further away */
        for (int i = 0; i < 5; ++i) {
            float q = ((float)i + frac(t * 2)) / 5;
            q = 1 - q;
            put_box(0, 0, 72 * q * q + 2, 27 * q * q + 1, q > 0.6f ? BRIGHT : q > 0.3f ? MID : DIM);
        } break;
    case BB_SIGN_REVERSE:                                         /* arrows, backwards */
        for (int i = 0; i < 4; ++i) {
            float x = -80 + (float)i * 40 + (1 - frac(t * 2.5f)) * 40;
            if (x > 54) continue;
            put_line(x + 26, -24, x, 0, BRIGHT); put_line(x, 0, x + 26, 24, BRIGHT);
        } break;
    case BB_SIGN_MANGLE:                                          /* a box that won't keep its shape */
        for (unsigned i = 0, k = w->in_ms / 125U; i < 8; ++i) {
            static const int8_t at[9][2] = {{-60, -20}, {0, -20}, {60, -20}, {60, 0}, {60, 20}, {0, 20}, {-60, 20}, {-60, 0}, {-60, -20}};
            unsigned n = (i + 1) % 8U;
            float j0 = 2 * unit(hash2(i + 31 * k, 1)) - 1, j1 = 2 * unit(hash2(i + 31 * k, 2)) - 1;
            float l0 = 2 * unit(hash2(n + 31 * k, 1)) - 1, l1 = 2 * unit(hash2(n + 31 * k, 2)) - 1;
            put_line(at[i][0] + 40 * a * j0, at[i][1] + 22 * a * j1, at[i + 1][0] + 40 * a * l0, at[i + 1][1] + 22 * a * l1, BRIGHT);
        } break;
    case BB_SIGN_ROLL: {                                          /* a box tumbles along the ground, faster and faster */
        float r = 14, turns = t * (1.5f + 3 * a), s, c, step = frac(turns), x = frac(turns / 6) * 168 - 84;
        sin_cos(step * 1.5707963f, &s, &c);
        float y = 27 - r * (s + c), px0 = 0, py0 = 0;
        put_line(-80, 27, 80, 27, MID);
        for (int i = 0; i <= 4; ++i) {
            float u = (i == 1 || i == 2 ? r : -r), v = (i == 2 || i == 3 ? r : -r), x1 = x + u * c - v * s, y1 = y + u * s + v * c;
            if (i) put_line(px0, py0, x1, y1, BRIGHT);
            px0 = x1; py0 = y1;
        } break; }
    case BB_SIGN_STRETCH: put_zigzag(14 + 90 * a, 22, 100 - t * (1.6f - 1.3f * a), BRIGHT); break;
    case BB_SIGN_FLANGE: {                                        /* two waves slide across each other */
        float slide = (0.1f + 0.4f * a) * wave(t * 0.7f);
        put_zigzag(40, 10 + 14 * a, 1 + slide, BRIGHT); put_zigzag(40, 10 + 14 * a, 1 - slide, MID); break; }
    case BB_SIGN_SIREN_SLOW: case BB_SIGN_SIREN_FAST: {           /* a lamp swings its beam */
        float at = w->sign == BB_SIGN_SIREN_SLOW ? 1.25f * wave(t * (0.4f + 0.8f * a)) : (w->in_ms / (300U - 2U * (unsigned)w->amount)) & 1U ? 1.05f : -1.05f;
        put_line(-14, 27, 14, 27, BRIGHT); put_line(-14, 27, -8, 14, BRIGHT); put_line(14, 27, 8, 14, BRIGHT); put_line(-8, 14, 8, 14, BRIGHT);
        for (int d = -1; d <= 1; d += 2) {
            float s, c;
            sin_cos(at + 0.17f * (float)d, &s, &c);
            put_line(6 * s, 12 - 6 * c, 78 * s, 12 - 40 * c, BRIGHT);
        } break; }
    case BB_SIGN_CRUSH: {                                         /* a wave turns into bigger and bigger bricks */
        float q = t > 1.5f ? 1 : t / 1.5f, w0 = 8 + 24 * q, x = -80, was = 0;
        for (int i = 0; x < 80; ++i) {
            float s, c, end = x + w0 > 80 ? 80 : x + w0, step = 4 + 14 * q;
            sin_cos((x + w0 / 2) * 0.0589f + t * 5, &s, &c);
            float y = s * 24 / step, to = step * (float)(int)(y < 0 ? y - 0.5f : y + 0.5f);
            if (i) put_line(x, was, x, to, BRIGHT);
            put_line(x, to, end, to, BRIGHT);
            was = to; x = end;
        } break; }
    case BB_SIGN_BLEND: put_box(-40 * (1 - a), 0, 34, 24, BRIGHT); put_box(40 * (1 - a), 0, 34, 24, a > 0.98f ? BRIGHT : MID); break;
    case BB_SIGN_WARP:                                            /* streaks past the windscreen */
        for (unsigned i = 0; i < 14; ++i) {
            float s, c, q = frac(t * 1.8f + unit(hash2(i, 7)));
            sin_cos((float)i * 6.2831853f / 14, &s, &c);
            float r0 = 6 + 60 * q * q, r1 = r0 + 4 + 26 * q;
            put_line(1.3f * r0 * c, 0.6f * r0 * s, 1.3f * r1 * c, 0.6f * r1 * s, BRIGHT);
        } break;
    case BB_SIGN_SAVE: {                                          /* a diamond drops into its box */
        float y = t < 0.5f ? -22 + 52 * t : 4;
        put_line(-26, -4, -26, 27, BRIGHT); put_line(-26, 27, 26, 27, BRIGHT); put_line(26, 27, 26, -4, BRIGHT);
        put_line(0, y - 18, 12, y, BRIGHT); put_line(12, y, 0, y + 18, BRIGHT); put_line(0, y + 18, -12, y, BRIGHT); put_line(-12, y, 0, y - 18, BRIGHT);
        break; }
    default: put_line(-80, 0, 80, 0, BRIGHT); break;              /* OFF: a flat line */
    }
    float sx, sy;
    entrance(w, &sx, &sy);
    for (unsigned i = 0; i < inked; ++i)
        line(cx + (int)(ink[i].x0 * sx), cy + (int)(ink[i].y0 * sy), cx + (int)(ink[i].x1 * sx), cy + (int)(ink[i].y1 * sy), ink[i].level);
}
/* Across the top of the screen, on black, so nothing behind it gets in the way:
 * a tall panel for a drawing, a slim one for words. */
enum { PANEL = 84, TEXT_PANEL = 40, TEXT_H = 26 };
static void draw_word(const struct bb_word *w)
{
    if (!w->text || w->out_ms >= BB_WORD_OUT_MS) return;
    int full = w->sign == BB_SIGN_TEXT ? TEXT_PANEL : PANEL;
    int open = w->out_ms > 0 ? full - full * w->out_ms / BB_WORD_OUT_MS : w->in_ms < 120 ? full * (int)w->in_ms / 120 : full;
    if (w->sign == BB_SIGN_OFF) fill_rect(W / 2 - 88, PANEL / 2 - 8, 176, 17, BLACK);    /* only a line */
    else fill_rect(0, full / 2 - open / 2, W, open, BLACK);
    if (w->sign == BB_SIGN_TEXT) draw_text(w, W / 2, TEXT_PANEL / 2, TEXT_H);
    else draw_sign(w, W / 2, PANEL / 2);
}

/* ── Title ──────────────────────────────────────────────────────────────── */
/* HEAVY / ROLLA in wedges that fill the whole screen, and keep trading room
 * with each other. Each letter is a few straight lines on a 20 x 20 grid,
 * stretched over its cell: a leaning four-sided box. A contour ends with -1,
 * the letter with -2. The O of ROLL has the tank's wheel in it. */
static const int8_t wedge_H[] = {0,0, 6,0, 8,8, 12,8, 14,0, 20,0, 20,20, 14,20, 12,12, 8,12, 6,20, 0,20, -1, -2};
static const int8_t wedge_E[] = {0,0, 20,0, 20,3, 7,6, 16,10, 7,14, 20,17, 20,20, 0,20, -1, -2};
static const int8_t wedge_A[] = {0,0, 20,0, 20,20, 14,20, 12,14, 8,14, 6,20, 0,20, -1, 10,4, 13,10, 7,10, -1, -2};
static const int8_t wedge_V[] = {0,0, 7,0, 10,13, 13,0, 20,0, 20,20, 0,20, -1, -2};
static const int8_t wedge_Y[] = {0,0, 7,0, 10,7, 13,0, 20,0, 15,11, 15,20, 5,20, 5,11, -1, -2};
static const int8_t wedge_R[] = {0,0, 13,0, 20,6, 11,11, 20,20, 11,20, 6,13, 6,20, 0,20, -1, 6,4, 13,6, 6,8, -1, -2};
static const int8_t wedge_L[] = {0,0, 9,0, 6,14, 20,11, 20,20, 0,20, -1, -2};
static const int8_t wedge_tyre[] = {4,0, 16,0, 20,4, 20,16, 16,20, 4,20, 0,16, 0,4, -1, -2};

/* Where the dividing lines are: across the screen (left and right end), and
 * between the letters of each row (at the row's top and bottom). */
struct layout { float bottom, across[2], down[2][2][6]; };
static float ease(float q) { return q <= 0 ? 0 : q >= 1 ? 1 : q * q * (3 - 2 * q); }
/* A size that jumps to a new value every so often, and glides there: 0..1. */
static float drift(unsigned ms, unsigned what)
{
    unsigned step = 1500U, at = ms + 350U * (what % 4U), k = at / step;
    float a = unit(hash2(k, what)), b = unit(hash2(k + 1U, what));
    return a + (b - a) * ease((float)(at % step) / 1000.0f);
}
static void title_layout(struct layout *l, unsigned ms)
{
    /* The bottom edge lifts now and then, to show PRESS PLAY. */
    unsigned turn = ms % 5000U;
    float up = ms < 2500U ? 0 : turn < 2500U ? 1 - ease((float)turn / 350.0f) : ease((float)(turn - 2500U) / 350.0f);
    if (ms < 5000U && turn < 2500U) up = 0;
    l->bottom = H - 34 * up;
    for (unsigned e = 0; e < 2; ++e) l->across[e] = l->bottom * (0.26f + 0.48f * drift(ms, 90 + e));
    for (unsigned r = 0; r < 2; ++r)
        for (unsigned e = 0; e < 2; ++e) {
            float size[5], total = 0, x = 0;
            for (unsigned i = 0; i < 5; ++i) {       /* top and bottom agree half the way: leaning, never crossed */
                size[i] = 0.42f + 1.15f * drift(ms, 10 * r + i) + 0.6f * drift(ms, 40 + 20 * e + 10 * r + i);
                /* The A is wide at its foot and the V at its top, so they lean on each other. */
                static const uint8_t share[2][2][5] = {{{100, 100, 45, 165, 120}, {100, 100, 155, 40, 70}}, {{100, 125, 105, 105, 65}, {100, 125, 95, 95, 125}}};
                size[i] = (0.35f + size[i]) * share[r][e][i] / 100.0f;
                total += size[i];
            }
            for (unsigned i = 0; i < 5; ++i) { l->down[r][e][i] = x; x += size[i] * W / total; }
            l->down[r][e][5] = W;
        }
}
static float across_at(const struct layout *l, float x) { return l->across[0] + (l->across[1] - l->across[0]) * x / W; }

/* A point of a cell: u, v 0..1 across and down it, 2 pixels in from its edges. */
static void cell_point(const struct layout *l, unsigned r, unsigned i, float u, float v, float slide, int *x, int *y)
{
    float x0 = l->down[r][0][i] + 2 + (l->down[r][0][i + 1] - l->down[r][0][i] - 5) * u;
    float x1 = l->down[r][1][i] + 2 + (l->down[r][1][i + 1] - l->down[r][1][i] - 5) * u;
    float px0 = x0 + (x1 - x0) * v, mid = across_at(l, px0), y0 = r ? mid + 2 : 2, y1 = r ? l->bottom - 3 : mid - 3;
    *x = (int)px0; *y = (int)(y0 + (y1 - y0) * v + (r ? slide : -slide));
}
static void draw_layout(const struct layout *l, unsigned ms, float slide, unsigned level)
{
    static const int8_t *const letters[2][5] = {{wedge_H, wedge_E, wedge_A, wedge_V, wedge_Y}, {wedge_R, wedge_tyre, wedge_L, wedge_L, wedge_A}};
    for (unsigned r = 0; r < 2; ++r)
        for (unsigned i = 0; i < 5; ++i) {
            int x0, y0, x1, y1;
            for (const int8_t *s = letters[r][i]; *s != -2; ++s) {
                const int8_t *first = s;
                for (int last = 0; !last; s += 2) {
                    last = s[2] < 0;
                    const int8_t *to = last ? first : s + 2;
                    cell_point(l, r, i, s[0] / 20.0f, s[1] / 20.0f, slide, &x0, &y0);
                    cell_point(l, r, i, to[0] / 20.0f, to[1] / 20.0f, slide, &x1, &y1);
                    line(x0, y0, x1, y1, level);
                }
            }
            if (letters[r][i] != wedge_tyre) continue;
            int hx, hy;
            cell_point(l, r, i, 0.5f, 0.5f, slide, &hx, &hy);
            for (unsigned n = 0; n < 8; ++n) {       /* the wheel: eight sides, four spokes */
                float s, c;
                sin_cos(((float)(ms % 4000U) / 4000.0f + (float)n / 8) * 6.2831853f, &s, &c);
                cell_point(l, r, i, 0.5f + 0.34f * c, 0.5f + 0.34f * s, slide, &x0, &y0);
                if (n % 2 == 0) line(hx, hy, x0, y0, level);
                sin_cos(((float)(ms % 4000U) / 4000.0f + (float)(n + 1) / 8) * 6.2831853f, &s, &c);
                cell_point(l, r, i, 0.5f + 0.34f * c, 0.5f + 0.34f * s, slide, &x1, &y1);
                line(x0, y0, x1, y1, level);
            }
        }
}
/* The picture until you start; then the two rows part and there is the tank. */
static void draw_title(unsigned ms, int out)
{
    struct layout l, trail;
    float q = out < 0 ? 0 : (float)out / BB_TITLE_OUT_MS, slide = 250 * q * q;
    title_layout(&l, ms);
    for (int x = 0; x < W; ++x) {
        int mid = (int)across_at(&l, (float)x), a = mid - (int)slide, b = mid + (int)slide;
        for (int y = 0; y < a; ++y) clear_px(x, y);
        for (int y = b < 0 ? 0 : b; y < H; ++y) clear_px(x, y);
    }
    if (out < 0 && ms > 160) {                       /* the last picture still glowing on the tube */
        title_layout(&trail, ms - 160);
        draw_layout(&trail, ms - 160, 0, DIM);
    }
    draw_layout(&l, ms, slide, BRIGHT);
    if (out < 0 && l.bottom < H - 26) {
        static const char press[] = "PRESS PLAY";
        for (unsigned i = 0; i < sizeof press - 1; ++i) {
            struct glyph g = {(float)W / 2 + ((float)i - 4.5f) * 19, H - 14, 12, 17};
            draw_glyph(&g, press[i], 0, BRIGHT);
        }
    }
}

static void frame_overlay(void)
{
    const struct bb_view *v = &fr.v;
    const struct cam *k = &fr.k;
    flag_check(FAR + 1);
    float t = (float)(fm1_millis() % 4000U) * (6.2831853f / 4000.0f);

    /* The tank, pitched and rolled to the ground: projected first, for its box. */
    float sp, cp, sr, cr;
    static float pts[20][3];
    sin_cos(v->pitch, &sp, &cp);
    sin_cos(v->roll, &sr, &cr);
    int ok = tw != 0;
    for (unsigned i = 0; i < 20 && ok; ++i) {
        float x = tank_v[i][0] * TANK_SCALE, y = tank_v[i][1] * TANK_SCALE, z = tank_v[i][2] * TANK_SCALE;
        float y1 = y * cp + z * sp, z1 = z * cp - y * sp, x2 = x * cr - y1 * sr, y2 = x * sr + y1 * cr;
        ok = project(k, v->x + k->fx * z1 + k->rx * x2, v->y + k->fy * z1 + k->ry * x2, fr.ground + y2, pts[i]);
    }

    for (unsigned n = fr.flags; n-- > 0;)             /* beyond the tank, far to near */
        if (flag[n].shown && flag[n].p[2] > CAM_BACK) draw_marker(n, t);

    if (ok) {                                         /* each part blanked, then the edges */
        for (unsigned part = 0; part < 3; ++part) {
            static float poly[8][2];
            unsigned n = 0;
            for (unsigned i = tank_parts[part][0]; i < tank_parts[part][1]; ++i, ++n) { poly[n][0] = pts[i][0]; poly[n][1] = pts[i][1]; }
            blank_hull((const float (*)[2])poly, hull(poly, n));
        }
        for (unsigned e = 0; e < 27; ++e)
            line((int)pts[tank_e[e][0]][0], (int)pts[tank_e[e][0]][1], (int)pts[tank_e[e][1]][0], (int)pts[tank_e[e][1]][1], BRIGHT);
    }

    for (unsigned n = fr.flags; n-- > 0;)          /* between the camera and the tank: over it */
        if (flag[n].shown && flag[n].p[2] <= CAM_BACK) draw_marker(n, t);

    if (v->title) draw_title(v->title_ms, v->title_out_ms);
    draw_word(&v->place);
    draw_word(&v->word);
    for (int i = 0; i < 4; ++i)                        /* one bar per FX knob in use, along the bottom edge */
        if (v->knob[i]) {
            int cx = 30 + 60 * i, fill = v->knob[i] * 24 / 100;
            if (!fill) fill = v->knob[i] < 0 ? -1 : 1;
            fill_rect(cx - 27, H - 9, 54, 9, BLACK);
            fill_rect(cx - 25, H - 5, 50, 1, MID);
            fill_rect(fill < 0 ? cx + fill : cx, H - 7, fill < 0 ? -fill : fill, 5, BRIGHT);
            fill_rect(cx, H - 8, 1, 7, BRIGHT);
        }
}

/* Send bands of the frame to the screen in the theme colour, skipping bands
 * that show the same as last time, until the step has used its time budget.
 * The screen link is the slow part (about 7 ms a 16-row band), so each band
 * goes as two 8-row halves by DMA from alternate halves of bb_band: one half
 * is built while the other is on the wire, and the last one sent finishes
 * between ticks. Returns 1 when the frame has been handed over. */
enum { HALF_BAND = BAND / 2 };
static unsigned dma_half;                        /* half of bb_band to fill next */

static void dma_wait(void) { while (fm1_screen_pending() > 0) {} }

static void send_half(unsigned y, const uint16_t pal[4])
{
    uint16_t *dst = band + dma_half * W * HALF_BAND;      /* not the half in flight */
    const uint8_t *src = fb + y * W / 4;
    for (unsigned i = 0; i < W * HALF_BAND / 4; ++i, dst += 4) {      /* 4 pixels a byte */
        unsigned q = src[i];
        dst[0] = pal[q & 3U]; dst[1] = pal[q >> 2 & 3U]; dst[2] = pal[q >> 4 & 3U]; dst[3] = pal[q >> 6];
    }
    dma_wait();
    uint16_t *buf = band + dma_half * W * HALF_BAND;
    if (fm1_screen_submit(0, y, W, HALF_BAND, buf, W * HALF_BAND) != 0) {
        dma_wait();                                  /* busy or refused: send it the blocking way */
        (void)fm1_screen_blit(0, y, W, HALF_BAND, buf, W * HALF_BAND);
    }
    dma_half ^= 1U;
}

static int frame_send(uint32_t t0)
{
    const uint8_t *rgb = theme_rgb[fr.v.theme % BB_VIEW_THEMES];
    uint16_t pal[4] = {rgb565(rgb, 4), rgb565(rgb, 36), rgb565(rgb, 70), rgb565(rgb, 100)};
    while (fr.y0 < H) {                              /* H is a whole number of bands */
        unsigned b = fr.y0 / BAND;
        const uint32_t *words = fb_words + fr.y0 * W / 16;
        uint32_t h = 2166136261U ^ fr.v.theme;
        for (unsigned i = 0; i < BAND * W / 16; ++i) h = (h ^ words[i]) * 16777619U;
        if (!fr.hash_ok || fr.hash[b] != h) {
            if (fm1_millis() - t0 >= SEND_BUDGET_MS) return 0;     /* next tick */
            send_half(fr.y0, pal);
            send_half(fr.y0 + HALF_BAND, pal);
            fr.hash[b] = h;
            ++fr.sent;
        }
        fr.y0 += BAND;
    }
    fr.hash_ok = 1;
    return 1;
}

void bb_view_idle(void) { dma_wait(); }

int bb_view_step(const struct bb_view *v, struct bb_view_timing *t)
{
    uint32_t t0 = fm1_millis();
    int done = 0;
    if (fr.stage == 0) {                             /* the whole picture: ~8 ms on the FM-1 */
        frame_start(v);
        if (v->title && v->title_out_ms < 0) { draw_title(v->title_ms, -1); draw_word(&v->word); }     /* it fills the screen */
        else { frame_terrain(1000); frame_overlay(); }
        fr.y0 = fr.sent = 0;
        fr.stage = 1;
        fr.render_ms = fm1_millis() - t0;
        fr.transfer_ms = 0;
        fr.max_ms = fr.render_ms;
    }
    uint32_t t1 = fm1_millis();
    if (frame_send(t0)) { fr.stage = 0; done = 1; }
    unsigned ms = fm1_millis() - t1;
    fr.transfer_ms += ms;
    if (fm1_millis() - t0 > fr.max_ms) fr.max_ms = fm1_millis() - t0;
    if (done && t) { t->render_ms = fr.render_ms; t->transfer_ms = fr.transfer_ms; t->max_step_ms = fr.max_ms; t->bands = fr.sent; }
    return done;
}

void bb_view_reset(void) { dma_wait(); memset(fb_words, 0, sizeof fb_words); fr.stage = 0; fr.hash_ok = 0; }
