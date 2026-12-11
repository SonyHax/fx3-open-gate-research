#!/usr/bin/env python3
"""Guarded USB service-mode runner for FX3 7.02 permanent open-gate install, uninstall, and status.

Requires a local clone of ArcaneLantern/fx3-open-gate-test (with its Python USB venv) at:
  - $FX3_KIT_DIR, or
  - ../fx3-open-gate-test (sibling directory next to this repo).
"""
from __future__ import annotations
import argparse
import hashlib
import json
import os
import platform
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent


def find_kit_tests() -> Path:
    env = os.environ.get("FX3_KIT_DIR")
    candidates = []
    if env:
        candidates.append(Path(env))
    candidates.extend([
        REPO.parent / "fx3-open-gate-test",
        REPO / "fx3-open-gate-test",
    ])
    for root in candidates:
        tests = root / "windows" / "tools" / "camera_tests"
        if (tests / "CT6_memory_read_check" / "fx3_run.py").is_file():
            return tests
    raise SystemExit(
        "Could not locate ArcaneLantern/fx3-open-gate-test (windows/tools/camera_tests/CT6_memory_read_check/fx3_run.py).\n"
        "Clone it beside this repo or set FX3_KIT_DIR=/path/to/fx3-open-gate-test"
    )


KIT = find_kit_tests()
CT6 = KIT / "CT6_memory_read_check"
sys.path.insert(0, str(KIT / "CT1_usb_first_contact"))
sys.path.insert(0, str(CT6))
sys.path.insert(0, str(CT6 / "helper"))
sys.path.insert(0, str(CT6 / "helper_fx3"))

import ct1_common as c  # noqa: E402
import ct6_level1_run as R  # noqa: E402
import fx3_run as FX  # noqa: E402

FIRMWARE = "7.02"
INSTALL_LIB = HERE / "libJit_fx3_install.so"
INSTALL_SHA256 = "3067b02517f8bad8ffe3874320bfced4f2450923a6b48faaf49d3170bb715adb"
UNINSTALL_LIB = HERE / "libJit_fx3_uninstall.so"
UNINSTALL_SHA256 = "2a64b70e3a290af596658d2fd4795503ab0b59469966e25b2e354c662165d5d1"
STATUS_LIB = HERE / "libJit_fx3_status.so"
STATUS_SHA256 = "d934f25a5189fd01b8d452562886684053c2ed0f31b236b84f21ea8c70c74a2a"
DEVINFO = CT6 / "helper_fx3" / "DeviceInfo.xml"
OUT_ROOT = HERE / "out"


def make_checker(mode: str):
    want_hdr = {
        "install": "readcheck 1 level 96",
        "uninstall": "readcheck 1 level 97",
        "status": "readcheck 1 level 95",
        "logo": "readcheck 1 level 95",
    }[mode]
    want_out = {
        "install": "OUTCOME: PERMANENT_INSTALL_DONE",
        "uninstall": "OUTCOME: PERMANENT_UNINSTALL_DONE",
        "status": "OUTCOME: STATUS_CHECK_DONE",
        "logo": "OUTCOME: LOGO_DONE",
    }[mode]

    def check_result(data):
        text = data.decode("utf8", "replace")
        lines = text.split("\n")
        problems = [ln for ln in lines if ln.startswith("!!")]
        return {
            "bytes": len(data),
            "sha256": hashlib.sha256(data).hexdigest(),
            "header_ok": lines[0].startswith(want_hdr),
            "euid": "0",
            "sections": [ln for ln in lines if ln.startswith("== ")],
            "problems": len(problems),
            "complete": any(ln.startswith("== done") for ln in lines[-3:]),
            "done": want_out in text,
        }

    return check_result


