/* Black border detection. Started as a port of HyperHDR v22 blackborder/ (MIT) and keeps its shape
 * -- a per-frame estimate followed by a hysteresis stage -- but both halves have been replaced.
 *
 * HyperHDR probes a single scan line per edge (the bottom one runs down the centre column), so a
 * centred subtitle sitting inside a letterbox bar reads as "picture starts here" and collapses the
 * bar. Instead each edge is walked line by line over its outer quarter, sampling SAMPLES points
 * across the span: a line of pure black extends the bar, a line whose bright pixels stay clear of
 * the outer margins is taken for a caption and skipped, and anything else ends the scan. The two
 * opposite edges are then reconciled, so a clean bar on one side rescues a caption-spoiled reading
 * on the other.
 *
 * The hysteresis switches on the size of the change rather than a fixed count: a real aspect change
 * moves the bar by many lines and is applied in a few frames, while one-line jitter is ignored. */
#pragma once
#include "hl_types.h"

typedef struct {
    bool unknown;
    int  horizontalSize;   /* lines of border at top/bottom */
    int  verticalSize;     /* columns of border at left/right */
} hl_border;

typedef struct {
    bool enabled;
    uint8_t threshold;          /* 8-bit; HyperHDR default 5% -> 13 */
    unsigned unknownSwitchCnt;  /* frames of an all-black frame before the border is dropped */
    unsigned fastSwitchCnt;     /* frames before a large change is applied */
    unsigned slowSwitchCnt;     /* frames before a small change is applied */
    unsigned deadband;          /* lines: a change this small is never applied */
    unsigned bigChange;         /* lines: a change larger than this takes fastSwitchCnt */
    unsigned blurRemoveCnt;
    /* state */
    hl_border current, candidate;
    unsigned candidateCnt, unknownCnt;
} hl_blackborder;

void hl_blackborder_init(hl_blackborder *b, bool enabled, float threshold_percent);

/* Run on an 8-bit RGB frame. Returns true when the applied border changed. */
bool hl_blackborder_process_rgb8(hl_blackborder *b, const uint8_t *rgb, int width, int height, int stride_bytes);

/* Enumerate every cell the next detection will read, so a caller that fills the frame lazily
 * (hl_pipeline's edge_only mask) covers exactly the scan. Re-enumerate whenever the border moves. */
void hl_blackborder_cells(const hl_blackborder *b, int width, int height,
                          void (*mark)(void *ctx, int x, int y), void *ctx);
