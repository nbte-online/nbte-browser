/* br_core.c - Browser bridge logic: frame header parsing, XBGR -> RGBA conversion, the pointer drawn over the
 * page, and the mapping from controller commands to engine input lines. See br_core.h for the file contracts.
 */
#include "br_core.h"

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int br_hdr_parse(const uint8_t *buf, size_t n, struct br_hdr *h)
{
    if (n < BR_HDR_SIZE || buf[0] != 'N' || buf[1] != 'S' || buf[2] != 'F' || buf[3] != 'B')
        return -1;
    h->width = rd32(buf + 4);
    h->height = rd32(buf + 8);
    h->stride = rd32(buf + 12);
    h->seq = rd32(buf + 16);
    h->format = rd32(buf + 20);
    h->dirty_y0 = rd32(buf + 24);
    h->dirty_y1 = rd32(buf + 28);
    if (h->width == 0 || h->height == 0 || h->width > BR_MAX_DIM || h->height > BR_MAX_DIM)
        return -1;
    if (h->stride < h->width * 4 || h->stride > BR_MAX_DIM * 4)
        return -1;
    return 0;
}

void br_blit(const uint8_t *src, const struct br_hdr *h, uint8_t *dst, int dw, int dh, int dst_stride)
{
    int y, x;
    int cw = (int)h->width < dw ? (int)h->width : dw;
    int ch = (int)h->height < dh ? (int)h->height : dh;
    for (y = 0; y < dh; y++) {
        uint8_t *d = dst + (size_t)y * (size_t)dst_stride;
        const uint8_t *s = src + (size_t)y * h->stride;
        for (x = 0; x < dw; x++, d += 4) {
            if (y < ch && x < cw) {
                d[0] = s[4 * x];
                d[1] = s[4 * x + 1];
                d[2] = s[4 * x + 2];
            } else {
                d[0] = d[1] = d[2] = 0;
            }
            d[3] = 255;
        }
    }
}

/* 12 x 19 arrow: '#' outline (black), '.' fill (white). */
static const char *const k_arrow[] = {
    "#", "##", "#.#", "#..#", "#...#", "#....#", "#.....#", "#......#", "#.......#", "#........#",
    "#.........#", "#......#####", "#...#..#", "#..##..#", "#.#  #..#", "##   #..#", "#     #..#",
    "      #..#", "       ##",
};

void br_draw_pointer(uint8_t *dst, int dw, int dh, int dst_stride, int x, int y)
{
    unsigned row;
    int col;
    for (row = 0; row < sizeof k_arrow / sizeof k_arrow[0]; row++) {
        const char *line = k_arrow[row];
        int py = y + (int)row;
        if (py < 0 || py >= dh)
            continue;
        for (col = 0; line[col]; col++) {
            int px = x + col;
            uint8_t v;
            uint8_t *d;
            if (px < 0 || px >= dw || line[col] == ' ')
                continue;
            v = line[col] == '#' ? 0 : 255;
            d = dst + (size_t)py * (size_t)dst_stride + (size_t)px * 4;
            d[0] = d[1] = d[2] = v;
            d[3] = 255;
        }
    }
}

void br_pointer_init(struct br_pointer *p, int w, int h)
{
    p->w = w;
    p->h = h;
    p->x = w / 2;
    p->y = h / 2;
    p->step_x = w / 24 > 8 ? w / 24 : 8;
    p->step_y = h / 16 > 8 ? h / 16 : 8;
    p->edge = 40;
    /* NetSurf framebuffer toolbar (layout "blfsrutc", 30 px high): back, local history, forward, stop, reload,
     * url, throbber. Positions are the button centres for the default layout. */
    p->back_x = 12;
    p->back_y = 15;
    p->home_x = -1;
    p->home_y = -1;
    p->reload_x = 117;
    p->reload_y = 15;
}

