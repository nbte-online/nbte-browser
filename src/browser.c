/* browser.c - Browser bridge daemon (QNX): runs the web engine and carries its picture and input to the HMI plugin.
 *
 *   browser-qnx serve [--dir PLUGIN_DIR]   run in the foreground (the HMI plugin spawns it detached)
 *   browser-qnx stop                       end a running daemon (and with it the engine)
 *
 * The engine is any program that speaks the shm surface contract in br_core.h (NetSurf's framebuffer front end
 * with "-f shm" today). It is not part of this app: the engine folder (default /var/opt/browser-ns) holds it and an
 * engine.conf with "exe=<file name>" (a new file name for every rebuilt binary: QNX caches exe images) and
 * optionally "res=<resource dir>". /var/opt/browser/browser.conf may set engine_dir, url, width, height, pointer.
 *
 * State dir /dev/shmem/browser (RAM): browser.pid, browser.log, cmd (the plugin appends command lines),
 * nsfb.frame / nsfb.input (engine side), frame0.png / frame1.png and frame.txt ("seq index size", written after the
 * PNG it names, so the plugin never shows a half-written picture).
 */
#include "nbte_config.h"
#include "qnxmini.h"
#include "br_core.h"
#include "nbte_draw.h"
#include "nbte_touch.h"

#define STATE_DIR "/dev/shmem/browser"
#define SIG_TERM 15
#define POLL_US 100000

struct cfg {
    char engine_dir[160], exe[96], res[200], url[400], fontdir[160], screen_lib[200];
    int width, height, pointer;
    int screen;                    /* kind=screen: the engine draws its own QNX Screen window (wkscreen), no frames */
    int view[4];                   /* view=X Y W H: that window on the display */
};

#define ENGINE_CMD "/dev/shmem/wkscreen/cmd"     /* a screen engine's command file (it reads and removes it) */
#define HIDDEN_STOP_S 120          /* a hidden screen engine ends after this: the page stays for a short trip away */

static struct cfg g_cfg;
static const char *g_plugin_dir;                   /* for reading engine.conf again at Open */
static int g_child = -1, g_respawns, g_hidden;   /* g_hidden: the plugin screen is closed */
static time_t g_hidden_at;
static volatile int g_stop;
static struct br_trackpad g_pad;                 /* the controller's touch pad as a track pad (screen engine) */
static long g_ms;                                /* daemon clock: POLL_US steps, enough to tell a tap */
static struct br_touch g_touch;                  /* the screen over the page window (screen engine) */
static long g_touch_at;                          /* time() of the last touch on the page window, 0: none */
static int g_pad_logged;                         /* raw pad lines logged so far (calibration on a car) */
#define PAD_LOG_LINES 40

static void log_line(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    int n, fd;
    va_start(ap, fmt);
    n = vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if (n > (int)sizeof line - 2)
        n = (int)sizeof line - 2;
    line[n++] = '\n';
    fd = open(STATE_DIR "/browser.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) {
        write(fd, line, (size_t)n);
        close(fd);
    }
}

static int read_file(const char *path, char *buf, int cap)
{
    int fd = open(path, O_RDONLY), n;
    if (fd < 0)
        return -1;
    n = (int)read(fd, buf, (size_t)cap - 1);
    close(fd);
    if (n < 0)
        n = 0;
    buf[n] = 0;
    return n;
}

static int write_file(const char *path, const void *data, size_t n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    int ok;
    if (fd < 0)
        return -1;
    ok = write(fd, data, n) == (ssize_t)n;
    close(fd);
    return ok ? 0 : -1;
}

static void copy_value(char *dst, size_t cap, const char *v, size_t len)
{
    if (len >= cap)
        len = cap - 1;
    memcpy(dst, v, len);
    dst[len] = 0;
}

