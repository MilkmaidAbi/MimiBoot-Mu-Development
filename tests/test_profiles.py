#!/usr/bin/env python3
"""Build the Komorebi core under named feature profiles (-Werror) and smoke-boot each
in the simulator; check that invalid combinations refuse to compile."""
import os, shutil, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from mu import kbuild  # noqa: E402
KERNEL = kbuild.sources("boot", {"KERNEL_FULL"})     # the kernel alone, for the host
OFF_ALL = dict(CONSOLE=0, SHELL=0, SHELL_DIAG=0, RECV=0, CFG_FILE=0, GRUB=0, CONTROL=0, SIGNATURES=0, ANTI_ROLLBACK=0,
               RAM_IMAGES=0, HANDOFF=0, OS_HOOKS=0, CRASH_GUARD=0, TRIAL_WATCHDOG=0)
NO_TRIAL = dict(AB_TRIAL=0, TRIAL_WATCHDOG=0)
PROFILES = {
    "full": {},
    "full+formats": dict(IMG_MCUBOOT=1, IMG_RAW=1),
    "mcuboot+ecdsa": dict(IMG_MCUBOOT=1, ECDSA=1),
    "ecdsa-without-signatures": {**OFF_ALL, "ECDSA": 1},
    "minimal": OFF_ALL,
    "minimal+sig": {**OFF_ALL, "SIGNATURES": 1},
    "no-console": dict(CONSOLE=0, SHELL=0, SHELL_DIAG=0, RECV=0),
    "menu-only": dict(SHELL=0, SHELL_DIAG=0, RECV=0),
    "no-diagnostics": dict(SHELL_DIAG=0),
    "zephyr-only": {**OFF_ALL, "IMG_NATIVE": 0, "IMG_MCUBOOT": 1},
    "freertos-raw": {**OFF_ALL, "IMG_NATIVE": 0, "IMG_RAW": 1},
    "no-ab-trial": dict(**NO_TRIAL, IMG_MCUBOOT=1),
    "verify-once": dict(**NO_TRIAL, CONFIG_BOOT_VERIFY=1, CONFIG_MENU_SECS=3),
    "verify-never": dict(**NO_TRIAL, CONFIG_BOOT_VERIFY=2),
    "verify-once+mcuboot": dict(**NO_TRIAL, CONFIG_BOOT_VERIFY=1, IMG_MCUBOOT=1),
    "smp": dict(SMP=1, IMG_MCUBOOT=1),
    "smp-small-buffer": dict(SMP=1, CONFIG_SMP_BUF=256, SHELL_DIAG=0),
    "two-stage+smp": dict(TWO_STAGE=1, SMP=1),
    "encrypted+smp": dict(ENCRYPTED_IMAGES=1, SMP=1, IMG_MCUBOOT=1),
    "encrypted-without-ed25519": dict(ENCRYPTED_IMAGES=1, SIGNATURES=0, ECDSA=1),
    "boot-record": dict(BOOT_RECORD=1),
    "boot-record-minimal": {**OFF_ALL, "BOOT_RECORD": 1},
    "lms-only": {**OFF_ALL, "LMS": 1, "CONFIG_REQUIRE_SIGNATURE": 1},
    "lms+smp+ed25519": dict(LMS=1, SMP=1, ENCRYPTED_IMAGES=1),
    "lms-two-stage": dict(LMS=1, TWO_STAGE=1, SIGNATURES=0),
    "no-os-hooks": dict(OS_HOOKS=0),
    "os-hooks-no-control": dict(CONTROL=0),
    "os-hooks-minimal": {**OFF_ALL, "HANDOFF": 1, "OS_HOOKS": 1},
}
INVALID = {
    "recv-without-console": dict(CONSOLE=0, SHELL=0, SHELL_DIAG=0, RECV=1),
    "shell-without-console": dict(CONSOLE=0, RECV=0, SHELL_DIAG=0, SHELL=1),
    "recv-without-shell": dict(SHELL=0, SHELL_DIAG=0, RECV=1),
    "grub-without-cfg": dict(CFG_FILE=0, GRUB=1),
    "no-image-format": dict(IMG_NATIVE=0),
    "required-signature-hash-once": dict(CONFIG_REQUIRE_SIGNATURE=1, CONFIG_BOOT_VERIFY=1),
    "verify-out-of-range": dict(CONFIG_BOOT_VERIFY=7),
    "smp-without-recv": dict(SMP=1, RECV=0),
    "encrypted-without-recv": dict(ENCRYPTED_IMAGES=1, RECV=0),
    "required-signature-without-any": {**OFF_ALL, "CONFIG_REQUIRE_SIGNATURE": 1},
    "os-hooks-without-handoff": dict(HANDOFF=0, OS_HOOKS=1),
}


def compiler():
    return os.environ.get("HOST_CC") or shutil.which("gcc") or shutil.which("clang") or "gcc"


def build(name, feats, out, expect_ok=True):
    hdr = out / f"cfg_{name}.h"
    hdr.write_text("".join(f"#define {k if k.startswith('CONFIG_') else 'CONFIG_' + k} {v}\n" for k, v in feats.items()))
    exe = out / (f"profile_{name}" + (".exe" if os.name == "nt" else ""))
    src = list(KERNEL) + ["tests/sim_port.c", "tests/test_profile.c"]
    cmd = [compiler(), "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-misleading-indentation",
           "-D_CRT_SECURE_NO_WARNINGS", f'-DSLY_CONFIG_HEADER="{hdr.as_posix()}"', "-I.", "-Iinclude", *src, "-o", str(exe)]
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    if not expect_ok:
        msg = r.stderr + r.stdout
        return r.returncode != 0 and ("CONFIG_" in msg or "image format" in msg)
    if r.returncode:
        print(r.stdout + r.stderr)
        return None
    return exe


def main():
    out = Path(tempfile.mkdtemp(prefix="mu-profiles-"))
    bad = 0
    for name, feats in PROFILES.items():
        exe = build(name, feats, out)
        if not exe:
            print(f"[{name}] BUILD FAILED"); bad += 1; continue
        r = subprocess.run([str(exe)], cwd=ROOT, capture_output=True, text=True)
        last = r.stdout.strip().splitlines()[-1] if r.stdout.strip() else "(no output)"
        print(f"[{name}] {last}")
        if r.returncode:
            print(r.stdout); bad += 1
    for name, feats in INVALID.items():
        refused = build(name, feats, out, expect_ok=False)
        print(f"[invalid {name}] {'refused (good)' if refused else 'COMPILED - consistency check missing'}")
        bad += 0 if refused else 1
    shutil.rmtree(out, ignore_errors=True)
    print("profiles: " + ("PASS" if not bad else f"{bad} FAILED"))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
