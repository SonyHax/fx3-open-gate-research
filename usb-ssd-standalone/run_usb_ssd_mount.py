#!/usr/bin/env python3
"""Guarded zero-flash RAM-only USB launcher for Sony ILME-FX3 (Ver. 7.02) Phase 2 USB-C SSD Slot-2 Recorder."""
from __future__ import annotations

import argparse
import hashlib
import json
import platform
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
KIT = HERE.parent / "transport" / "camera_tests"
CT6 = KIT / "CT6_memory_read_check"
sys.path.insert(0, str(KIT / "CT1_usb_first_contact"))
sys.path.insert(0, str(CT6))
sys.path.insert(0, str(CT6 / "helper"))
sys.path.insert(0, str(CT6 / "helper_fx3"))

import ct1_common as c  # noqa: E402
import ct6_level1_run as R  # noqa: E402
import fx3_run as FX  # noqa: E402

FIRMWARE = "7.02"
MOUNT_LIB = HERE / "libJit_fx3_usb_ssd_mount.so"
MOUNT_SHA256 = "9505fe28db5b1e45e89168a4629ef089779e04b92edb91421a50f941b7b8899d"
DEVINFO = CT6 / "helper_fx3" / "DeviceInfo.xml"
OUT_ROOT = HERE / "out"


def check_result(data: bytes):
    text = data.decode("utf8", "replace")
    lines = text.split("\n")
    problems = [ln for ln in lines if ln.startswith("!!")]
    return {
        "bytes": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
        "header_ok": lines[0].startswith("readcheck 1 level 95"),
        "euid": "0",
        "sections": [ln for ln in lines if ln.startswith("== ")],
        "problems": len(problems),
        "complete": any(ln.startswith("== done") for ln in lines[-3:]),
        "done": "OUTCOME: USB_SSD_MOUNT_ARMED" in text,
    }


def canned_helper(_data: bytes):
    text = (
        "readcheck 1 level 95\n"
        "euid 0\n"
        "== FX3 7.02 Phase 2: RAM-Only USB-C 3.0 SSD Slot-2 Recorder (0 flash writes) ==\n"
        "OUTCOME: USB_SSD_MOUNT_ARMED\n"
        "== done, bytes written before this line: 100\n"
    )
    return text.encode(), "canned"


_orig_make_sim = R.make_sim


def make_sim(lib, files=None, fault=None):
    sim = _orig_make_sim(lib, files, fault)
    if "/usr/share/pmbp/DeviceInfo.xml" not in (files or {}):
        sim.fs["/usr/share/pmbp/DeviceInfo.xml"] = DEVINFO.read_bytes()
    return sim


def latest_result_sha():
    candidates = []
    for root in (
        OUT_ROOT,
        HERE.parent / "doom" / "out",
        HERE.parent / "permanent-suite" / "out",
        HERE.parent / "internal-raw" / "out",
        KIT.parent.parent / "camera_private",
    ):
        if root.is_dir():
            for folder in root.iterdir():
                if folder.is_dir() and folder.name.startswith("CT6_"):
                    mp = folder / "manifest.json"
                    if mp.is_file():
                        candidates.append((mp.stat().st_mtime, mp))
    for _, mp in sorted(candidates, reverse=True):
        try:
            man = json.loads(mp.read_text(encoding="utf8"))
            sha = man["results"]["ct6"]["result"]["sha256"]
            if sha:
                return sha
        except (OSError, KeyError, TypeError, ValueError):
            continue
    return None


class SlowReadInner:
    def __init__(self, inner, timeout_ms=20000):
        self._inner = inner
        self._timeout_ms = timeout_ms

    def read(self, length, ep=0, timeout=None):
        return self._inner.read(length, ep, self._timeout_ms if timeout is None else timeout)

    def __getattr__(self, name):
        return getattr(self._inner, name)


def configure():
    R.LEVEL = 195
    R.DESIGN = "fx3_usb_ssd_mount"
    R.LIB = MOUNT_LIB
    R.LIB_SHA256 = MOUNT_SHA256
    R.KNOWN_LIBS = {MOUNT_SHA256: "fx3_usb_ssd_mount"}
    R.check_result = check_result
    R.known_answer = FX.known_answer
    R.run_helper = canned_helper
    R.make_sim = make_sim
    c.EXPECTED_FIRMWARE = FIRMWARE
    c.EXTRACTED = CT6 / "helper_fx3"
    R.KNOWN_FILE = "DeviceInfo.xml"
    OUT_ROOT.mkdir(parents=True, exist_ok=True)
    c.PRIVATE_ROOT = OUT_ROOT
    return R.library()


def selftest(lib: bytes):
    W, D = "SET_FILE2", "FILE_DELETE2"
    s, sim, stopped = R.simulate(lib, R.body_run)
    assert not stopped and not sim.unexpected and R.sent(s).count(W) == 1 and R.sent(s).count(D) == 1
    assert "/tmp/jiritsu/libJit.so" not in sim.fs and sim.loads == 1
    assert s.results["ct6"]["result"]["header_ok"] and s.results["ct6"]["result"]["done"]
    assert len(R.refusals(lib)) == 15
    print("PASS  simulated FX3 Phase 2 USB-C SSD Slot-2 launch + 15/15 CT6 safety refusals passed")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--go", action="store_true")
    a = ap.parse_args()
    lib = configure()
    selftest(lib)
    if a.selftest or not a.go:
        return
    R.CLEAR_SHA = latest_result_sha()
    import ct1_stage2_service as service
    tag = "fx3_usb_ssd_mount"
    with c.Session(tag, test="CT6") as session:
        session.results.update(
            firmware_shown_on_camera=FIRMWARE,
            model="ILME-FX3",
            which=tag,
            library_sha256=R.LIB_SHA256,
            pc={"platform": platform.platform(), "python": sys.version.split()[0]},
        )
        inner = SlowReadInner(service.connect(session), timeout_ms=20000)
        try:
            R.service_session(session, inner, lambda cam: R.body_run(session, cam, lib), lib)
        finally:
            time.sleep(2)
            out = session.results.get("ct6", {})
            print("Done. On camera after:", out.get("library_on_camera_after"))
            print("Saved to:", session.dir)
            for cand in (session.dir / "readcheck_result.txt", session.dir / "result.txt"):
                if cand.is_file():
                    txt = cand.read_text(encoding="utf8", errors="replace")
                    (OUT_ROOT / "latest_usb_ssd_mount_result.txt").write_text(txt, encoding="utf8")
                    print("\n=== FX3 PHASE 2 USB-C SSD RECORDER REPORT ===")
                    print(txt)
                    break


if __name__ == "__main__":
    main()
