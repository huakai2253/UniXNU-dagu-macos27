// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C Graphical Multi-OS UEFI Boot Picker (DaguBootMenu)
 * for Xiaomi Pad 5 Pro 12.4 (dagu / 22081281AC, SM8250-AC, 1600x2560 @ 120 Hz).
 *
 * Features:
 *   - Logical 2560x1600 landscape UI automatically rotated onto dagu's native 1600x2560
 *     BGRX8 GOP portrait framebuffer (or drawn 1:1 on landscape framebuffers).
 *   - Built-in crisp 5x7 scalable bitmap font & vector icons (zero external assets required).
 *   - 4 interactive boot cards: macOS 27.3, HyperOS (Android), Recovery & Installer, Fastboot.
 *   - Full Volume+/Volume-/Power key navigation + direct touch tap hit-testing.
 *   - Boot Guard integration: shows Active Slot (A/B), trial status, and amber rollback alert.
 *
 * Zero OS/EDK2 dependencies: builds identically in Mu-Silicium UEFI and host C11/ASan tests.
 */
#ifndef DAGU_BOOT_MENU_H
#define DAGU_BOOT_MENU_H

#if !defined(DAGU_UEFI_BUILD)
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#endif
#include "DaguBootGuard.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DAGU_BM_LOGICAL_W      2560U
#define DAGU_BM_LOGICAL_H      1600U
#define DAGU_BM_CARD_COUNT     4U
#define DAGU_BM_DEFAULT_MS     5000U

typedef enum dagu_bm_action {
    DAGU_BM_ACTION_NONE     = 0,
    DAGU_BM_ACTION_MACOS    = 1,
    DAGU_BM_ACTION_HYPEROS  = 2,
    DAGU_BM_ACTION_RECOVERY = 3,
    DAGU_BM_ACTION_FASTBOOT = 4,
} dagu_bm_action_t;

typedef enum dagu_bm_input_kind {
    DAGU_BM_INPUT_NONE      = 0,
    DAGU_BM_INPUT_PREV      = 1, /* Volume Up / Left */
    DAGU_BM_INPUT_NEXT      = 2, /* Volume Down / Right */
    DAGU_BM_INPUT_CONFIRM   = 3, /* Power / Enter */
    DAGU_BM_INPUT_TOUCH     = 4, /* Logical landscape (x, y) tap */
    DAGU_BM_INPUT_TICK_MS   = 5, /* Elapsed ms tick */
} dagu_bm_input_kind_t;

typedef struct dagu_bm_fb {
    uint32_t *pixels;      /* 32-bit BGRX8 (0x00RRGGBB in little-endian u32) */
    uint32_t  width;       /* Physical width: 1600 (dagu portrait GOP) or 2560 (landscape) */
    uint32_t  height;      /* Physical height: 2560 (dagu portrait GOP) or 1600 (landscape) */
    uint32_t  stride_px;   /* Pixels per scanline (>= width) */
    uint8_t   rotate_cw90; /* 1 when physical is 1600x2560 portrait -> rotate logical 2560x1600 */
} dagu_bm_fb_t;

typedef struct dagu_bm_rect {
    uint32_t x, y, w, h;
} dagu_bm_rect_t;

typedef struct dagu_bm_state {
    uint32_t          selected;          /* 0..3 */
    uint32_t          countdown_ms;      /* remaining auto-boot ms */
    uint32_t          countdown_total;   /* total ms for progress bar */
    uint8_t           countdown_active;  /* 1 while auto-boot timer runs */
    uint8_t           dirty;             /* 1 = needs redraw */
    dagu_bm_action_t  chosen;            /* non-zero when confirmed */
    dagu_boot_guard_t guard;             /* Boot Guard snapshot */
    dagu_bm_rect_t    card_rects[DAGU_BM_CARD_COUNT];
    dagu_bm_rect_t    confirm_rect;
} dagu_bm_state_t;