def make_canned(mode: str):
    hdr = {
        "install": "readcheck 1 level 96",
        "uninstall": "readcheck 1 level 97",
        "status": "readcheck 1 level 95",
        "logo": "readcheck 1 level 95",
    }[mode]
    out = {
        "install": "OUTCOME: PERMANENT_INSTALL_DONE",
        "uninstall": "OUTCOME: PERMANENT_UNINSTALL_DONE (100% stock)",
        "status": "OUTCOME: STATUS_CHECK_DONE",
        "logo": "OUTCOME: LOGO_DONE",
    }[mode]

    def run_helper(_data):
        text = f"{hdr}\neuid 0\n== FX3 7.02 Guarded Deploy ==\n{out}\n== done, bytes written before this line: 100\n"
        return text.encode(), "canned"

    return run_helper


_orig_make_sim = R.make_sim


def make_sim(lib, files=None, fault=None):
    sim = _orig_make_sim(lib, files, fault)
    if "/usr/share/pmbp/DeviceInfo.xml" not in (files or {}):
        sim.fs["/usr/share/pmbp/DeviceInfo.xml"] = DEVINFO.read_bytes()
    return sim


def latest_result_sha():
    candidates = []
    for root in (OUT_ROOT, KIT.parent.parent / "camera_private"):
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


def configure(mode: str, logo_lib: Path | None = None):
    R.LEVEL = {"install": 196, "uninstall": 197, "status": 195, "logo": 195}[mode]
    R.DESIGN = f"fx3_permanent_{mode}"
    if mode == "logo":
        if not logo_lib or not logo_lib.is_file():
            raise SystemExit(f"logo mode requires an existing --logo-lib file (got {logo_lib})")
        lsha = hashlib.sha256(logo_lib.read_bytes()).hexdigest()
        R.LIB = logo_lib
        R.LIB_SHA256 = lsha
        R.KNOWN_LIBS = {
            INSTALL_SHA256: "fx3_permanent_install",
            UNINSTALL_SHA256: "fx3_permanent_uninstall",
            STATUS_SHA256: "fx3_permanent_status",
            lsha: "fx3_permanent_logo",
        }
    else:
        R.LIB = {"install": INSTALL_LIB, "uninstall": UNINSTALL_LIB, "status": STATUS_LIB}[mode]
        R.LIB_SHA256 = {"install": INSTALL_SHA256, "uninstall": UNINSTALL_SHA256, "status": STATUS_SHA256}[mode]
        R.KNOWN_LIBS = {
            INSTALL_SHA256: "fx3_permanent_install",
            UNINSTALL_SHA256: "fx3_permanent_uninstall",
            STATUS_SHA256: "fx3_permanent_status",
        }
    R.check_result = make_checker(mode)
    R.known_answer = FX.known_answer
    R.run_helper = make_canned(mode)
    R.make_sim = make_sim
    c.EXPECTED_FIRMWARE = FIRMWARE
    OUT_ROOT.mkdir(parents=True, exist_ok=True)
    c.PRIVATE_ROOT = OUT_ROOT
    return R.library()


def selftest(mode: str, lib: bytes):
    W, D = "SET_FILE2", "FILE_DELETE2"
    s, sim, stopped = R.simulate(lib, R.body_run)
    assert not stopped and not sim.unexpected and R.sent(s).count(W) == 1 and R.sent(s).count(D) == 1
    assert "/tmp/jiritsu/libJit.so" not in sim.fs and sim.loads == 1
    assert s.results["ct6"]["result"]["header_ok"] and s.results["ct6"]["result"]["done"]
    assert len(R.refusals(lib)) == 15
    print(f"PASS  simulated FX3 {mode} + 15/15 USB safety refusals passed")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", choices=("install", "uninstall", "status", "logo"))
    ap.add_argument("--logo-lib", type=Path, default=None)
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--go", action="store_true")
    a = ap.parse_args()
    lib = configure(a.mode, a.logo_lib)
    selftest(a.mode, lib)
    if a.selftest or not a.go:
        return
    R.CLEAR_SHA = latest_result_sha()
    import ct1_stage2_service as service

    tag = f"fx3_permanent_{a.mode}"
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
                    (OUT_ROOT / f"latest_{a.mode}_result.txt").write_text(txt, encoding="utf8")
                    print(f"\n=== FX3 PERMANENT {a.mode.upper()} REPORT ===")
                    print(txt)
                    break


if __name__ == "__main__":
    main()