/* key=value lines; unknown keys are ignored. */
static void parse_conf(const char *text)
{
    while (*text) {
        const char *eol = strchr(text, '\n');
        const char *eq = strchr(text, '=');
        size_t len = eol ? (size_t)(eol - text) : strlen(text);
        if (eq && eq < text + len && text[0] != '#') {
            const char *v = eq + 1;
            size_t klen = (size_t)(eq - text), vlen = len - klen - 1;
            int n = 0;
            if (vlen && v[vlen - 1] == '\r')
                vlen--;
            if (klen == 10 && !strncmp(text, "engine_dir", 10))
                copy_value(g_cfg.engine_dir, sizeof g_cfg.engine_dir, v, vlen);
            else if (klen == 3 && !strncmp(text, "exe", 3)) copy_value(g_cfg.exe, sizeof g_cfg.exe, v, vlen);
            else if (klen == 3 && !strncmp(text, "res", 3)) copy_value(g_cfg.res, sizeof g_cfg.res, v, vlen);
            else if (klen == 3 && !strncmp(text, "url", 3)) copy_value(g_cfg.url, sizeof g_cfg.url, v, vlen);
            else if (klen == 7 && !strncmp(text, "fontdir", 7))
                copy_value(g_cfg.fontdir, sizeof g_cfg.fontdir, v, vlen);
            else if (klen == 10 && !strncmp(text, "screen_lib", 10))
                copy_value(g_cfg.screen_lib, sizeof g_cfg.screen_lib, v, vlen);
            else if (klen == 4 && !strncmp(text, "kind", 4)) g_cfg.screen = vlen == 6 && !strncmp(v, "screen", 6);
            else if (klen == 4 && !strncmp(text, "view", 4)) {
                char *end = (char *)v;
                int i;
                for (i = 0; i < 4; i++)
                    g_cfg.view[i] = (int)strtol(end, &end, 10);
            }
            else if (br_parse_int(v, &n) == 0) {
                if (klen == 5 && !strncmp(text, "width", 5)) g_cfg.width = n;
                else if (klen == 6 && !strncmp(text, "height", 6)) g_cfg.height = n;
                else if (klen == 7 && !strncmp(text, "pointer", 7)) g_cfg.pointer = n;
            }
        }
        text += len + (eol ? 1 : 0);
    }
}