int br_fmt_int(char *out, size_t cap, int v)
{
    char tmp[12];
    int n = 0, i = 0;
    unsigned u = v < 0 ? 0u - (unsigned)v : (unsigned)v;
    do {
        tmp[n++] = (char)('0' + u % 10);
        u /= 10;
    } while (u && n < 11);
    if (v < 0)
        tmp[n++] = '-';
    if ((size_t)n + 1 > cap)
        return -1;
    while (n)
        out[i++] = tmp[--n];
    out[i] = 0;
    return i;
}

int br_parse_int(const char *s, int *v)
{
    int neg = 0, any = 0;
    long r = 0;
    while (*s == ' ')
        s++;
    if (*s == '-' || *s == '+')
        neg = *s++ == '-';
    while (*s >= '0' && *s <= '9') {
        r = r * 10 + (*s++ - '0');
        any = 1;
        if (r > 1000000)
            return -1;
    }
    if (!any)
        return -1;
    *v = neg ? (int)-r : (int)r;
    return 0;
}

/* Append text to out; returns -1 when it does not fit. */
static int put(char *out, size_t cap, size_t *len, const char *s)
{
    while (*s) {
        if (*len + 1 >= cap)
            return -1;
        out[(*len)++] = *s++;
    }
    out[*len] = 0;
    return 0;
}

static int put_int(char *out, size_t cap, size_t *len, int v)
{
    char num[12];
    br_fmt_int(num, sizeof num, v);
    return put(out, cap, len, num);
}

static int put_move(char *out, size_t cap, size_t *len, int x, int y)
{
    if (put(out, cap, len, "move ") || put_int(out, cap, len, x) || put(out, cap, len, " ") ||
        put_int(out, cap, len, y) || put(out, cap, len, "\n"))
        return -1;
    return 0;
}

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* Vertical steps move the pointer; inside the edge band they scroll the page and the pointer stays. */
static int cmd_dy(struct br_pointer *p, int n, char *out, size_t cap, size_t *len)
{
    int top = p->edge, bottom = p->h - 1 - p->edge;
    int y = p->y + n * p->step_y;
    int wheel = 0;
    if (n > 0 && p->y >= bottom)
        wheel = n;
    else if (n < 0 && p->y <= top)
        wheel = n;
    if (wheel) {
        wheel = clampi(wheel, -20, 20);
        if (put(out, cap, len, "wheel ") || put_int(out, cap, len, wheel) || put(out, cap, len, "\n"))
            return -1;
        return 0;
    }
    p->y = clampi(y, n > 0 ? 0 : top, n > 0 ? bottom : p->h - 1);
    return put_move(out, cap, len, p->x, p->y);
}

static int click_at(struct br_pointer *p, int x, int y, char *out, size_t cap, size_t *len)
{
    if (x < 0 || y < 0)
        return 0;
    if (put_move(out, cap, len, x, y) || put(out, cap, len, "click\n") || put_move(out, cap, len, p->x, p->y))
        return -1;
    return 0;
}

static int starts(const char *s, const char *word)
{
    while (*word)
        if (*s++ != *word++)
            return 0;
    return *s == 0 || *s == ' ' || *s == '\n' || *s == '\r';
}

int br_command(struct br_pointer *p, const char *cmd, char *out, size_t cap)
{
    size_t len = 0;
    int n = 0, r = 0;
    if (cap)
        out[0] = 0;
    if (starts(cmd, "quit"))
        return -1;
    if (starts(cmd, "dy") && br_parse_int(cmd + 2, &n) == 0 && n) {
        r = cmd_dy(p, clampi(n, -50, 50), out, cap, &len);
    } else if (starts(cmd, "dx") && br_parse_int(cmd + 2, &n) == 0 && n) {
        p->x = clampi(p->x + clampi(n, -50, 50) * p->step_x, 0, p->w - 1);
        r = put_move(out, cap, &len, p->x, p->y);
    } else if (starts(cmd, "click")) {
        r = put_move(out, cap, &len, p->x, p->y);
        if (!r)
            r = put(out, cap, &len, "click\n");
    } else if (starts(cmd, "back")) {
        r = click_at(p, p->back_x, p->back_y, out, cap, &len);
    } else if (starts(cmd, "reload")) {
        r = click_at(p, p->reload_x, p->reload_y, out, cap, &len);
    } else if (starts(cmd, "home")) {
        r = click_at(p, p->home_x, p->home_y, out, cap, &len);
    }
    if (r) {
        if (cap)
            out[0] = 0;
        return 0;
    }
    return (int)len;
}

