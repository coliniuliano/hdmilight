#include "hl_blackborder.h"
#include <string.h>
#include <math.h>

#define SAMPLES     12   /* probe positions across each scan line */
#define MARGIN       1   /* outermost probe per side: ~4% in, further out than any caption reaches */
#define MAXBRIGHT    8   /* consecutive non-black lines still taken for a caption band */
#define SEARCH_DEN   4   /* bars are looked for in the outer 1/SEARCH_DEN of each axis */

void hl_blackborder_init(hl_blackborder *b, bool enabled, float threshold_percent)
{
    memset(b, 0, sizeof(*b));
    b->enabled = enabled;
    int t = (int)ceilf((threshold_percent / 100.0f) * 255.0f);
    b->threshold = (uint8_t)(t < 0 ? 0 : (t > 255 ? 255 : t));
    b->unknownSwitchCnt = 600;   /* 20 s at 30 fps: a black screen keeps the bars it had */
    b->fastSwitchCnt = 3;        /* 100 ms: an aspect change */
    b->slowSwitchCnt = 20;       /* 0.7 s: a couple of lines, probably noise */
    b->deadband = 1;
    b->bigChange = 3;
    b->blurRemoveCnt = 1;
    b->current.unknown = true;
    b->candidate.unknown = true;
}

static inline bool is_black(const hl_blackborder *b, const uint8_t *rgb, int stride, int x, int y)
{
    const uint8_t *p = rgb + (size_t)y * stride + (size_t)x * 3;
    return p[0] < b->threshold && p[1] < b->threshold && p[2] < b->threshold;
}

/* How far in from an edge a bar is looked for, capped so the per-line profile fits a uint32. */
static inline int clamp_limit(int size)
{
    const int l = size / SEARCH_DEN;
    return l > 32 ? 32 : l;
}

/* Probe positions: the centres of SAMPLES equal slices of [lo,hi), so the outermost sit a half
 * slice in from each end. */
static inline int probe_pos(int lo, int hi, int i)
{
    return lo + ((2 * i + 1) * (hi - lo)) / (2 * SAMPLES);
}

/* The span a scan line covers: inset by the border already found on the other axis, so a
 * pillarboxed frame does not read its own black pillars as part of every row. */
static void probe_span(const hl_blackborder *b, int size, int other_border, int *lo, int *hi)
{
    int m = b->current.unknown ? 0 : other_border;
    if (m < 0 || size - 2 * m < 4 * SAMPLES) m = 0;
    *lo = m;
    *hi = size - m;
}

typedef struct {
    int      depth;    /* lines of border this edge is sure of */
    bool     unknown;  /* the whole search range was black: this edge says nothing */
    uint32_t black;    /* bit i: line i (counting in from the edge) was black at every probe */
} hl_edge;

/* Walk one edge inwards over the whole search range. `rows` scans rows (line = y, probes along x),
 * otherwise columns. `depth` stops where the picture plainly begins; the black-line bitmask is kept
 * for the whole range so the opposite edge can be checked against a deeper bar later. */
static hl_edge scan_edge(const hl_blackborder *b, const uint8_t *rgb, int stride, bool rows,
                         int from, int step, int limit, int lo, int hi)
{
    hl_edge e = { 0, false, 0 };
    int last_black = -1, bright = 0;
    bool stopped = false;
    for (int i = 0; i < limit; i++) {
        const int line = from + i * step;
        int lit = 0, margin_lit = 0;
        for (int s = 0; s < SAMPLES; s++) {
            const int p = probe_pos(lo, hi, s);
            if (rows ? is_black(b, rgb, stride, p, line) : is_black(b, rgb, stride, line, p)) continue;
            lit++;
            if (s < MARGIN || s >= SAMPLES - MARGIN) margin_lit++;
        }
        if (lit == 0) {
            e.black |= 1u << i;
            if (!stopped) { last_black = i; bright = 0; }
            continue;
        }
        /* Lit right out at the frame edge, or lit for more lines than a caption band is tall:
         * the picture starts here. Text inside a bar always has more bar behind it, so keep
         * recording the profile either way. */
        if (margin_lit > 0 || ++bright > MAXBRIGHT) stopped = true;
    }
    e.depth = last_black + 1;
    e.unknown = (last_black == limit - 1);
    return e;
}

/* Could this edge be a bar `d` lines deep whose black is interrupted only by text? The bar need not
 * end on black: subtitles are routinely drawn straddling the boundary, so the text runs right up to
 * where the picture starts. */
static bool supports(const hl_edge *e, int d)
{
    if (d <= 0 || d > 32) return false;
    int run = 0;
    for (int i = 0; i < d; i++) {
        if (e->black & (1u << i)) run = 0;
        else if (++run > MAXBRIGHT) return false;      /* too tall a gap to be a caption */
    }
    return true;
}

