# Browser — a web browser on the head unit screen (T43)

Status: **0.2.0-alpha.2.** Checked in the emulator only (2026-12-15): the WebKit engine shows the page full screen
and the iDrive controller drives it; the touch pad cursor needs engine 0.2.0-alpha.2 or later. Not run on a car.

Українською: [README.uk.md](README.uk.md).

![Browser in the emulator: NBT header on top, toolbar with the address at the bottom](screenshot.png)

## What it does

- A row "Browser" in My Vehicle > Apps opens the browser. With the WebKit engine the page covers the whole screen and
  a header sits on top as on the unit's own screens (house, page title in the middle; the house closes the
  browser; no clock yet: the unit's own clock is not the car's time), and a toolbar at the bottom: **Back**, **Reload**, **Home**, the address (host and path) in the middle,
  **Keyboard** and **Close**. Engine 0.2.0-alpha.3 or later; older engines show a plain toolbar without the header.
- **Controller:**
  - **Turn:** walks the page's links and fields one notch at a time, then the toolbar buttons. The page scrolls to
    keep the selection in view.
  - **Press:** opens the selected link, works the selected button, or puts the cursor into the selected field.
  - **Close** on the toolbar or **the HMI back key** closes the browser screen (the toolbar's **Back** only goes
    back a page). The engine stays in memory, so the page is still there next time.
- **Typing:** the browser's own on-screen keyboard (Latin, Ukrainian, symbols); the page stays visible.
  - **Address:** a tap on the address or the address button opens it with the current address selected (the first key
    replaces it) and up to three visited pages below, filtered by what you type. Go loads the address or a search.
  - **Fields:** a tap into a field of the page (or the Keyboard button on a selected field) opens the keyboard under it
    and scrolls the field above it. Enter sends Return and closes the keyboard; Hide closes it.
  - The controller ring moves along the keys, Press types the selected key.
- **Touch:** the daemon reads the unit's touch screen itself (`nbte_touch`, Browser 0.2.0-alpha.5): a tap on the page
  clicks there, a tap on a toolbar button or a keyboard key works it, a finger drag scrolls the page. The press the HMI
  makes of the same touch is dropped, so a key is typed once. The first touches go to `/dev/shmem/browser/browser.log`
  (`touch STATE X Y`) for checks on a car.
- **Touch pad on the controller (emulator with synthetic input only, not yet on a car):** it works like a laptop
  track pad. One finger moves an arrow over the page (links react to it as to a mouse), a short touch without
  movement clicks under the arrow, two fingers scroll the page. The plugin reads the pad through
  `nbte_touchpad.hpp`
  ([nbte-sdk docs/touchpad.md](https://github.com/nbte-online/nbte-sdk/blob/main/docs/touchpad.md)); the first 40
  raw statuses go to `/dev/shmem/browser/browser.log` for calibration on a car. In the emulator, which has no pad,
  `python3 -m nbte.emu.touchpad` serves a stand-in pad page at http://127.0.0.1:8781.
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

Set overrides in `/var/opt/browser/browser.conf`. Browser reads `browser.defaults.conf` from the plugin and
imports old overrides on first start from the plugin or the newest Deck backup.

| key | default | what it is |
|---|---|---|
| `engine_dir` | `/var/opt/browser-wk` | folder with the engine, `engine.conf` and resources |
| `url` | `https://lite.duckduckgo.com/lite/` | start page |
| `width`, `height` | 560, 450 | page size; keep it equal to the image size in `res/Browser.xml` |
| `pointer` | 1 | 1 = the daemon draws the pointer |

`engine.conf` in the engine folder holds `exe=<file name>` and `res=<resource folder>`, and may set `url`
unless the owner sets it. Upload
every rebuilt engine binary **under a new file name** and point `exe` at it. QNX caches executable images, so a binary
overwritten in place crashes at `_start`.

## Engine

The engine is a separate program with its own repository and licences:
**[nbte-browser-engine](https://github.com/nbte-online/nbte-browser-engine)**. It is QtWebKit 5.212 on a static
Qt 5.15, JavaScript without JIT, drawn straight into a screen window. Its releases carry the ready binary
`wkscreen-<sha8>`: put it into the engine folder and set `exe=` in `engine.conf` to its file name.
Why this engine:
- Qt 5 once ran on QNX 6.5 SP1, and QtWebKit was built for QNX 6.6.
- 5.212 needs only a C++11/14 compiler. The firmware has no C++11 runtime, so libc++ is linked in statically.
- It needs no GPU.
- Chromium ports (BB10, QNX 7) need a newer libc and far more memory.

The first engine, NetSurf 3.11 with the `shm` surface, still works through the PNG path; its port is not published.

## Build and run (emulator)

```bash
apps/browser/build.sh                       # host tests, browser-qnx, libBrowser.so -> packages/Browser
installer/.venv/bin/python devtools/nbtdev/nbt_dev.py deploy Browser --from packages/Browser --hot
# the engine: wkscreen-<sha8> from nbte-browser-engine into /var/opt/browser-ns, exe= in engine.conf there
# open the screen: My Vehicle > Apps > Browser, or ': > /dev/shmem/browser/open' in the guest
python3 tools/test.py Browser               # host tests
```

## Open

- The car: memory and speed on the real OMAP5, where the engine binary lives on the unit, video through the unit's
  own player window.
- Video: the DASH video track download breaks off on some servers (needs range requests); a lower default height in
  the emulator, where decoding is slow.
- Sites with a bot check (for example Invidious instances) ask again after an engine restart although the cookie
  is kept.