/* Same decoding as NetLink's speller (nl_setup.c). */
#define TAP_MS     300          /* a touch shorter than this ... */
#define TAP_TRAVEL 80           /* ... that moved less than this many pad units is a tap */
#define JUMP       1500         /* pad units between two statuses no finger moves: a touch whose lift was lost */

void br_trackpad_init(struct br_trackpad *t, int w, int h)
{
    t->w = w;
    t->h = h;
    t->cx = w / 2;
    t->cy = h / 2;
    t->touch_states = (1 << 1) | (1 << 2);
    t->gain = w * 3 / 2;
    t->fingers = 0;
    t->fx = t->fy = t->sx = t->sy = t->travel = 0;
    t->down_ms = 0;
    t->shown = 0;
}

/* The next integer of a space separated list; s moves past it. */
static int next_int(const char **s, int *v)
{
    const char *p = *s;
    while (*p == ' ')
        p++;
    if (br_parse_int(p, v))
        return -1;
    if (*p == '-' || *p == '+')
        p++;
    while (*p >= '0' && *p <= '9')
        p++;
    *s = p;
    return 0;
}

static int abs_i(int v) { return v < 0 ? -v : v; }

static int put_pair(char *out, size_t cap, size_t *len, const char *word, int a, int b)
{
    return put(out, cap, len, word) || put_int(out, cap, len, a) || put(out, cap, len, " ") ||
           put_int(out, cap, len, b) || put(out, cap, len, "\n");
}

/* Finger movement while touching: one finger moves the cursor, two scroll (the page follows the fingers). */
static int trackpad_move(struct br_trackpad *t, int fingers, int x, int y, char *out, size_t cap, size_t *len)
{
    int dx = x - t->fx, dy = y - t->fy;
    int px = dx * t->gain / 4096, py = dy * t->gain / 4096;
    if (!px && !py)
        return 0;
    t->fx = x;
    t->fy = y;
    if (fingers == 2)
        return put_pair(out, cap, len, "scroll ", -px, -py);
    t->cx = clampi(t->cx + px, 0, t->w - 1);
    t->cy = clampi(t->cy + py, 0, t->h - 1);
    t->shown = 1;
    return put_pair(out, cap, len, "cursor ", t->cx, t->cy);
}

int br_trackpad_line(struct br_trackpad *t, const char *args, long now_ms, char *out, size_t cap)
{
    int v[9], i, fingers;
    size_t len = 0;
    out[0] = 0;
    for (i = 0; i < 9; i++)
        if (next_int(&args, &v[i]) || v[i] < 0)
            return -1;
    fingers = ((t->touch_states >> (v[4] & 31)) & 1) + ((t->touch_states >> (v[8] & 31)) & 1);
    if (fingers && t->fingers && abs_i(v[1] - t->fx) + abs_i(v[2] - t->fy) > JUMP)
        t->fingers = 0;                                 /* the lift was lost: this is a new touch, not a long move */
    if (fingers && !t->fingers) {                       /* a new touch: no jump from where the last one ended */
        t->fx = t->sx = v[1];
        t->fy = t->sy = v[2];
        t->travel = 0;
        t->down_ms = now_ms;
        if (!t->shown && put_pair(out, cap, &len, "cursor ", t->cx, t->cy) == 0)
            t->shown = 1;
    } else if (fingers) {
        if (abs_i(v[1] - t->sx) + abs_i(v[2] - t->sy) > t->travel)
            t->travel = abs_i(v[1] - t->sx) + abs_i(v[2] - t->sy);
        if (fingers != t->fingers) {                    /* second finger on or off: restart from here */
            t->fx = v[1];
            t->fy = v[2];
        } else if (trackpad_move(t, fingers, v[1], v[2], out, cap, &len)) {
            return -1;
        }
    } else if (t->fingers && now_ms - t->down_ms < TAP_MS && t->travel < TAP_TRAVEL) {
        if (put_pair(out, cap, &len, "tap ", t->cx, t->cy))
            return -1;
    }
    t->fingers = fingers;
    return (int)len;
}

