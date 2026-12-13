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

/* Small helpers (no libc): decimal formatting and parsing. */
int br_fmt_int(char *out, size_t cap, int v);
int br_parse_int(const char *s, int *v);

/* The HMI speller's result parcel (uint16 ?, uint16 units, UTF-16BE) as UTF-8: its length, -1 if malformed. */
int br_speller_text(const unsigned char *p, unsigned n, char *out, int cap);

#ifdef __cplusplus
}
#endif

#endif
