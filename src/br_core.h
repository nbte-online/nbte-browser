/* br_core.h - Browser bridge logic shared by the QNX daemon (browser.c), the HMI plugin and the host tests.
 *
 * The engine (NetSurf today, a stronger engine later) talks to us through two files, the "shm surface" contract:
 *   frame file  32-byte header {"NSFB", width, height, stride, seq, format, dirty_y0, dirty_y1} (little-endian
 *               uint32) followed by XBGR8888 pixels (bytes R, G, B, X per pixel); seq grows on every update.
 *   input file  text lines appended by us: "move X Y", "click", "wheel N", "key N", "quit".
 * Any engine that writes that frame and reads that input plugs in unchanged.
 *
 * The plugin talks to the daemon with command lines appended to a file in the state dir:
 *   "dy N" / "dx N" (controller steps), "click", "back", "home", "reload", "quit".
 * No libc calls here, so the same code builds freestanding for QNX and with a host cc.
 */
#ifndef BR_CORE_H
#define BR_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BR_HDR_SIZE 32
#define BR_MAX_DIM  4096

struct br_hdr {
    uint32_t width, height, stride, seq, format, dirty_y0, dirty_y1;
};

/* Parse a frame header. Returns 0 when it is a usable frame, -1 otherwise. */
int br_hdr_parse(const uint8_t *buf, size_t n, struct br_hdr *h);

/* Convert the engine's XBGR8888 rows into an RGBA canvas (opaque), cropping or padding with black to dw x dh. */
void br_blit(const uint8_t *src, const struct br_hdr *h, uint8_t *dst, int dw, int dh, int dst_stride);

/* Draw a small arrow pointer with its tip at (x, y) onto an RGBA canvas. */
void br_draw_pointer(uint8_t *dst, int dw, int dh, int dst_stride, int x, int y);

/* Pointer state the daemon keeps for the engine. */
struct br_pointer {
    int x, y;           /* pointer position in engine pixels */
    int w, h;           /* engine frame size */
    int step_x, step_y; /* pixels per controller step */
    int edge;           /* rows kept free at the top / bottom before the page scrolls instead */
    int back_x, back_y; /* where the engine's own "back" button is (NetSurf toolbar) */
    int home_x, home_y; /* the engine's "home" button */
    int reload_x, reload_y;
};

void br_pointer_init(struct br_pointer *p, int w, int h);

/* Turn one plugin command line into engine input lines (appended to out, NUL-terminated).
 * Returns the number of bytes written, 0 when the command is unknown or empty, -1 for "quit". */
int br_command(struct br_pointer *p, const char *cmd, char *out, size_t cap);

/* The controller's touch pad as a laptop track pad (plugin line "pad lead x y level state x y level state", raw
 * values of nbte_touchpad.hpp: x, y 0..4095 per finger). One finger moves the cursor by its own movement, a short
 * touch without movement is a tap at the cursor, two fingers scroll the page. Which raw states mean "touching" is
 * not confirmed on a car: `touch_states` is a bit mask of them (default states 1 and 2). */
struct br_trackpad {
    int w, h;               /* window pixels the cursor stays in */
    int cx, cy;             /* cursor */
    int touch_states;       /* bit n set: raw state n means the finger touches */
    int gain;               /* cursor pixels per 4096 pad units */
    int fingers;            /* fingers touching in the last status: 0, 1, 2 */
    int fx, fy;             /* first finger in the last status */
    int sx, sy;             /* first finger where the touch began */
    int travel;             /* farthest distance from there, in pad units (a tap stays below TAP_TRAVEL) */
    long down_ms;           /* when the touch began */
    int shown;              /* the cursor was sent to the engine */
};
void br_trackpad_init(struct br_trackpad *t, int w, int h);
/* One "pad ..." line (without "pad ") at time now_ms into engine lines ("cursor X Y", "tap X Y", "scroll DX DY").
 * Returns the bytes written to out (NUL-terminated), 0 for none, -1 for a malformed line. */
int br_trackpad_line(struct br_trackpad *t, const char *args, long now_ms, char *out, size_t cap);

/* The screen itself (nbte_touch events, display pixels) over the page window view = X Y W H: a finger that lands on
 * the page and lifts without dragging is a tap there, a drag scrolls the page with the finger. Touches that land
 * outside the window are not the page's (the HMI keeps them). */
struct br_touch {
    int down;               /* a finger landed on the page and is still down */
    int sx, sy;             /* where it landed, window pixels */
    int lx, ly;             /* where it was last */
    int dragging;           /* it moved more than BR_TOUCH_SLOP: no tap at the lift */
};
#define BR_TOUCH_SLOP 16
/* One event (state 1 down, 2 move, 3 up) into engine lines ("cursor X Y", "tap X Y", "scroll DX DY").
 * Returns the bytes written to out (NUL-terminated), 0 for none, -1 when out is too small. */
int br_touch_line(struct br_touch *t, int state, int x, int y, const int view[4], char *out, size_t cap);

/* Small helpers (no libc): decimal formatting and parsing. */
int br_fmt_int(char *out, size_t cap, int v);
int br_parse_int(const char *s, int *v);

/* The HMI speller's result parcel (uint16 ?, uint16 units, UTF-16BE) as UTF-8: its length, -1 if malformed. */
int br_speller_text(const unsigned char *p, unsigned n, char *out, int cap);

#ifdef __cplusplus
}
#endif

#endif