/* ---- Compact 5x7 ASCII Bitmap Font (0x20..0x5F; lowercase auto-folded cleanly) ---- */
static inline const uint8_t *
dagu_bm_glyph5x7(char c)
{
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    static const uint8_t kSpace[7] = {0,0,0,0,0,0,0};
    static const uint8_t kDigits[10][7] = {
        {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, /* 0 */
        {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, /* 1 */
        {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F}, /* 2 */
        {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}, /* 3 */
        {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, /* 4 */
        {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, /* 5 */
        {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, /* 6 */
        {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, /* 7 */
        {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, /* 8 */
        {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, /* 9 */
    };
    static const uint8_t kAlpha[26][7] = {
        {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, /* A */
        {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, /* B */
        {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, /* C */
        {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}, /* D */
        {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, /* E */
        {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, /* F */
        {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, /* G */
        {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, /* H */
        {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, /* I */
        {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, /* J */
        {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, /* K */
        {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, /* L */
        {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, /* M */
        {0x11,0x19,0x15,0x13,0x11,0x11,0x11}, /* N */
        {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, /* O */
        {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, /* P */
        {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, /* Q */
        {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, /* R */
        {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, /* S */
        {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, /* T */
        {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, /* U */
        {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, /* V */
        {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}, /* W */
        {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, /* X */
        {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, /* Y */
        {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, /* Z */
    };
    static const uint8_t kDot[7]    = {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C};
    static const uint8_t kColon[7]  = {0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00};
    static const uint8_t kDash[7]   = {0x00,0x00,0x00,0x1F,0x00,0x00,0x00};
    static const uint8_t kSlash[7]  = {0x01,0x02,0x02,0x04,0x08,0x08,0x10};
    static const uint8_t kPlus[7]   = {0x00,0x04,0x04,0x1F,0x04,0x04,0x00};
    static const uint8_t kPipe[7]   = {0x04,0x04,0x04,0x04,0x04,0x04,0x04};
    static const uint8_t kLParen[7] = {0x02,0x04,0x08,0x08,0x08,0x04,0x02};
    static const uint8_t kRParen[7] = {0x08,0x04,0x02,0x02,0x02,0x04,0x08};
    static const uint8_t kComma[7]  = {0x00,0x00,0x00,0x00,0x06,0x04,0x08};
    static const uint8_t kAt[7]     = {0x0E,0x11,0x17,0x15,0x17,0x10,0x0E};
    static const uint8_t kBang[7]   = {0x04,0x04,0x04,0x04,0x04,0x00,0x04};
    static const uint8_t kAmp[7]    = {0x0C,0x12,0x14,0x08,0x15,0x12,0x0D};
    static const uint8_t kPct[7]    = {0x19,0x1A,0x02,0x04,0x08,0x0B,0x13};
    static const uint8_t kEq[7]     = {0x00,0x00,0x1F,0x00,0x1F,0x00,0x00};
    static const uint8_t kUnder[7]  = {0x00,0x00,0x00,0x00,0x00,0x00,0x1F};
    static const uint8_t kGt[7]     = {0x10,0x08,0x04,0x02,0x04,0x08,0x10};
    static const uint8_t kLt[7]     = {0x02,0x04,0x08,0x10,0x08,0x04,0x02};

    if (c >= '0' && c <= '9') return kDigits[c - '0'];
    if (c >= 'A' && c <= 'Z') return kAlpha[c - 'A'];
    switch (c) {
    case '.': return kDot;   case ':': return kColon;  case '-': return kDash;
    case '/': return kSlash; case '+': return kPlus;   case '|': return kPipe;
    case '(': return kLParen;case ')': return kRParen; case ',': return kComma;
    case '@': return kAt;    case '!': return kBang;   case '&': return kAmp;
    case '%': return kPct;   case '=': return kEq;     case '_': return kUnder;
    case '>': return kGt;    case '<': return kLt;
    default:  return kSpace;
    }
}

/* ---- Low-Level Pixel & Shape Primitives (Auto-Rotates Landscape 2560x1600 -> Portrait 1600x2560) ---- */
static inline void
dagu_bm_put_px(const dagu_bm_fb_t *fb, uint32_t lx, uint32_t ly, uint32_t bgrx)
{
    if (!fb || !fb->pixels || lx >= DAGU_BM_LOGICAL_W || ly >= DAGU_BM_LOGICAL_H) return;
    uint32_t px, py;
    if (fb->rotate_cw90) {
        /* Map logical landscape (2560x1600) onto dagu 1600x2560 portrait panel (90 deg CW) */
        px = (fb->width > ly) ? (fb->width - 1U - ly) : 0U;
        py = lx;
    } else {
        px = lx;
        py = ly;
    }
    if (px < fb->width && py < fb->height) {
        fb->pixels[(size_t)py * (size_t)fb->stride_px + px] = bgrx;
    }
}

static inline uint32_t
dagu_bm_lerp_rgb(uint32_t c0, uint32_t c1, uint32_t num, uint32_t den)
{
    if (den == 0U) return c0;
    uint32_t r0 = (c0 >> 16) & 0xFFU, g0 = (c0 >> 8) & 0xFFU, b0 = c0 & 0xFFU;
    uint32_t r1 = (c1 >> 16) & 0xFFU, g1 = (c1 >> 8) & 0xFFU, b1 = c1 & 0xFFU;
    uint32_t r = r0 + (uint32_t)(((int32_t)(r1 - r0) * (int32_t)num) / (int32_t)den);
    uint32_t g = g0 + (uint32_t)(((int32_t)(g1 - g0) * (int32_t)num) / (int32_t)den);
    uint32_t b = b0 + (uint32_t)(((int32_t)(b1 - b0) * (int32_t)num) / (int32_t)den);
    return (r << 16) | (g << 8) | b;
}

static inline void
dagu_bm_fill_rect(const dagu_bm_fb_t *fb, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t col)
{
    for (uint32_t dy = 0; dy < h; dy++) {
        for (uint32_t dx = 0; dx < w; dx++) {
            dagu_bm_put_px(fb, x + dx, y + dy, col);
        }
    }
}

static inline void
dagu_bm_fill_rrect(const dagu_bm_fb_t *fb, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t r, uint32_t col)
{
    if (r * 2U > w) r = w / 2U;
    if (r * 2U > h) r = h / 2U;
    uint32_t r2 = r * r;
    for (uint32_t dy = 0; dy < h; dy++) {
        uint32_t cy = (dy < r) ? (r - dy) : ((dy >= h - r) ? (dy - (h - r - 1U)) : 0U);
        for (uint32_t dx = 0; dx < w; dx++) {
            uint32_t cx = (dx < r) ? (r - dx) : ((dx >= w - r) ? (dx - (w - r - 1U)) : 0U);
            if (cx == 0U || cy == 0U || (cx * cx + cy * cy <= r2)) {
                dagu_bm_put_px(fb, x + dx, y + dy, col);
            }
        }
    }
}

static inline void
dagu_bm_stroke_rrect(const dagu_bm_fb_t *fb, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                     uint32_t r, uint32_t thick, uint32_t col)
{
    if (r * 2U > w) r = w / 2U;
    if (r * 2U > h) r = h / 2U;
    uint32_t r2 = r * r;
    uint32_t ri = (r > thick) ? (r - thick) : 0U;
    uint32_t ri2 = ri * ri;
    for (uint32_t dy = 0; dy < h; dy++) {
        int in_y_edge = (dy < thick || dy >= h - thick);
        uint32_t cy = (dy < r) ? (r - dy) : ((dy >= h - r) ? (dy - (h - r - 1U)) : 0U);
        for (uint32_t dx = 0; dx < w; dx++) {
            int in_x_edge = (dx < thick || dx >= w - thick);
            uint32_t cx = (dx < r) ? (r - dx) : ((dx >= w - r) ? (dx - (w - r - 1U)) : 0U);
            if (cx > 0U && cy > 0U) {
                uint32_t d2 = cx * cx + cy * cy;
                if (d2 <= r2 && d2 >= ri2) dagu_bm_put_px(fb, x + dx, y + dy, col);
            } else if (in_x_edge || in_y_edge) {
                dagu_bm_put_px(fb, x + dx, y + dy, col);
            }
        }
    }
}

static inline uint32_t
dagu_bm_text_width(const char *s, uint32_t scale)
{
    size_t n = s ? strlen(s) : 0U;
    return n ? (uint32_t)(n * 6U * scale - scale) : 0U;
}

static inline void
dagu_bm_draw_text(const dagu_bm_fb_t *fb, uint32_t x, uint32_t y, uint32_t scale, uint32_t col, const char *s)
{
    if (!s || scale == 0U) return;
    uint32_t cx = x;
    for (; *s; s++) {
        const uint8_t *g = dagu_bm_glyph5x7(*s);
        for (uint32_t row = 0; row < 7U; row++) {
            uint8_t bits = g[row];
            for (uint32_t col_i = 0; col_i < 5U; col_i++) {
                if (bits & (1U << (4U - col_i))) {
                    dagu_bm_fill_rect(fb, cx + col_i * scale, y + row * scale, scale, scale, col);
                }
            }
        }
        cx += 6U * scale;
    }
}

static inline void
dagu_bm_draw_text_centered(const dagu_bm_fb_t *fb, uint32_t cx, uint32_t y, uint32_t scale, uint32_t col, const char *s)
{
    uint32_t w = dagu_bm_text_width(s, scale);
    dagu_bm_draw_text(fb, (cx > w / 2U) ? (cx - w / 2U) : 0U, y, scale, col, s);
}

/* Crisp vector icons for the 4 boot targets */
static inline void
dagu_bm_draw_icon(const dagu_bm_fb_t *fb, uint32_t idx, uint32_t cx, uint32_t cy, uint32_t accent)
{
    if (idx == 0U) {
        /* macOS Desktop Monitor icon */
        dagu_bm_fill_rrect(fb, cx - 92U, cy - 68U, 184U, 120U, 16U, accent);
        dagu_bm_fill_rrect(fb, cx - 78U, cy - 54U, 156U, 92U, 8U, 0x0F172AU);
        dagu_bm_fill_rect(fb, cx - 18U, cy + 52U, 36U, 22U, accent);
        dagu_bm_fill_rrect(fb, cx - 54U, cy + 72U, 108U, 14U, 7U, accent);
        dagu_bm_draw_text_centered(fb, cx, cy - 22U, 4U, accent, "27");
    } else if (idx == 1U) {
        /* HyperOS Tablet icon */
        dagu_bm_fill_rrect(fb, cx - 88U, cy - 62U, 176U, 124U, 18U, accent);
        dagu_bm_fill_rrect(fb, cx - 74U, cy - 48U, 148U, 96U, 10U, 0x0F172AU);
        dagu_bm_draw_text_centered(fb, cx, cy - 16U, 4U, accent, "MI");
    } else if (idx == 2U) {
        /* Recovery Shield / Toolbox icon */
        dagu_bm_fill_rrect(fb, cx - 76U, cy - 76U, 152U, 152U, 28U, accent);
        dagu_bm_fill_rrect(fb, cx - 60U, cy - 60U, 120U, 120U, 20U, 0x0F172AU);
        dagu_bm_fill_rect(fb, cx - 12U, cy - 40U, 24U, 80U, accent);
        dagu_bm_fill_rect(fb, cx - 40U, cy - 12U, 80U, 24U, accent);
    } else {
        /* Fastboot / Silicon Chip icon */
        dagu_bm_fill_rrect(fb, cx - 64U, cy - 64U, 128U, 128U, 14U, accent);
        dagu_bm_fill_rrect(fb, cx - 48U, cy - 48U, 96U, 96U, 8U, 0x0F172AU);
        for (uint32_t k = 0; k < 4U; k++) {
            uint32_t off = k * 28U;
            dagu_bm_fill_rect(fb, cx - 42U + off, cy - 82U, 12U, 18U, accent);
            dagu_bm_fill_rect(fb, cx - 42U + off, cy + 64U, 12U, 18U, accent);
            dagu_bm_fill_rect(fb, cx - 82U, cy - 42U + off, 18U, 12U, accent);
            dagu_bm_fill_rect(fb, cx + 64U, cy - 42U + off, 18U, 12U, accent);
        }
        dagu_bm_draw_text_centered(fb, cx, cy - 14U, 4U, accent, "FB");
    }
}

static inline void
dagu_bm_init(dagu_bm_state_t *st, const dagu_boot_guard_t *guard, uint32_t timeout_ms)
{
    if (!st) return;
    memset(st, 0, sizeof(*st));
    if (guard && dagu_bg_validate(guard) == 0) {
        st->guard = *guard;
    } else {
        dagu_bg_init(&st->guard);
    }

    /* Layout 4 even cards across 2560x1600 landscape canvas */
    const uint32_t cw = 540U, ch = 640U, gap = 56U;
    const uint32_t total_w = DAGU_BM_CARD_COUNT * cw + (DAGU_BM_CARD_COUNT - 1U) * gap;
    const uint32_t start_x = (DAGU_BM_LOGICAL_W - total_w) / 2U;
    const uint32_t card_y = 430U;
    for (uint32_t i = 0; i < DAGU_BM_CARD_COUNT; i++) {
        st->card_rects[i].x = start_x + i * (cw + gap);
        st->card_rects[i].y = card_y;
        st->card_rects[i].w = cw;
        st->card_rects[i].h = ch;
    }
    st->confirm_rect.x = (DAGU_BM_LOGICAL_W - 520U) / 2U;
    st->confirm_rect.y = 1170U;
    st->confirm_rect.w = 520U;
    st->confirm_rect.h = 110U;

    /* Respect one-shot override or Boot Guard rollback safety default */
    uint8_t once = dagu_bg_consume_next_once(&st->guard);
    if (once >= DAGU_BG_ONCE_MACOS && once <= DAGU_BG_ONCE_FASTBOOT) {
        st->selected = (uint32_t)(once - 1U);
    } else if (st->guard.rollback_triggered) {
        st->selected = 2U; /* Highlight Recovery after auto-rollback so user sees alert */
    } else {
        st->selected = 0U; /* Default: macOS 27.3 */
    }
    st->countdown_total = timeout_ms ? timeout_ms : DAGU_BM_DEFAULT_MS;
    st->countdown_ms = st->countdown_total;
    st->countdown_active = (timeout_ms > 0U) ? 1U : 0U;
    st->dirty = 1U;
}

static inline int
dagu_bm_rect_contains(const dagu_bm_rect_t *r, uint32_t x, uint32_t y)
{
    return (x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h) ? 1 : 0;
}

static inline dagu_bm_action_t
dagu_bm_action_for_index(uint32_t idx)
{
    if (idx == 0U) return DAGU_BM_ACTION_MACOS;
    if (idx == 1U) return DAGU_BM_ACTION_HYPEROS;
    if (idx == 2U) return DAGU_BM_ACTION_RECOVERY;
    return DAGU_BM_ACTION_FASTBOOT;
}

/* Process key, touch, or timer tick. Returns non-zero action when confirmed/auto-booted. */
static inline dagu_bm_action_t
dagu_bm_handle_input(dagu_bm_state_t *st, dagu_bm_input_kind_t kind, uint32_t p0, uint32_t p1)
{
    if (!st) return DAGU_BM_ACTION_NONE;
    if (st->chosen != DAGU_BM_ACTION_NONE) return st->chosen;

    if (kind == DAGU_BM_INPUT_PREV) {
        st->selected = (st->selected + DAGU_BM_CARD_COUNT - 1U) % DAGU_BM_CARD_COUNT;
        st->countdown_active = 0U;
        st->dirty = 1U;
    } else if (kind == DAGU_BM_INPUT_NEXT) {
        st->selected = (st->selected + 1U) % DAGU_BM_CARD_COUNT;
        st->countdown_active = 0U;
        st->dirty = 1U;
    } else if (kind == DAGU_BM_INPUT_CONFIRM) {
        st->countdown_active = 0U;
        st->chosen = dagu_bm_action_for_index(st->selected);
        st->dirty = 1U;
    } else if (kind == DAGU_BM_INPUT_TOUCH) {
        st->countdown_active = 0U;
        if (dagu_bm_rect_contains(&st->confirm_rect, p0, p1)) {
            st->chosen = dagu_bm_action_for_index(st->selected);
            st->dirty = 1U;
        } else {
            for (uint32_t i = 0; i < DAGU_BM_CARD_COUNT; i++) {
                if (dagu_bm_rect_contains(&st->card_rects[i], p0, p1)) {
                    if (st->selected == i) {
                        st->chosen = dagu_bm_action_for_index(i);
                    } else {
                        st->selected = i;
                    }
                    st->dirty = 1U;
                    break;
                }
            }
        }
    } else if (kind == DAGU_BM_INPUT_TICK_MS && st->countdown_active) {
        if (p0 >= st->countdown_ms) {
            st->countdown_ms = 0U;
            st->countdown_active = 0U;
            st->chosen = dagu_bm_action_for_index(st->selected);
        } else {
            st->countdown_ms -= p0;
        }
        st->dirty = 1U;
    }
    return st->chosen;
}

static inline void
dagu_bm_u32_to_str(uint32_t v, char *buf, size_t cap)
{
    char tmp[16];
    size_t n = 0;
    if (v == 0U) { tmp[n++] = '0'; }
    else { while (v > 0U && n < sizeof(tmp)) { tmp[n++] = (char)('0' + (v % 10U)); v /= 10U; } }
    size_t o = 0;
    while (n > 0U && o + 1U < cap) buf[o++] = tmp[--n];
    if (cap > 0U) buf[o] = '\0';
}

/* Render complete 2560x1600 graphical UEFI boot menu to framebuffer */
static inline void
dagu_bm_render(const dagu_bm_fb_t *fb, dagu_bm_state_t *st)
{
    if (!fb || !fb->pixels || !st) return;

    /* 1. Sleek vertical dark slate gradient background */
    for (uint32_t y = 0; y < DAGU_BM_LOGICAL_H; y++) {
        uint32_t row_col = dagu_bm_lerp_rgb(0x0B1120U, 0x162238U, y, DAGU_BM_LOGICAL_H);
        for (uint32_t x = 0; x < DAGU_BM_LOGICAL_W; x++) {
            dagu_bm_put_px(fb, x, y, row_col);
        }
    }

    /* 2. Top status bar */
    dagu_bm_fill_rect(fb, 0U, 0U, DAGU_BM_LOGICAL_W, 110U, 0x0F172AU);
    dagu_bm_fill_rect(fb, 0U, 108U, DAGU_BM_LOGICAL_W, 2U, 0x334155U);
    dagu_bm_draw_text(fb, 80U, 38U, 4U, 0xF8FAFCU, "XIAOMI PAD 5 PRO 12.4 (DAGU)");
    dagu_bm_draw_text(fb, 1150U, 44U, 3U, 0x94A3B8U, "SM8250-AC | 1600X2560 @ 120HZ");

    /* Slot & Boot Guard status pill */
    uint32_t pill_col = st->guard.rollback_triggered ? 0xD97706U :
                        (st->guard.last_boot_healthy ? 0x059669U : 0x0284C7U);
    dagu_bm_fill_rrect(fb, 2060U, 24U, 420U, 62U, 28U, pill_col);
    const char *pill_txt = st->guard.rollback_triggered
        ? (st->guard.active_slot == 0U ? "ROLLBACK -> SLOT A" : "ROLLBACK -> SLOT B")
        : (st->guard.last_boot_healthy
            ? (st->guard.active_slot == 0U ? "SLOT A : HEALTHY" : "SLOT B : HEALTHY")
            : (st->guard.active_slot == 0U ? "SLOT A : TRIAL"   : "SLOT B : TRIAL"));
    dagu_bm_draw_text_centered(fb, 2270U, 44U, 3U, 0xFFFFFFU, pill_txt);

    /* 3. Main headline + optional Boot Guard rollback alert banner */
    dagu_bm_draw_text_centered(fb, DAGU_BM_LOGICAL_W / 2U, 170U, 6U, 0xF8FAFCU, "DAGU MULTI-OS BOOT MANAGER");
    if (st->guard.rollback_triggered) {
        dagu_bm_fill_rrect(fb, 340U, 265U, 1880U, 88U, 18U, 0x78350FU);
        dagu_bm_stroke_rrect(fb, 340U, 265U, 1880U, 88U, 18U, 4U, 0xF59E0BU);
        dagu_bm_draw_text_centered(fb, DAGU_BM_LOGICAL_W / 2U, 298U, 3U, 0xFEF3C7U,
            "BOOT GUARD: PREVIOUS UPDATE FAILED - AUTO-ROLLED BACK TO HEALTHY SLOT");
    } else {
        dagu_bm_draw_text_centered(fb, DAGU_BM_LOGICAL_W / 2U, 275U, 3U, 0x94A3B8U,
            "SELECT OPERATING SYSTEM OR RECOVERY ENVIRONMENT");
    }

    /* 4. Four interactive rounded OS cards */
    static const char *const kTitles[4] = { "MACOS 27.3", "HYPEROS", "RECOVERY", "FASTBOOT" };
    static const char *const kSub1[4]   = { "MAC17,11 SW-PAC", "STOCK ANDROID", "TOUCH INSTALLER", "BOOTLOADER MODE" };
    static const char *const kSub2[4]   = { "ADRENO 650 METAL", "SAFE RETURN", "UPDATE & ROLLBACK", "USB DIAGNOSTICS" };
    static const uint32_t kAccents[4]   = { 0x38BDF8U, 0xFB923CU, 0x34D399U, 0xA78BFAU };

    for (uint32_t i = 0; i < DAGU_BM_CARD_COUNT; i++) {
        const dagu_bm_rect_t *r = &st->card_rects[i];
        int sel = (st->selected == i);
        uint32_t bg = sel ? 0x1E293BU : 0x131C2EU;
        uint32_t bd = sel ? kAccents[i] : 0x334155U;
        dagu_bm_fill_rrect(fb, r->x, r->y, r->w, r->h, 32U, bg);
        dagu_bm_stroke_rrect(fb, r->x, r->y, r->w, r->h, 32U, sel ? 8U : 3U, bd);

        uint32_t cx = r->x + r->w / 2U;
        dagu_bm_draw_icon(fb, i, cx, r->y + 200U, kAccents[i]);
        dagu_bm_draw_text_centered(fb, cx, r->y + 370U, 5U, 0xF8FAFCU, kTitles[i]);
        dagu_bm_draw_text_centered(fb, cx, r->y + 460U, 3U, kAccents[i], kSub1[i]);
        dagu_bm_draw_text_centered(fb, cx, r->y + 515U, 3U, 0x94A3B8U, kSub2[i]);

        if (sel) {
            dagu_bm_fill_rrect(fb, cx - 120U, r->y + r->h - 68U, 240U, 42U, 20U, kAccents[i]);
            dagu_bm_draw_text_centered(fb, cx, r->y + r->h - 57U, 3U, 0x0B1120U, "SELECTED");
        }
    }

    /* 5. Primary touch Confirm button */
    uint32_t btn_col = kAccents[st->selected % 4U];
    dagu_bm_fill_rrect(fb, st->confirm_rect.x, st->confirm_rect.y,
                       st->confirm_rect.w, st->confirm_rect.h, 28U, btn_col);
    dagu_bm_draw_text_centered(fb, DAGU_BM_LOGICAL_W / 2U, st->confirm_rect.y + 40U, 4U, 0x0B1120U, "BOOT SELECTED");

    /* 6. Auto-boot countdown progress bar & footer instructions */
    const uint32_t bar_x = 480U, bar_y = 1350U, bar_w = 1600U, bar_h = 22U;
    dagu_bm_fill_rrect(fb, bar_x, bar_y, bar_w, bar_h, 11U, 0x1E293BU);
    if (st->countdown_active && st->countdown_total > 0U) {
        uint32_t fill_w = (uint32_t)(((uint64_t)bar_w * (uint64_t)st->countdown_ms) / (uint64_t)st->countdown_total);
        if (fill_w > 0U) dagu_bm_fill_rrect(fb, bar_x, bar_y, fill_w, bar_h, 11U, btn_col);
        char sec_str[8];
        dagu_bm_u32_to_str((st->countdown_ms + 999U) / 1000U, sec_str, sizeof(sec_str));
        char msg[64] = "AUTO-BOOT IN ";
        size_t mlen = strlen(msg);
        size_t slen = strlen(sec_str);
        if (mlen + slen + 2U < sizeof(msg)) {
            memcpy(msg + mlen, sec_str, slen);
            msg[mlen + slen] = 'S';
            msg[mlen + slen + 1U] = '\0';
        }
        dagu_bm_draw_text_centered(fb, DAGU_BM_LOGICAL_W / 2U, 1405U, 3U, 0xCBD5E1U, msg);
    } else {
        dagu_bm_draw_text_centered(fb, DAGU_BM_LOGICAL_W / 2U, 1405U, 3U, 0x94A3B8U,
            "AUTO-BOOT PAUSED - TAP CARD OR PRESS POWER TO LAUNCH");
    }

    dagu_bm_draw_text_centered(fb, DAGU_BM_LOGICAL_W / 2U, 1500U, 3U, 0x64748BU,
        "VOL+ / VOL- : MOVE   |   POWER : BOOT   |   TOUCH : TAP CARD");
    st->dirty = 0U;
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_BOOT_MENU_H */
