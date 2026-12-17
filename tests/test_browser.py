"""Browser tests on the host (no car, no QNX toolchain, no engine):

  * the C core (src/br_core.c): frame header, XBGR -> RGBA, pointer, controller commands (tests/test_core.c)
  * the ids in res/Browser.xml match the constants in src/browser_app.cpp
  * the repo copy holds only our own code: no engine sources or binaries under apps/browser

Run: python3 tools/test.py Browser
"""
import os
import re
import shutil
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(HERE)
CFLAGS = ["-std=c11", "-D_DEFAULT_SOURCE", "-D_DARWIN_C_SOURCE", "-Wall", "-Wextra", "-Werror",
          "-I", os.path.join(APP, "src")]


class CoreTest(unittest.TestCase):
    def test_core(self):
        tmp = tempfile.mkdtemp(prefix="browser-test-")
        try:
            exe = os.path.join(tmp, "core")
            subprocess.run(["cc", *CFLAGS, os.path.join(HERE, "test_core.c"), os.path.join(APP, "src", "br_core.c"),
                            "-o", exe], check=True)
            run = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout)
            self.assertTrue(run.stdout.startswith("ok "), run.stdout)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


class ResourceTest(unittest.TestCase):
    def setUp(self):
        with open(os.path.join(APP, "src", "browser_app.cpp"), encoding="utf-8") as f:
            self.cpp = f.read()
        self.xml = ET.parse(os.path.join(APP, "res", "Browser.xml")).getroot()

    def const(self, name):
        match = re.search(r"\b%s = (\d+)" % name, self.cpp)
        self.assertIsNotNone(match, name)
        return int(match.group(1))

    def test_actions_and_models(self):
        actions = {int(a.get("id")) for a in self.xml.iter("raAction")}
        for name in ("kActClick",
                     "kActBack", "kActReload", "kActHome", "kActBarPress", "kActRingSelect"):
            self.assertIn(self.const(name), actions, name)
        self.assertEqual({int(m.get("id")) for m in self.xml.iter("raImageModel")}, {self.const("kModelImage")})
        # the ring: a list whose selectAction reports the focused row (a gauge takes the ring only after a press)
        ring = [l for l in self.xml.iter("list") if int(l.get("id")) == self.const("kRingList")]
        self.assertEqual(len(ring), 1)
        self.assertEqual(int(ring[0].get("selectAction")), self.const("kActRingSelect"))
        self.assertEqual(int(ring[0].get("action")), self.const("kActBarPress"))
        self.assertIn(int(ring[0].get("model")), {int(m.get("id")) for m in self.xml.iter("raListModel")})
        self.assertEqual(int(ring[0].get("model")), self.const("kModelRing"))
        events = {int(e.get("id")): int(e.get("target")) for e in self.xml.iter("focusEvent")}
        self.assertEqual(events[self.const("kEventAddress")], 30)
        self.assertEqual(events[self.const("kEventText")], 31)
        self.assertIn(self.const("kStateMain"), {int(s.get("id")) for s in self.xml.iter("hmiState")})

    def test_image_matches_page_size(self):
        image = next(self.xml.iter("image"))
        props = {p.get("id"): int(p.get("value")) for p in image.iter("property")}
        conf = {}
        with open(os.path.join(APP, "res", "browser.conf"), encoding="utf-8") as f:
            for line in f:
                if "=" in line and not line.startswith("#"):
                    key, value = line.strip().split("=", 1)
                    conf[key] = value
        self.assertEqual((props["9"], props["10"]), (int(conf["width"]), int(conf["height"])))


class OwnCodeOnlyTest(unittest.TestCase):
    def test_no_engine_in_repo(self):
        allowed = (".c", ".h", ".cpp", ".py", ".sh", ".md", ".xml", ".manifest", ".ini", ".conf", ".json", "VERSION")
        for root, dirs, files in os.walk(APP):
            dirs[:] = [d for d in dirs if d not in ("build", "vendor", "__pycache__")]
            for name in files:
                if root == APP and name == "screenshot.png":
                    with open(os.path.join(root, name), "rb") as image:
                        self.assertEqual(image.read(8), b"\x89PNG\r\n\x1a\n")
                    continue
                self.assertTrue(name.endswith(allowed), os.path.join(root, name))


if __name__ == "__main__":
    unittest.main()