/* Reconcile two opposite edges. Bars are symmetric, so the deeper reading wins when the shallower
 * edge can still be read as that same bar with a caption sitting in it -- the top bar settles what
 * the subtitles at the bottom hide. Otherwise the smaller wins: cropping less is the safe error. */
static int combine(hl_edge a, hl_edge c, bool *unknown)
{
    if (a.unknown && c.unknown) { *unknown = true; return 0; }
    *unknown = false;
    if (a.unknown) return c.depth;
    if (c.unknown) return a.depth;
    const hl_edge *deep = a.depth >= c.depth ? &a : &c;
    const hl_edge *shallow = a.depth >= c.depth ? &c : &a;
    if (deep->depth > shallow->depth && supports(shallow, deep->depth)) return deep->depth;
    return shallow->depth;
}

static hl_border detect(const hl_blackborder *b, const uint8_t *rgb, int width, int height, int stride)
{
    const int hlimit = clamp_limit(height), vlimit = clamp_limit(width);
    int lo, hi;
    probe_span(b, width, b->current.verticalSize, &lo, &hi);
    const hl_edge top = scan_edge(b, rgb, stride, true, 0, 1, hlimit, lo, hi);
    const hl_edge bottom = scan_edge(b, rgb, stride, true, height - 1, -1, hlimit, lo, hi);
    probe_span(b, height, b->current.horizontalSize, &lo, &hi);
    const hl_edge left = scan_edge(b, rgb, stride, false, 0, 1, vlimit, lo, hi);
    const hl_edge right = scan_edge(b, rgb, stride, false, width - 1, -1, vlimit, lo, hi);

    bool hu = false, vu = false;
    hl_border r;
    r.horizontalSize = combine(top, bottom, &hu);
    r.verticalSize = combine(left, right, &vu);
    r.unknown = hu || vu;
    return r;
}

void hl_blackborder_cells(const hl_blackborder *b, int width, int height,
                          void (*mark)(void *ctx, int x, int y), void *ctx)
{
    if (!b->enabled) return;
    const int hlimit = clamp_limit(height), vlimit = clamp_limit(width);
    int lo, hi;
    probe_span(b, width, b->current.verticalSize, &lo, &hi);
    for (int s = 0; s < SAMPLES; s++) {
        const int x = probe_pos(lo, hi, s);
        for (int i = 0; i < hlimit; i++) { mark(ctx, x, i); mark(ctx, x, height - 1 - i); }
    }
    probe_span(b, height, b->current.horizontalSize, &lo, &hi);
    for (int s = 0; s < SAMPLES; s++) {
        const int y = probe_pos(lo, hi, s);
        for (int i = 0; i < vlimit; i++) { mark(ctx, i, y); mark(ctx, width - 1 - i, y); }
    }
}

static inline int iabs(int v) { return v < 0 ? -v : v; }

static bool update_border(hl_blackborder *b, hl_border n)
{
    if (n.unknown) {                              /* nothing to see: hold what we have */
        b->candidateCnt = 0;
        if (b->current.unknown) return false;
        if (++b->unknownCnt < b->unknownSwitchCnt) return false;
        b->current = n;
        return true;
    }
    b->unknownCnt = 0;

    /* Count frames that agree to within a line, tracking the newest reading. */
    if (!b->candidate.unknown &&
        iabs(n.horizontalSize - b->candidate.horizontalSize) <= 1 &&
        iabs(n.verticalSize - b->candidate.verticalSize) <= 1) b->candidateCnt++;
    else b->candidateCnt = 1;
    b->candidate = n;

    if (b->current.unknown) { b->current = n; b->candidateCnt = 0; return true; }

    const int dh = iabs(n.horizontalSize - b->current.horizontalSize);
    const int dv = iabs(n.verticalSize - b->current.verticalSize);
    const unsigned d = (unsigned)(dh > dv ? dh : dv);
    if (d <= b->deadband) return false;
    if (b->candidateCnt < (d > b->bigChange ? b->fastSwitchCnt : b->slowSwitchCnt)) return false;
    b->current = n;
    b->candidateCnt = 0;
    return true;
}

bool hl_blackborder_process_rgb8(hl_blackborder *b, const uint8_t *rgb, int width, int height, int stride_bytes)
{
    if (!b->enabled) {
        const hl_border none = { true, 0, 0 };
        const bool changed = !b->current.unknown;
        b->current = none;
        return changed;
    }
    hl_border img = detect(b, rgb, width, height, stride_bytes);
    if (img.horizontalSize > 0) img.horizontalSize += (int)b->blurRemoveCnt;
    if (img.verticalSize > 0) img.verticalSize += (int)b->blurRemoveCnt;
    return update_border(b, img);
}