int br_touch_line(struct br_touch *t, int state, int x, int y, const int view[4], char *out, size_t cap)
{
    size_t len = 0;
    int wx = clampi(x - view[0], 0, view[2] - 1), wy = clampi(y - view[1], 0, view[3] - 1);
    int inside = x >= view[0] && y >= view[1] && x < view[0] + view[2] && y < view[1] + view[3];
    out[0] = 0;
    if (state == 1) {
        t->down = inside;
        t->dragging = 0;
        t->sx = t->lx = wx;
        t->sy = t->ly = wy;
        return inside && put_pair(out, cap, &len, "cursor ", wx, wy) ? -1 : (int)len;
    }
    if (!t->down)
        return 0;
    if (state == 2) {
        if (!t->dragging && abs_i(wx - t->sx) + abs_i(wy - t->sy) <= BR_TOUCH_SLOP)
            return 0;
        t->dragging = 1;
        if (wx != t->lx || wy != t->ly) {
            if (put_pair(out, cap, &len, "scroll ", t->lx - wx, t->ly - wy))
                return -1;
            t->lx = wx;
            t->ly = wy;
        }
        return (int)len;
    }
    t->down = 0;
    if (!t->dragging && put_pair(out, cap, &len, "tap ", t->sx, t->sy))
        return -1;
    return (int)len;
}

int br_speller_text(const unsigned char *p, unsigned n, char *out, int cap) {
    if (!p || n < 4 || cap < 1) return -1;
    unsigned units = (unsigned)p[2] << 8 | p[3];
    if (n != 4 + 2 * units) return -1;
    int len = 0;
    for (unsigned i = 0; i < units; i++) {
        unsigned long cp = (unsigned)p[4 + 2 * i] << 8 | p[5 + 2 * i];
        if (cp >= 0xD800 && cp < 0xDC00) {                         /* high surrogate: needs the low one next */
            if (i + 1 >= units) return -1;
            unsigned lo = (unsigned)p[6 + 2 * i] << 8 | p[7 + 2 * i];
            if (lo < 0xDC00 || lo >= 0xE000) return -1;
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            i++;
        } else if (cp >= 0xDC00 && cp < 0xE000) {
            return -1;
        }
        unsigned char b[4];
        int k;
        if (cp < 0x80) { b[0] = (unsigned char)cp; k = 1; }
        else if (cp < 0x800) { b[0] = (unsigned char)(0xC0 | cp >> 6); b[1] = (unsigned char)(0x80 | (cp & 0x3F)); k = 2; }
        else if (cp < 0x10000) {
            b[0] = (unsigned char)(0xE0 | cp >> 12); b[1] = (unsigned char)(0x80 | (cp >> 6 & 0x3F));
            b[2] = (unsigned char)(0x80 | (cp & 0x3F)); k = 3;
        } else {
            b[0] = (unsigned char)(0xF0 | cp >> 18); b[1] = (unsigned char)(0x80 | (cp >> 12 & 0x3F));
            b[2] = (unsigned char)(0x80 | (cp >> 6 & 0x3F)); b[3] = (unsigned char)(0x80 | (cp & 0x3F)); k = 4;
        }
        if (len + k >= cap) return -1;
        for (int j = 0; j < k; j++) out[len++] = (char)b[j];
    }
    out[len] = 0;
    return len;
}
