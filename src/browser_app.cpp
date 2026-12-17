// browser_app.cpp - Browser: the HMI side of the web browser. A row in the Apps list opens screen 20; the engine's
// page window covers it, so the screen itself holds only label 110 (model 58: the page title, or why the browser
// stopped) and one item: button 118 "Open" while the browser is not running, else list 121 (model 63, blank rows under
// the page: every notch moves the focus one row, see onRingSelect): rotate walks the page's links and fields and
// then the toolbar at the bottom of the page window (Back, Reload, Home, the address, Keyboard); press works the
// selection. Typing is the engine's own on-screen keyboard; the HMI speller (states 30 / 31, OK sends "url TEXT" /
// "text TEXT") is kept for review tools only. The HMI back key closes the screen.
// The work is done by the browser-qnx daemon next to this library (browser.c): it runs the engine, turns its frames
// into PNG files in /dev/shmem/browser and its pointer / click commands into engine input. This plugin starts the
// daemon, appends command lines to /dev/shmem/browser/cmd and shows the newest PNG while the screen is open.
// Ids: res/Browser.xml.
#include "nbte_plugin.hpp"
#include "nbte_apps.hpp"
#include "nbte_dev.hpp"
#include "nbte_touchpad.hpp"
#include "br_core.h"

namespace {

const unsigned kActClick = 25, kActBack = 26, kActReload = 27, kActHome = 28;
const unsigned kModelImage = 51, kModelTitle = 58;
const unsigned kActAddressLetter = 29, kActAddressDone = 30, kActAddressSuggest = 31;
const unsigned kActTextLetter = 33, kActTextDone = 34, kActTextSuggest = 35;
const unsigned kActBarPress = 37;
const unsigned kOpenButton = 118, kRingList = 121, kModelRing = 63, kActRingSelect = 39;
const unsigned kEventAddress = 61, kEventText = 62;  // the speller screens (30, 31), for review tools
const unsigned kStateMain = 20;
const unsigned kEventOpen = 60;                 // focusEvent: the Apps list (and review tools) open screen 20
const unsigned kPollMs = 150;
const char kStateDir[] = "/dev/shmem/browser";
const unsigned kPngCap = 1500 * 1024;           // a 560 x 450 page compresses well below this

char g_dir[200];                                // the plugin folder: browser-qnx, browser.defaults.conf
char g_server[240];
unsigned char* g_png[2];                        // two buffers: the HMI may still read the previous picture
int g_buffer;
char g_shown_frame[48];
char g_shown_page[300];
bool g_open;
nbte::Timer g_poll;
nbte::Timer g_idle;                             // review hook: ": > /dev/shmem/browser/open" opens the screen

int readText(const char* path, char* buf, int cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    int n = (int)read(fd, buf, (size_t)cap - 1);
    close(fd);
    if (n < 0) n = 0;
    buf[n] = 0;
    return n;
}

bool findServer() {
    static const char* const dirs[] = {"/var/opt/hmi/data/ID5/Plugins/Browser", "/opt/hmi/ID5/data/rw/Plugins/Browser",
                                       "/opt/hmi/ID5/data/ro/Plugins/Browser", 0};
    for (int i = 0; dirs[i]; i++) {
        snprintf(g_server, sizeof g_server, "%s/browser-qnx", dirs[i]);
        if (access(g_server, F_OK) == 0) {
            snprintf(g_dir, sizeof g_dir, "%s", dirs[i]);
            return true;
        }
    }
    g_server[0] = 0;
    return false;
}

int serverPid() {                                // pid of a live daemon, 0 if none
    char buf[32];
    if (readText("/dev/shmem/browser/browser.pid", buf, sizeof buf) <= 0) return 0;
    int pid = (int)strtol(buf, 0, 10);
    return pid > 0 && kill(pid, 0) == 0 ? pid : 0;
}

// Start the daemon directly (no shell; system() fails inside HmiMain3D): stdio on /dev/null, own process group,
// default signal dispositions and an empty mask, so it outlives the screen and ignores HMI's signal setup.
void spawnServer() {
    int nullfd = open("/dev/null", O_RDWR);
    if (nullfd < 0) { nbte::log("open /dev/null failed, errno %d", qm_errno); return; }
    int fdmap[3] = {nullfd, nullfd, nullfd};
    struct qm_inheritance inh;
    memset(&inh, 0, sizeof inh);
    inh.flags = QM_SPAWN_SETGROUP | QM_SPAWN_SETSIGDEF | QM_SPAWN_SETSIGMASK;
    inh.pgroup = QM_SPAWN_NEWPGROUP;
    inh.sigdefault[0] = inh.sigdefault[1] = ~0ul;
    char arg0[] = "browser-qnx", arg1[] = "serve", arg2[] = "--dir";
    char* argv[] = {arg0, arg1, arg2, g_dir, 0};
    char env0[] = "PATH=/proc/boot:/bin:/usr/bin:/sbin:/usr/sbin";
    char env1[] = "LD_LIBRARY_PATH=/proc/boot:/lib:/usr/lib:/opt/hmi/lib";
    static char env2[80];
    char* envp[] = {env0, env1, 0, 0};
    const char* sock = getenv("SOCK");          // the emulator's network stack is not the default one
    if (sock && strlen(sock) < sizeof env2 - 6) {
        snprintf(env2, sizeof env2, "SOCK=%s", sock);
        envp[2] = env2;
    }
    int pid = spawn(g_server, 3, fdmap, &inh, argv, envp);
    int err = qm_errno;
    close(nullfd);
    nbte::log("spawn(%s serve) -> %d%s", g_server, pid, pid > 0 ? "" : " (failed)");
    if (pid <= 0) nbte::log("spawn errno %d", err);
}

// The daemon runs and has not given the engine up (it writes "stopped" after 5 quick failures).
bool browserRunning() { return serverPid() != 0 && access("/dev/shmem/browser/stopped", F_OK) != 0; }

void ensureServer() {
    if (!g_server[0] && !findServer()) { nbte::log("browser-qnx missing"); return; }
    if (serverPid()) return;
    mkdir(kStateDir, 0777);
    spawnServer();
}

// One command line to the daemon. The file is emptied when it grows; the daemon starts over from 0 then.
void command(const char* line) {
    int fd = open("/dev/shmem/browser/cmd", O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    if (lseek(fd, 0, SEEK_END) > 16 * 1024) ftruncate(fd, 0);
    write(fd, line, strlen(line));
    close(fd);
    nbte::log("cmd %s", line);
}

// The controller's touch pad, while the screen is open: one raw line per new status ("pad lead x y level state x y
// level state"); the daemon turns it into a cursor. Runs on the HMI thread, so no log line per status.
void onPad(const nbte::TouchpadStatus& s) {
    static char last[80];
    char line[80];
    if (!g_open) return;
    snprintf(line, sizeof line, "pad %u %u %u %u %u %u %u %u %u\n", s.lead, s.finger[0].x, s.finger[0].y,
             s.finger[0].level, s.finger[0].state, s.finger[1].x, s.finger[1].y, s.finger[1].level, s.finger[1].state);
    if (!strcmp(line, last)) return;
    memcpy(last, line, sizeof last);
    int fd = open("/dev/shmem/browser/cmd", O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    if (lseek(fd, 0, SEEK_END) > 16 * 1024) ftruncate(fd, 0);
    write(fd, line, strlen(line));
    close(fd);
}

void logLine(const char* text) { nbte::log("%s", text); }

// ---- picture ------------------------------------------------------------------------------------------------------

void showNewFrame(bmw::PluginApp* app) {
    char info[48], path[64];
    if (readText("/dev/shmem/browser/frame.txt", info, sizeof info) <= 0 || !strcmp(info, g_shown_frame)) return;
    char* end = 0;
    strtol(info, &end, 10);                     // seq
    long index = strtol(end, &end, 10);
    long size = strtol(end, &end, 10);
    if (index < 0 || index > 1 || size <= 0 || size > (long)kPngCap) return;
    snprintf(path, sizeof path, "/dev/shmem/browser/frame%ld.png", index);
    g_buffer ^= 1;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return;
    int n = (int)read(fd, g_png[g_buffer], (size_t)size);
    close(fd);
    if (n != size) return;
    snprintf(g_shown_frame, sizeof g_shown_frame, "%s", info);
    nbte::showPng(app, kModelImage, g_png[g_buffer], (unsigned)size);
}

// "URL\nTITLE\n" from the engine after every load: the label shows the title (the address when there is none).
void showPage(bmw::PluginApp* app) {
    char page[300];
    if (readText("/dev/shmem/browser/page.txt", page, sizeof page) <= 0 || !strcmp(page, g_shown_page)) return;
    snprintf(g_shown_page, sizeof g_shown_page, "%s", page);
    char* title = strchr(page, '\n');
    if (!title) return;
    *title++ = 0;
    char* end = strchr(title, '\n');
    if (end) *end = 0;
    app->updateModel(kModelTitle, title[0] ? title : page);
}

// The ring: a list of blank rows under the page. Every notch moves the HMI focus one row and selectAction tells the
// row, so a step is the change of the row; a press stays on the list, so the ring keeps working after a click (a
// gauge has to be pressed before it takes the ring, and leaves it at the next press). The HMI has no focus event for a
// list row, so the list starts at row 0 and a turn back from there is lost: many rows, the page's first link is near.
const unsigned kRingRows = 2000;
void fillRing(bmw::PluginApp* app) {
    bmw::Map<unsigned, bmw::Variant> cells;
    bmw::DataTableBase table(&cells, 1);
    for (unsigned i = 0; i < kRingRows; i++) {
        bmw::Variant& v = cells[i];
        if (v.m_obj) delete v.m_obj;
        v.m_obj = new bmw::Variant::ObjectContainer< bmw::BasicString<char> >(bmw::BasicString<char>(" "));
    }
    app->updateModel(kModelRing, table);
}
int g_row = -1;                                 // the focused row of the ring list, -1: not known yet

// "Open" while the browser is not running, the ring list 121 (hidden under the page) while it is.
void showRunning(bmw::PluginApp* app, bool running) {
    static int shown = -1;
    if (shown == (int)running) return;
    shown = running;
    bmw::Parcel button(!running), list(running);
    app->setProperty(kOpenButton, bmw::kPropVisible, button);
    app->setProperty(kRingList, bmw::kPropVisible, list);
    if (running) { fillRing(app); g_row = -1; }
}

void poll() {
    bmw::PluginApp* app = nbte::app();
    if (!app || !g_open) return;
    // the toolbar's Close: leave for the Apps list (the HMI back key closes the screen the same way)
    if (nbte::requested("/dev/shmem/browser/close")) {
        const bool left = nbte::openApp("Apps");
        nbte::log("close -> Apps %d", (int)left);
        if (left) return;                       // onShown(false) follows; else the window comes back below
        command("show\n");
    }
    showNewFrame(app);
    showPage(app);
    static int ticks;
    if (++ticks % 40 == 0) {
        const bool running = browserRunning();
        showRunning(app, running);
        if (!running) {
            app->updateModel(kModelTitle, "The browser stopped. Press Open to start it again.");
            g_shown_page[0] = 0;
        }
    }
    g_poll.start(app, kPollMs, &poll);
}

void onShown(bool shown) {
    g_open = shown;
    nbte::log("screen %s", shown ? "shown" : "hidden");
    if (!shown) { g_poll.stop(); command("hide\n"); return; }   // the daemon ends the engine: HMI gets the display
    ensureServer();
    command("show\n");
    showRunning(nbte::app(), true);
    g_shown_frame[0] = 0;                       // show the current page again
    g_shown_page[0] = 0;
    g_poll.start(nbte::app(), 50, &poll);
}

void idle() {
    bmw::PluginApp* app = nbte::app();
    if (!app) return;
    if (!g_open && nbte::requested("/dev/shmem/browser/open")) app->triggerEvent(kEventOpen);
    g_idle.start(app, 1000, &idle);
}

// ---- controller ---------------------------------------------------------------------------------------------------

// The ring list's row (selectAction: the action id, then the row as a big-endian int32): rotate walks the page's links
// and fields, then the toolbar.
bool onRingSelect(const bmw::Parcel& p) {
    const unsigned char* d = (const unsigned char*)p.getRawData();
    if (p.size() < 6) return true;
    const int row = (int)((unsigned)d[p.size() - 4] << 24 | (unsigned)d[p.size() - 3] << 16 | (unsigned)d[p.size() - 2] << 8 | d[p.size() - 1]);
    const int step = g_row < 0 ? 0 : row - g_row;
    g_row = row;
    if (step) {
        char line[24];
        snprintf(line, sizeof line, "ring %d\n", step);
        command(line);
    }
    return true;
}
// Press works the selection, or starts the browser again when it is not running (the "Open" button).
bool onRingPress(const bmw::Parcel&) {
    if (!browserRunning()) { ensureServer(); command("show\n"); showRunning(nbte::app(), true); return true; }
    command("ring press\n");
    return true;
}
bool onClick(const bmw::Parcel&) { command("click\n"); return true; }
bool onBack(const bmw::Parcel&) { command("back\n"); return true; }
bool onReload(const bmw::Parcel&) { command("reload\n"); return true; }
bool onHome(const bmw::Parcel&) { command("home\n"); return true; }

// The speller's OK: the whole text. Back on screen 20 first (it sends "show"), then the line for the engine.
bool spellerDone(const bmw::Parcel& p, const char* verb) {
    char text[400], line[420];
    int n = br_speller_text(p.getRawData(), p.size(), text, sizeof text);
    nbte::log("%s: %d bytes", verb, n);
    if (n <= 0) return true;
    nbte::app()->triggerEvent(kEventOpen);
    snprintf(line, sizeof line, "%s %s\n", verb, text);
    command(line);
    return true;
}
bool onLetter(const bmw::Parcel&) { return true; }    // the speller shows the letters itself
bool onAddress(const bmw::Parcel& p) { return spellerDone(p, "url"); }
bool onText(const bmw::Parcel& p) { return spellerDone(p, "text"); }

bool start(bmw::PluginApp* app) {
    g_png[0] = (unsigned char*)malloc(kPngCap);
    g_png[1] = (unsigned char*)malloc(kPngCap);
    if (!g_png[0] || !g_png[1]) { nbte::log("no memory for the picture buffers"); return true; }
    nbte::onAction(app, kActClick, &onClick);
    nbte::onAction(app, kActBack, &onBack);
    nbte::onAction(app, kActReload, &onReload);
    nbte::onAction(app, kActHome, &onHome);
    nbte::onAction(app, kActBarPress, &onRingPress);
    nbte::onAction(app, kActRingSelect, &onRingSelect);
    nbte::onAction(app, kActAddressLetter, &onLetter);
    nbte::onAction(app, kActAddressSuggest, &onLetter);
    nbte::onAction(app, kActAddressDone, &onAddress);
    nbte::onAction(app, kActTextLetter, &onLetter);
    nbte::onAction(app, kActTextSuggest, &onLetter);
    nbte::onAction(app, kActTextDone, &onText);
    nbte::onScreen(app, kStateMain, bmw::kHandlerShown, &onShown);
    nbte::touchpadPatch(&onPad, &logLine);
    findServer();
    mkdir(kStateDir, 0777);
    unlink("/dev/shmem/browser/want");          // a request left from before this plugin instance
    g_idle.start(app, 1000, &idle);
    nbte::log("started, daemon %s", g_server[0] ? g_server : "missing");
    return true;
}

void finalize(bmw::PluginApp*) {
    nbte::touchpadPatch(0, &logLine);           // the stock decoder back before this code is unloaded
    g_open = false;
    g_poll.stop();
    g_idle.stop();
    command("quit\n");                          // the engine goes with the plugin (hot reload, uninstall)
    for (int i = 0; i < 2; i++) { free(g_png[i]); g_png[i] = 0; }
}

} // namespace

NBTE_OPEN_SCREEN(nbte::app(), 60)   // the Apps list opens screen 20 through <focusEvent id="60"> (kEventOpen)
NBTE_PLUGIN("Browser", &start, &finalize)
