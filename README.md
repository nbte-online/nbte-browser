# Browser — a web browser on the head unit screen (T43)

Status: **0.2.0-alpha.1.** Checked in the emulator only (2026-12-13): the WebKit engine shows the page full screen
and the iDrive controller drives it. Not run on a car.

Українською: [README.uk.md](README.uk.md).

## What it does

- A row "Browser" in My Vehicle > Apps opens the browser. With the WebKit engine the page covers the whole screen and
  a toolbar sits at the bottom: **Back**, **Reload**, **Home**, the address (page title and host) and **Keyboard**.
- **Controller:**
  - **Turn:** walks the page's links and fields one notch at a time, then the toolbar buttons. The page scrolls to
    keep the selection in view.
  - **Press:** opens the selected link, works the selected button, or puts the cursor into the selected field.
  - **The HMI back key** closes the browser screen. The engine stays in memory, so the page is still there next time.
- **Typing:** the address button and the Keyboard button open the iDrive speller. Its OK loads the address (or a
  search) or types the text into the selected field.
- **Touch:** a tap on the page clicks there. A tap on a toolbar button works it.
- **Video (emulator only so far):** a page's `<video>` plays through the unit's own media player, drawn into the
  page, with play / pause and a seek bar. DASH streams are joined into one file for the player.
- The engine is a separate program and is **not part of this app** (see "Engine" below). The older engine, NetSurf's
  framebuffer front end, still works through the PNG path below.

## How it works

```
engine (nsfb -f shm -w 560 -h 450 URL)
   --> /dev/shmem/browser/nsfb.frame: "NSFB" header + XBGR8888 pixels, seq++ per update
   --> browser-qnx (daemon, 100 ms tick): crop, pointer, PNG (nbte_draw) --> frame0.png / frame1.png + frame.txt
   --> libBrowser.so (plugin, 150 ms timer while the screen is open) --> image component (raImageModel 51)
controller --> ring list row / press actions --> plugin --> /dev/shmem/browser/cmd ("ring 1", "ring press", "back")
   --> browser-qnx: pointer state --> /dev/shmem/browser/nsfb.input ("move X Y", "click", "wheel N")
```

- **The picture goes through the image component (route B in `docs/sdk-custom-ui-routes.md`).** This is the one
  proven on a car. It needs no LayerManagerControl and does not hide the HMI surface. The cost is the frame rate:
  each page change is one PNG, and while you read a still page nothing is re-encoded.
- **The engine contract** is in `src/br_core.h`. Any program that writes that frame file and reads that input file
  works without a change here.
- **Controller ring:** the screen's only item while the browser runs is list 121, 2000 blank rows under the page.
  Every notch moves the HMI focus one row and the list's `selectAction` reports the row, so the plugin sends the
  change as `ring N`; a press is the list's action (`ring press`) and the list keeps the ring after it. A gauge takes
  the ring only after a press and gives it up at the next one, so it does not work for this. The HMI has no focus
  event for a list row: the list starts at row 0, and turning back past it is lost.
- **Plugin side:** `libBrowser.so` (file `Browser`, `src/browser_app.cpp`). It starts the daemon when the screen
  opens and stops it (`quit`) when the HMI unloads the plugin.
- **Daemon side:** `browser-qnx` (`src/browser.c`, `src/br_core.c`) runs the engine and restarts it if it ends.
  After 5 quick failures in a row it gives up.
- State in `/dev/shmem/browser/` (RAM): `browser.pid`, `browser.log`, `cmd`, `nsfb.frame`, `nsfb.input`,
  `frame0.png`, `frame1.png`, `frame.txt`.
- **Review hook:** `: > /dev/shmem/browser/open` in the guest opens the screen without walking the menus
  (`sdk/nbte/c/nbte_dev.hpp`).

`browser.conf` next to the plugin:

| key | default | what it is |
|---|---|---|
| `engine_dir` | `/var/opt/browser-ns` | folder with the engine, `engine.conf` and resources |
| `url` | `about:welcome` | start page |
| `width`, `height` | 560, 450 | page size; keep it equal to the image size in `res/Browser.xml` |
| `pointer` | 1 | 1 = the daemon draws the pointer |

`engine.conf` in the engine folder holds `exe=<file name>` and `res=<resource folder>`, and may override `url`. Upload
every rebuilt engine binary **under a new file name** and point `exe` at it. QNX caches executable images, so a binary
overwritten in place crashes at `_start`.

## Engine

The engine's sources and binaries are GPL/LGPL. They stay under `work/` and are never committed.

- **NetSurf 3.11** framebuffer front end with the `shm` surface: `work/netsurf/`. Build it with
  `python3 work/netsurf/qnx/build.py`, then put it into the emulator guest with `work/browser-stage.sh`.
  That script uploads `nsfb-<sha8>` plus its resources to `/var/opt/browser-ns` and writes `engine.conf`.
- **The stronger engine** is QtWebKit 5.212 on a static Qt 5.15 qtbase, with JavaScript running in CLoop (no JIT).
  Its cross-build script is `work/qtwebkit/build.sh`; it can be resumed and has stages. The plan is a small program
  that renders a `QWebPage` into a `QImage` and speaks the same frame and input files. Why this engine:
  - Qt 5 once ran on QNX 6.5 SP1, and QtWebKit was built for QNX 6.6.
  - 5.212 needs only a C++11/14 compiler. The firmware has no C++11 runtime, so libc++ is linked in statically.
  - Offscreen rendering needs no GPU and no window system.
  - Chromium ports (BB10, QNX 7) need a newer libc and far more memory.

## Build and run (emulator)

```bash
apps/browser/build.sh                       # host tests, browser-qnx, libBrowser.so -> packages/Browser
work/browser-stage.sh                       # the engine into the guest (/var/opt/browser-ns)
installer/.venv/bin/python devtools/nbtdev/nbt_dev.py deploy Browser --from packages/Browser --hot
work/emu-ssh.sh ': > /dev/shmem/browser/open'     # or My Vehicle > Apps > Browser
python3 tools/test.py Browser               # host tests
```

## Open

- The car: memory and speed on the real OMAP5, where the engine binary lives on the unit, video through the unit's
  own player window.
- Our own on-screen keyboard (the speller hides the page while you type).
- Video: the DASH video track download breaks off on some servers (needs range requests); a lower default height in
  the emulator, where decoding is slow.
- Sites with a bot check (for example Invidious instances) ask again after an engine restart although the cookie
  is kept.
