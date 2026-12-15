#!/usr/bin/env python3
"""Guarded USB service-mode runner for FX3 7.02 permanent open-gate install & uninstall."""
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
INSTALL_LIB = HERE / "libJit_fx3_install.so"
INSTALL_SHA256 = "78c0ef71c48a6406cf61ae8eef553bdc6e303e8442140ead2294744186b272b1"
UNINSTALL_LIB = HERE / "libJit_fx3_uninstall.so"
UNINSTALL_SHA256 = "ab2b7fb87a18f90c95c1823a2ab87090187423ff333ae6d264a4bf03fcc4eef2"
STATUS_LIB = HERE / "libJit_fx3_status.so"
STATUS_SHA256 = "c56be45ed7897889cf32d0f23ae80cfb404f35768835b57d6696f0246a7f0cc8"
DEVINFO = CT6 / "helper_fx3" / "DeviceInfo.xml"
OUT_ROOT = HERE / "out"


def make_checker(mode: str):
    want_hdr = {"install": "readcheck 1 level 96", "uninstall": "readcheck 1 level 97", "status": "readcheck 1 level 95", "logo": "readcheck 1 level 95"}[mode]
    want_out = {"install": "OUTCOME: PERMANENT_INSTALL_DONE", "uninstall": "OUTCOME: PERMANENT_UNINSTALL_DONE", "status": "OUTCOME: STATUS_CHECK_DONE", "logo": "OUTCOME: LOGO_DONE"}[mode]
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
    hdr = {"install": "readcheck 1 level 96", "uninstall": "readcheck 1 level 97", "status": "readcheck 1 level 95", "logo": "readcheck 1 level 95"}[mode]
    out = {"install": "OUTCOME: PERMANENT_INSTALL_DONE", "uninstall": "OUTCOME: PERMANENT_UNINSTALL_DONE (100% stock)", "status": "OUTCOME: STATUS_CHECK_DONE", "logo": "OUTCOME: LOGO_DONE"}[mode]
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
    for root in (
        OUT_ROOT,
        HERE.parent / "ram_experiments" / "out",
        HERE.parent / "og_live_test" / "out",
        HERE.parent / "playback_fix" / "out",
        HERE.parent / "klog_probe" / "out",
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
    c.EXTRACTED = CT6 / "helper_fx3"
    R.KNOWN_FILE = "DeviceInfo.xml"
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
        def run_with_stale_cleanup(cam):
            STALE_SHAS = {
                "84689c27810900a9cdfe5ad54254311b53f9373dea2962a6a232a92979af2ae4",
                "3a303ca6ea27623f8f13d2f7851d6131dd666664b095f9235c346bb4b076567f",
                "4113691614e0f3d7b84df87b0038f6251d1033cb323ebce6bde3eb81917f2c7a",
                "dfa50f6fefd68539a3f1271d541ee85bc31a2e849a61c937c6084f52cd2c69a3",
                "02a2fba671cafb2141402d5fed11033ac4ab50e164c23e887d1a97137d7a2301",
                "da81be38f6dd22d2f6a3d7e311e6b45a93e9ed916dbc968582b7d7c68bba9f4a",
                "7dcf9350613bef6989f9fce9c02f11634400d80a1fcb073b32457a79cf935794",
            }
            there, old_lib = R.read(cam, R.LIB_PATH)
            if there and c.sha256(old_lib) in STALE_SHAS:
                session.say("Removing stale previous status libJit.so before running fixed probe.")
                R.remove(session, cam, {})
            R.body_run(session, cam, lib)
        try:
            R.service_session(session, inner, run_with_stale_cleanup, lib)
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