/* The last 16 KB of the engine's log from its previous run (engine.prev.log): why it ended, after a restart. */
static void keep_previous_log(void)
{
    char buf[16384];
    int in = open(STATE_DIR "/engine.log", O_RDONLY), out, n;
    off_t size;
    if (in < 0)
        return;
    size = lseek(in, 0, SEEK_END);
    lseek(in, size > (off_t)sizeof buf ? size - (off_t)sizeof buf : 0, SEEK_SET);
    n = (int)read(in, buf, sizeof buf);
    close(in);
    out = open(STATE_DIR "/engine.prev.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0)
        return;
    if (n > 0)
        write(out, buf, (size_t)n);
    close(out);
}

static void load_config(const char *plugin_dir)
{
    static char text[2 * NBTE_CONF_SIZE];
    char path[256];
    g_plugin_dir = plugin_dir;
    g_cfg.screen = 0;
    snprintf(g_cfg.engine_dir, sizeof g_cfg.engine_dir, "/var/opt/browser-ns");
    snprintf(g_cfg.exe, sizeof g_cfg.exe, "nsfb");
    snprintf(g_cfg.url, sizeof g_cfg.url, "about:welcome");
    g_cfg.width = 560;
    g_cfg.height = 450;
    g_cfg.pointer = 1;
    g_cfg.view[0] = 880, g_cfg.view[1] = 80, g_cfg.view[2] = 560, g_cfg.view[3] = 450;
    snprintf(g_cfg.fontdir, sizeof g_cfg.fontdir, "/fs/sda0/opt/hmi/ID5/data/ro/common/font");
    snprintf(path, sizeof path, "%s/browser.conf", plugin_dir);
    const char *owner = nbte_config(text, path, "Browser", "/var/opt/browser", NBTE_DECK_DATA);
    parse_conf(text);
    snprintf(path, sizeof path, "%s/engine.conf", g_cfg.engine_dir);
    char engine[2048];
    if (read_file(path, engine, sizeof engine) > 0) {
        parse_conf(engine);
        parse_conf(owner);  /* engine.conf may supply a URL too */
    }
    if (!g_cfg.res[0])
        snprintf(g_cfg.res, sizeof g_cfg.res, "%s/res", g_cfg.engine_dir);
    if (g_cfg.width < 64 || g_cfg.width > 1440) g_cfg.width = 560;
    if (g_cfg.height < 64 || g_cfg.height > 540) g_cfg.height = 450;
    if (g_cfg.view[2] < 64 || g_cfg.view[2] > 1920 || g_cfg.view[3] < 64 || g_cfg.view[3] > 1080) {
        g_cfg.view[0] = 0, g_cfg.view[1] = 0, g_cfg.view[2] = 1440, g_cfg.view[3] = 540;
    }
}

/* A screen engine (wkscreen): "exe URL W H X Y", its log in the state dir, the command file is ENGINE_CMD. */
static int spawn_screen_engine(void)
{
    static char exe[300], nums[4][12], env_font[200], env_lib[240], env_sock[80], env_store[200];
    char e0[] = "PATH=/proc/boot:/bin:/usr/bin", e1[] = "LD_LIBRARY_PATH=/proc/boot:/lib:/usr/lib:/opt/hmi/lib";
    char e2[] = "QT_QPA_PLATFORM=offscreen", e3[] = "WK_STATUS=" STATE_DIR "/page.txt";
    char *argv[] = {g_cfg.exe, g_cfg.url, nums[2], nums[3], nums[0], nums[1], 0};
    char *envp[] = {e0, e1, e2, e3, env_font, env_store, 0, 0, 0};
    const char *sock = getenv("SOCK");
    struct qm_inheritance inh;
    keep_previous_log();
    int logfd = open(STATE_DIR "/engine.log", O_WRONLY | O_CREAT | O_TRUNC, 0644), nullfd = open("/dev/null", O_RDWR);
    int fdmap[3], pid, i, e = 6;
    snprintf(exe, sizeof exe, "%s/%s", g_cfg.engine_dir, g_cfg.exe);
    for (i = 0; i < 4; i++)
        br_fmt_int(nums[i], sizeof nums[i], g_cfg.view[i]);
    snprintf(env_font, sizeof env_font, "QT_QPA_FONTDIR=%s", g_cfg.fontdir);
    snprintf(env_store, sizeof env_store, "WK_STORE=%s/store", g_cfg.engine_dir);
    if (g_cfg.screen_lib[0]) {
        snprintf(env_lib, sizeof env_lib, "BDFS_SCREEN_LIB=%s", g_cfg.screen_lib);
        envp[e++] = env_lib;
    }
    if (sock && strlen(sock) < sizeof env_sock - 6) {
        snprintf(env_sock, sizeof env_sock, "SOCK=%s", sock);
        envp[e++] = env_sock;
    }
    fdmap[0] = nullfd;
    fdmap[1] = fdmap[2] = logfd >= 0 ? logfd : nullfd;
    memset(&inh, 0, sizeof inh);
    inh.flags = QM_SPAWN_SETSIGDEF | QM_SPAWN_SETSIGMASK;
    inh.sigdefault[0] = inh.sigdefault[1] = ~0ul;
    unlink(ENGINE_CMD);                                   /* no commands left over for the new engine */
    pid = spawn(exe, 3, fdmap, &inh, argv, envp);
    log_line("screen engine %s %dx%d at %d,%d %s -> pid %d", exe, g_cfg.view[2], g_cfg.view[3], g_cfg.view[0],
             g_cfg.view[1], g_cfg.url, pid);
    if (logfd >= 0)
        close(logfd);
    if (nullfd >= 0)
        close(nullfd);
    return pid;
}

/* One line to the screen engine: appended, the engine removes the file after reading it. */
static void engine_line(const char *line)
{
    int fd;
    mkdir("/dev/shmem/wkscreen", 0777);
    fd = open(ENGINE_CMD, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0)
        return;
    write(fd, line, strlen(line));
    write(fd, "\n", 1);
    close(fd);
}

static int spawn_engine(void)
{
    static char exe[300], wbuf[12], hbuf[12], env_res[240], env_home[200], env_sock[80];
    char a0[] = "nsfb", a1[] = "-f", a2[] = "shm", a3[] = "-w", a5[] = "-h";
    char *argv[] = {a0, a1, a2, a3, wbuf, a5, hbuf, g_cfg.url, 0};
    char e0[] = "PATH=/proc/boot:/bin:/usr/bin", e1[] = "LD_LIBRARY_PATH=/proc/boot:/lib:/usr/lib:/opt/hmi/lib";
    char e2[] = "NSFB_SHM_FRAME=" STATE_DIR "/nsfb.frame", e3[] = "NSFB_SHM_INPUT=" STATE_DIR "/nsfb.input";
    char *envp[] = {e0, e1, e2, e3, env_res, env_home, 0, 0};
    const char *sock = getenv("SOCK");
    struct qm_inheritance inh;
    int nullfd = open("/dev/null", O_RDWR), fdmap[3], pid;
    if (g_cfg.screen) {
        if (nullfd >= 0)
            close(nullfd);
        return spawn_screen_engine();
    }
    snprintf(exe, sizeof exe, "%s/%s", g_cfg.engine_dir, g_cfg.exe);
    br_fmt_int(wbuf, sizeof wbuf, g_cfg.width);
    br_fmt_int(hbuf, sizeof hbuf, g_cfg.height);
    snprintf(env_res, sizeof env_res, "NETSURFRES=%s/", g_cfg.res);
    snprintf(env_home, sizeof env_home, "HOME=%s", g_cfg.engine_dir);
    if (sock && strlen(sock) < sizeof env_sock - 6) {
        snprintf(env_sock, sizeof env_sock, "SOCK=%s", sock);
        envp[6] = env_sock;
    }
    fdmap[0] = fdmap[1] = fdmap[2] = nullfd;
    memset(&inh, 0, sizeof inh);
    inh.flags = QM_SPAWN_SETSIGDEF | QM_SPAWN_SETSIGMASK;
    inh.sigdefault[0] = inh.sigdefault[1] = ~0ul;
    write_file(STATE_DIR "/nsfb.input", "", 0);          /* a fresh input file: the engine reads from its end */
    pid = spawn(exe, 3, fdmap, &inh, argv, envp);
    log_line("engine %s %dx%d %s -> pid %d", exe, g_cfg.width, g_cfg.height, g_cfg.url, pid);
    if (nullfd >= 0)
        close(nullfd);
    return pid;
}

static void stop_engine(void)
{
    int status, i;
    if (g_child <= 0)
        return;
    if (g_cfg.screen)
        engine_line("quit");
    else
        write_file(STATE_DIR "/nsfb.input", "quit\n", 5);
    for (i = 0; i < 20 && waitpid(g_child, &status, QM_WNOHANG) != g_child; i++)
        usleep(100000);
    if (i == 20) {
        kill(g_child, SIG_TERM);
        waitpid(g_child, &status, 0);
    }
    g_child = -1;
}

/* Restart the engine when it ended; give up after a few quick failures. */
static void watch_engine(void)
{
    static time_t last_start;
    int status = 0;
    if (g_hidden && g_child > 0 && time(0) - g_hidden_at >= HIDDEN_STOP_S) {
        log_line("hidden for %d s: engine stopped", HIDDEN_STOP_S);
        stop_engine();
        return;
    }
    if (g_child > 0 && waitpid(g_child, &status, QM_WNOHANG) != g_child)
        return;
    if (g_child > 0)
        log_line("engine ended (status 0x%x)", status);
    g_child = -1;
    if (g_respawns >= 5) {
        /* the plugin's label shows the title line of page.txt: say why the page is gone */
        static const char msg[] = "\nThe browser stopped. Press Open to start it again.\n";
        write_file(STATE_DIR "/page.txt", msg, sizeof msg - 1);
        write_file(STATE_DIR "/stopped", "1\n", 2);   /* the plugin shows Open while this file is there */
    }
    if (g_hidden || g_respawns >= 5)
        return;
    if (time(0) - last_start < 10)
        g_respawns++;
    else
        g_respawns = 0;
    last_start = time(0);
    g_child = spawn_engine();
}

/* ---- picture -------------------------------------------------------------------------------------------------- */

struct picture {
    uint8_t *src, *rgba, *png[2], *work;
    size_t src_cap, png_cap, work_cap;
    uint32_t seq;
    int index, dirty;
};

static int picture_alloc(struct picture *p, int w, int h)
{
    p->src_cap = (size_t)w * (size_t)h * 4 + BR_HDR_SIZE + 4096;
    p->png_cap = nbte_png_max_size(w, h);
    p->work_cap = nbte_png_work_size(w) + 16;
    p->src = (uint8_t *)malloc(p->src_cap);
    p->rgba = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
    p->png[0] = (uint8_t *)malloc(p->png_cap);
    p->png[1] = (uint8_t *)malloc(p->png_cap);
    p->work = (uint8_t *)malloc(p->work_cap);
    p->seq = 0xffffffffu;
    p->index = 0;
    p->dirty = 1;
    return p->src && p->rgba && p->png[0] && p->png[1] && p->work ? 0 : -1;
}

/* Read the engine frame when its seq moved (or the pointer did); returns 1 when the RGBA canvas is new. */
static int picture_grab(struct picture *p, const struct br_pointer *ptr)
{
    struct br_hdr h;
    int fd = open(STATE_DIR "/nsfb.frame", O_RDONLY), n;
    size_t need;
    if (fd < 0)
        return 0;
    n = (int)read(fd, p->src, BR_HDR_SIZE);
    if (n != BR_HDR_SIZE || br_hdr_parse(p->src, BR_HDR_SIZE, &h) || (h.seq == p->seq && !p->dirty)) {
        close(fd);
        return 0;
    }
    need = (size_t)h.stride * h.height;
    if (need + BR_HDR_SIZE > p->src_cap)
        need = (p->src_cap - BR_HDR_SIZE) / h.stride * h.stride;
    n = (int)read(fd, p->src + BR_HDR_SIZE, need);
    close(fd);
    if (n < (int)need)
        return 0;
    p->seq = h.seq;
    p->dirty = 0;
    br_blit(p->src + BR_HDR_SIZE, &h, p->rgba, g_cfg.width, g_cfg.height, g_cfg.width * 4);
    if (g_cfg.pointer)
        br_draw_pointer(p->rgba, g_cfg.width, g_cfg.height, g_cfg.width * 4, ptr->x, ptr->y);
    return 1;
}

static void picture_publish(struct picture *p)
{
    NbteCanvas c;
    char path[64], line[48];
    size_t size;
    int len;
    nbte_canvas_init(&c, p->rgba, g_cfg.width, g_cfg.height, g_cfg.width * 4);
    p->index ^= 1;
    size = nbte_png_encode(&c, p->png[p->index], p->png_cap, p->work, p->work_cap);
    if (!size)
        return;
    snprintf(path, sizeof path, STATE_DIR "/frame%d.png", p->index);
    if (write_file(path, p->png[p->index], size))
        return;
    len = snprintf(line, sizeof line, "%10u %d %10u\n", (unsigned)p->seq, p->index, (unsigned)size);
    write_file(STATE_DIR "/frame.txt", line, (size_t)len);
}

/* ---- commands from the plugin --------------------------------------------------------------------------------- */

static void engine_input(const char *lines, size_t n)
{
    int fd = open(STATE_DIR "/nsfb.input", O_WRONLY | O_APPEND);
    if (fd < 0)
        return;
    write(fd, lines, n);
    close(fd);
}

/* Handle one command line; returns 1 when the picture must be redrawn (pointer moved). */
/* One touch pad status from the plugin: cursor, tap and scroll lines for the screen engine. The first raw lines
 * go to browser.log, so the meaning of the pad's states can be read off a car. */
static void pad_line(const char *args)
{
    char out[128], *line = out;
    if (g_pad_logged < PAD_LOG_LINES) {
        g_pad_logged++;
        log_line("pad %s", args);
    }
    if (br_trackpad_line(&g_pad, args, g_ms, out, sizeof out) <= 0)
        return;
    while (*line) {
        char *eol = strchr(line, '\n');
        if (!eol)
            break;
        *eol = 0;
        engine_line(line);
        line = eol + 1;
    }
}

/* Open after the engine stopped: read engine.conf again (an engine put there after the start counts), keeping the
 * sizes the picture buffers were made for. */
static void reload_engine_conf(void)
{
    int width = g_cfg.width, height = g_cfg.height;
    unlink(STATE_DIR "/stopped");
    if (!g_plugin_dir)
        return;
    load_config(g_plugin_dir);
    g_cfg.width = width, g_cfg.height = height;
    br_trackpad_init(&g_pad, g_cfg.view[2], g_cfg.view[3]);
}

/* Touches on the screen since the last poll: on the page window they tap and scroll it (screen engine shown). */
static void poll_touch(NbteTouch *touch, int open)
{
    NbteTouchEvent ev[8];
    char out[128], *line;
    int n = open ? nbte_touch_poll(touch, ev, 8) : 0, i;
    for (i = 0; i < n; i++) {
        if (g_pad_logged < PAD_LOG_LINES) {
            g_pad_logged++;
            log_line("touch %d %d %d%s", ev[i].state, ev[i].x, ev[i].y, g_hidden ? " (hidden)" : "");
        }
        if (!g_cfg.screen || g_hidden || g_child <= 0) {
            g_touch.down = 0;
            continue;
        }
        g_touch_at = (long)time(0);
        if (br_touch_line(&g_touch, ev[i].state, ev[i].x, ev[i].y, g_cfg.view, out, sizeof out) <= 0)
            continue;
        for (line = out; *line;) {
            char *eol = strchr(line, '\n');
            if (!eol)
                break;
            *eol = 0;
            engine_line(line);
            line = eol + 1;
        }
    }
}

/* A plugin line for the screen engine: it reads the words itself; the side gauge walks the links. */
static void screen_command(const char *line)
{
    char word[460];
    if (!strncmp(line, "ring", 4) && g_touch_at && (g_touch.down || (long)time(0) - g_touch_at <= 1)) {
        /* the HMI turns a touch on its screen into a press (and a step) of the hidden ring list too: the touch
         * itself already tapped the page, a second press would hit the focused link or keyboard key */
        return;
    } else if (!strncmp(line, "pad ", 4)) {
        pad_line(line + 4);
    } else if (!strncmp(line, "quit", 4)) {
        g_stop = 1;
    } else if (!strncmp(line, "home", 4)) {
        snprintf(word, sizeof word, "url %s", g_cfg.url);
        engine_line(word);
    } else if (!strncmp(line, "dx", 2)) {
        snprintf(word, sizeof word, "focus%s", line + 2);
        engine_line(word);
    } else {
        engine_line(line);
    }
}

static int handle_command(struct br_pointer *ptr, const char *line)
{
    char out[256];
    int n;
    /* The plugin screen closed (the HMI back key, another screen, the speller): a screen engine hides its window,
     * so the HMI has the display at once, and ends after HIDDEN_STOP_S; shown again it comes back as it was. */
    if (!strncmp(line, "hide", 4)) {
        if (!g_hidden)
            g_hidden_at = time(0);
        g_hidden = 1;
        if (g_cfg.screen && g_child > 0)
            engine_line("hide");
        return 0;
    }
    if (!strncmp(line, "show", 4)) {
        g_hidden = 0;
        if (g_child <= 0) {
            reload_engine_conf();
            g_respawns = 0;
            g_child = spawn_engine();
        } else if (g_cfg.screen) {
            engine_line("show");
        }
        return 1;
    }
    if (g_cfg.screen) {
        screen_command(line);
        return 0;
    }
    if (!strncmp(line, "home", 4)) {
        stop_engine();
        g_respawns = 0;
        g_child = spawn_engine();
        return 0;
    }
    n = br_command(ptr, line, out, sizeof out);
    if (n < 0) {
        g_stop = 1;
        return 0;
    }
    if (n > 0)
        engine_input(out, (size_t)n);
    return n > 0;
}

/* New lines in the cmd file since last time (the plugin truncates it when it grows big). */
static int poll_commands(struct br_pointer *ptr, off_t *pos)
{
    char buf[1024], *line = buf;
    int fd = open(STATE_DIR "/cmd", O_RDONLY), n, moved = 0;
    off_t end;
    if (fd < 0)
        return 0;
    end = lseek(fd, 0, SEEK_END);
    if (end < *pos)
        *pos = 0;
    lseek(fd, *pos, SEEK_SET);
    n = (int)read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buf[n] = 0;
    while (*line) {
        char *eol = strchr(line, '\n');
        if (!eol)
            break;                                       /* half a line: wait for the rest */
        *eol = 0;
        moved |= handle_command(ptr, line);
        *pos += (off_t)(eol - line + 1);
        line = eol + 1;
    }
    return moved;
}

static void on_term(int sig)
{
    (void)sig;
    g_stop = 1;
}

static int running_pid(void)
{
    char text[24];
    int pid = 0;
    if (read_file(STATE_DIR "/browser.pid", text, sizeof text) <= 0 || br_parse_int(text, &pid))
        return 0;
    return pid > 0 && kill(pid, 0) == 0 ? pid : 0;
}

static int cmd_serve(const char *plugin_dir)
{
    struct picture pic;
    struct br_pointer ptr;
    off_t cmd_pos = 0;
    char pid_text[16];
    int ticks = 0, touch_open;
    static NbteTouch touch;
    mkdir(STATE_DIR, 0777);
    if (running_pid()) {
        printf("already running\n");
        return 0;
    }
    br_fmt_int(pid_text, sizeof pid_text, getpid());
    write_file(STATE_DIR "/browser.pid", pid_text, strlen(pid_text));
    write_file(STATE_DIR "/cmd", "", 0);
    unlink(STATE_DIR "/stopped");
    load_config(plugin_dir);
    if (picture_alloc(&pic, g_cfg.width, g_cfg.height)) {
        log_line("out of memory for %dx%d", g_cfg.width, g_cfg.height);
        return 1;
    }
    br_pointer_init(&ptr, g_cfg.width, g_cfg.height);
    br_trackpad_init(&g_pad, g_cfg.view[2], g_cfg.view[3]);   /* load_config keeps the view sane */
    signal(SIG_TERM, on_term);
    touch_open = nbte_touch_open(&touch) == 0;
    log_line("serve: engine dir %s, %dx%d, touch %s", g_cfg.engine_dir, g_cfg.width, g_cfg.height,
             touch_open ? "on" : "off");
    while (!g_stop) {
        if (ticks++ % 10 == 0)
            watch_engine();
        poll_touch(&touch, touch_open);     /* first: a touch tells which of the plugin's ring lines it caused */
        if (poll_commands(&ptr, &cmd_pos))
            pic.dirty = 1;
        if (!g_cfg.screen && picture_grab(&pic, &ptr))
            picture_publish(&pic);
        usleep(POLL_US);
        g_ms += POLL_US / 1000;
    }
    stop_engine();
    if (touch_open)
        nbte_touch_close(&touch);
    unlink(STATE_DIR "/browser.pid");
    log_line("serve: stopped");
    return 0;
}

static int cmd_stop(void)
{
    int pid = running_pid(), i;
    if (!pid) {
        printf("not running\n");
        return 0;
    }
    kill(pid, SIG_TERM);
    for (i = 0; i < 50 && kill(pid, 0) == 0; i++)
        usleep(100000);
    printf("stopped %d\n", pid);
    return 0;
}

int main(int argc, char **argv)
{
    const char *dir = "/var/opt/hmi/data/ID5/Plugins/Browser";
    int i;
    for (i = 2; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--dir"))
            dir = argv[++i];
    if (argc >= 2 && !strcmp(argv[1], "serve"))
        return cmd_serve(dir);
    if (argc >= 2 && !strcmp(argv[1], "stop"))
        return cmd_stop();
    printf("usage: browser-qnx serve [--dir PLUGIN_DIR] | stop\n");
    return 2;
}
