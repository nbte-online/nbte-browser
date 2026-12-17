/* test_core.c - host tests for br_core.c: frame header, XBGR -> RGBA, pointer, controller command mapping.
 * Prints "ok N" and exits 0 when every check passes (run by tests/test_browser.py).
 */
#include <stdio.h>
#include <string.h>
#include "br_core.h"

static int g_fail, g_count;

#define CHECK(cond) do { g_count++; if (!(cond)) { g_fail++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); } } \
    while (0)

static void put32(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

static void make_hdr(unsigned char *b, unsigned w, unsigned h, unsigned stride, unsigned seq)
{
    memcpy(b, "NSFB", 4);
    put32(b + 4, w);
    put32(b + 8, h);
    put32(b + 12, stride);
    put32(b + 16, seq);
    put32(b + 20, 0);
    put32(b + 24, 0);
    put32(b + 28, h);
}

static void test_header(void)
{
    unsigned char b[BR_HDR_SIZE];
    struct br_hdr h;
    make_hdr(b, 800, 480, 3200, 7);
    CHECK(br_hdr_parse(b, sizeof b, &h) == 0);
    CHECK(h.width == 800 && h.height == 480 && h.stride == 3200 && h.seq == 7);
    CHECK(br_hdr_parse(b, 16, &h) == -1);
    make_hdr(b, 800, 480, 100, 1);                       /* stride shorter than a row */
    CHECK(br_hdr_parse(b, sizeof b, &h) == -1);
    make_hdr(b, 0, 480, 3200, 1);
    CHECK(br_hdr_parse(b, sizeof b, &h) == -1);
    make_hdr(b, 800, 480, 3200, 1);
    b[0] = 'X';
    CHECK(br_hdr_parse(b, sizeof b, &h) == -1);
}

static void test_blit(void)
{
    unsigned char src[2 * 12];                           /* 2 rows of 3 pixels, stride 12 */
    unsigned char dst[4 * 4 * 2];                        /* 4 x 2 canvas: wider than the frame */
    struct br_hdr h = {3, 2, 12, 1, 0, 0, 2};
    int i;
    for (i = 0; i < (int)sizeof src; i++)
        src[i] = (unsigned char)(i + 1);
    memset(dst, 0x55, sizeof dst);
    br_blit(src, &h, dst, 4, 2, 16);
    CHECK(dst[0] == 1 && dst[1] == 2 && dst[2] == 3 && dst[3] == 255);      /* R, G, B kept, X -> opaque */
    CHECK(dst[16 + 8] == 21 && dst[16 + 11] == 255);                       /* row 1, pixel 2 */
    CHECK(dst[12] == 0 && dst[13] == 0 && dst[14] == 0 && dst[15] == 255); /* padding is black */
}

static void test_pointer_draw(void)
{
    unsigned char c[20 * 20 * 4];
    memset(c, 0x80, sizeof c);
    br_draw_pointer(c, 20, 20, 80, 2, 3);
    CHECK(c[(3 * 20 + 2) * 4] == 0);                      /* the tip is black outline */
    CHECK(c[(5 * 20 + 3) * 4] == 255);                    /* inside is white */
    CHECK(c[(0 * 20 + 0) * 4] == 0x80);                   /* outside untouched */
    br_draw_pointer(c, 20, 20, 80, 18, 18);               /* clipped at the edge: no overrun */
    CHECK(1);
}

static void test_commands(void)
{
    struct br_pointer p;
    char out[256];
    br_pointer_init(&p, 900, 380);
    CHECK(p.x == 450 && p.y == 190);
    CHECK(br_command(&p, "dy 1", out, sizeof out) > 0);
    CHECK(p.y == 190 + p.step_y && !strncmp(out, "move 450 ", 9));
    CHECK(br_command(&p, "dx -2", out, sizeof out) > 0 && p.x == 450 - 2 * p.step_x);
    CHECK(br_command(&p, "click", out, sizeof out) > 0 && strstr(out, "click\n") != 0);
    p.y = 380 - 1 - p.edge;                               /* at the bottom band: the page scrolls instead */
    CHECK(br_command(&p, "dy 3", out, sizeof out) > 0 && !strcmp(out, "wheel 3\n") && p.y == 380 - 1 - p.edge);
    CHECK(br_command(&p, "dy -1", out, sizeof out) > 0 && !strncmp(out, "move", 4));
    p.y = p.edge;
    CHECK(br_command(&p, "dy -40", out, sizeof out) > 0 && !strcmp(out, "wheel -20\n"));
    CHECK(br_command(&p, "dy 100", out, sizeof out) > 0 && p.y <= 380 - 1 - p.edge);
    CHECK(br_command(&p, "back", out, sizeof out) > 0 && !strncmp(out, "move 12 15\nclick\nmove ", 22));
    CHECK(br_command(&p, "home", out, sizeof out) == 0);  /* no home button in the engine: the daemon restarts it */
    CHECK(br_command(&p, "quit", out, sizeof out) == -1);
    CHECK(br_command(&p, "nonsense", out, sizeof out) == 0 && out[0] == 0);
    CHECK(br_command(&p, "dy x", out, sizeof out) == 0);
    CHECK(br_command(&p, "click", out, 8) == 0 && out[0] == 0);   /* does not fit: nothing half-written */
}

static void test_ints(void)
{
    char b[12];
    int v = 0;
    CHECK(br_fmt_int(b, sizeof b, -305) == 4 && !strcmp(b, "-305"));
    CHECK(br_fmt_int(b, sizeof b, 0) == 1 && !strcmp(b, "0"));
    CHECK(br_fmt_int(b, 3, 12345) == -1);
    CHECK(br_parse_int(" 42", &v) == 0 && v == 42);
    CHECK(br_parse_int("-7\n", &v) == 0 && v == -7);
    CHECK(br_parse_int("abc", &v) == -1);
}

static void test_speller(void)
{
    /* "bmw.de" and "ü€" (UTF-16BE after a 2-byte head and the unit count) */
    static const unsigned char ascii[] = {0, 0, 0, 6, 0, 'b', 0, 'm', 0, 'w', 0, '.', 0, 'd', 0, 'e'};
    static const unsigned char wide[] = {0, 0, 0, 2, 0x00, 0xFC, 0x20, 0xAC};
    static const unsigned char cut[] = {0, 0, 0, 3, 0, 'a'};
    char out[16];
    CHECK(br_speller_text(ascii, sizeof ascii, out, sizeof out) == 6 && !strcmp(out, "bmw.de"));
    CHECK(br_speller_text(wide, sizeof wide, out, sizeof out) == 5 && !strcmp(out, "\xC3\xBC\xE2\x82\xAC"));
    CHECK(br_speller_text(cut, sizeof cut, out, sizeof out) == -1);
    CHECK(br_speller_text(ascii, sizeof ascii, out, 4) == -1);
}

/* The touch pad as a track pad: raw states 1 and 2 touch, 0 and 3 do not (default mask). */
static void test_trackpad(void)
{
    struct br_trackpad t;
    char out[128];
    br_trackpad_init(&t, 1440, 540);
    CHECK(t.cx == 720 && t.cy == 270);
    /* a finger lands: the cursor shows where it was, no jump */
    CHECK(br_trackpad_line(&t, "1 1000 1000 5 1 0 0 0 0", 0, out, sizeof out) > 0);
    CHECK(!strcmp(out, "cursor 720 270\n"));
    /* it moves 512 units right: 1440 * 3 / 2 * 512 / 4096 = 270 pixels */
    br_trackpad_line(&t, "1 1512 1000 5 2 0 0 0 0", 40, out, sizeof out);
    CHECK(!strcmp(out, "cursor 990 270\n"));
    /* back left: 1512 units = 797 pixels */
    br_trackpad_line(&t, "1 756 1000 5 2 0 0 0 0", 60, out, sizeof out);
    br_trackpad_line(&t, "1 0 1000 5 2 0 0 0 0", 80, out, sizeof out);
    CHECK(!strcmp(out, "cursor 194 270\n"));
    /* lifted after a long move: no tap */
    CHECK(br_trackpad_line(&t, "0 0 1000 0 0 0 0 0 0", 120, out, sizeof out) == 0);
    /* a short touch without movement: a tap at the cursor */
    br_trackpad_line(&t, "1 3000 3000 5 1 0 0 0 0", 1000, out, sizeof out);
    CHECK(out[0] == 0);                                  /* the cursor is already shown */
    br_trackpad_line(&t, "1 3010 3005 5 2 0 0 0 0", 1050, out, sizeof out);
    CHECK(br_trackpad_line(&t, "0 0 0 0 3 0 0 0 0", 1100, out, sizeof out) > 0);
    CHECK(!strcmp(out, "tap 199 272\n"));             /* the small slip moved it a little */
    /* a long touch without movement: no tap */
    br_trackpad_line(&t, "1 3000 3000 5 1 0 0 0 0", 2000, out, sizeof out);
    CHECK(br_trackpad_line(&t, "0 0 0 0 0 0 0 0 0", 2500, out, sizeof out) == 0);
    /* two fingers move up: the page scrolls down (follows the fingers), the cursor stays */
    br_trackpad_line(&t, "2 2000 2000 5 1 2400 2000 5 1", 3000, out, sizeof out);
    CHECK(out[0] == 0);
    br_trackpad_line(&t, "2 2000 1488 5 2 2400 1488 5 2", 3040, out, sizeof out);
    CHECK(!strcmp(out, "scroll 0 270\n"));
    CHECK(t.cx == 199 && t.cy == 272);
    br_trackpad_line(&t, "0 0 0 0 0 0 0 0 0", 3100, out, sizeof out);
    /* a whole pad width to the left: the cursor stops at the edge */
    br_trackpad_line(&t, "1 4095 100 5 1 0 0 0 0", 4000, out, sizeof out);
    br_trackpad_line(&t, "1 3000 100 5 2 0 0 0 0", 4020, out, sizeof out);
    br_trackpad_line(&t, "1 2000 100 5 2 0 0 0 0", 4030, out, sizeof out);
    br_trackpad_line(&t, "1 1000 100 5 2 0 0 0 0", 4040, out, sizeof out);
    br_trackpad_line(&t, "1 0 100 5 2 0 0 0 0", 4050, out, sizeof out);
    CHECK(!strcmp(out, "cursor 0 272\n"));
    /* the lift was lost: a far landing is a new touch, the cursor does not jump */
    br_trackpad_line(&t, "1 3000 3000 5 2 0 0 0 0", 5000, out, sizeof out);
    CHECK(out[0] == 0);
    CHECK(t.cx == 0 && t.cy == 272);
    /* malformed lines */
    CHECK(br_trackpad_line(&t, "1 2 3", 3100, out, sizeof out) == -1);
    CHECK(br_trackpad_line(&t, "1 -2 3 4 5 6 7 8 9", 3100, out, sizeof out) == -1);
}

/* The screen over a page window at 880,80 560x450: tap, drag scroll, touches outside the window. */
static void test_touch(void)
{
    struct br_touch t = {0};
    int view[4] = {880, 80, 560, 450};
    char out[128];
    CHECK(br_touch_line(&t, 1, 1000, 100, view, out, sizeof out) > 0 && !strcmp(out, "cursor 120 20\n"));
    CHECK(br_touch_line(&t, 2, 1005, 103, view, out, sizeof out) == 0);       /* a slip is no drag */
    CHECK(br_touch_line(&t, 3, 1005, 103, view, out, sizeof out) > 0 && !strcmp(out, "tap 120 20\n"));
    br_touch_line(&t, 1, 1000, 400, view, out, sizeof out);
    CHECK(br_touch_line(&t, 2, 1000, 300, view, out, sizeof out) > 0 && !strcmp(out, "scroll 0 100\n"));
    CHECK(br_touch_line(&t, 2, 1000, 250, view, out, sizeof out) > 0 && !strcmp(out, "scroll 0 50\n"));
    CHECK(br_touch_line(&t, 3, 1000, 250, view, out, sizeof out) == 0);       /* no tap after a drag */
    CHECK(br_touch_line(&t, 1, 100, 100, view, out, sizeof out) == 0);        /* outside: the HMI's */
    CHECK(br_touch_line(&t, 2, 1000, 100, view, out, sizeof out) == 0);
    CHECK(br_touch_line(&t, 3, 1000, 100, view, out, sizeof out) == 0);
}

int main(void)
{
    test_touch();
    test_header();
    test_blit();
    test_pointer_draw();
    test_commands();
    test_ints();
    test_speller();
    test_trackpad();
    if (g_fail) {
        printf("%d of %d checks failed\n", g_fail, g_count);
        return 1;
    }
    printf("ok %d\n", g_count);
    return 0;
}
