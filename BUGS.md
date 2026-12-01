# Known bugs carried over from MimiBoot-Mu 3.0.0

Found in a code study of MimiBoot-Mu (commit 621e364) before the port. They are
kept as-is while Slyvixen reaches parity with that code: every step of the port
is checked against byte-identical binaries, and a fix would break that check.
Each one gets fixed after parity, together with a regression test.

"Reproduced" means a host-simulator test showed it; "from reading" means it was
found by reading the code only.

## Reproduced

1. **FIXED: MCUboot security counter taken from the unprotected TLV area** (high)
   `kernel/formats.c` `walk()` read `TLV_SEC_CNT` from both TLV areas, and the
   unprotected one won. The image hash and signature cover only the header,
   the image and the protected TLVs. A validly signed old image with an extra
   unprotected SEC_CNT booted below the rollback floor (also with signatures
   required). Once confirmed, it raised the protected floor store to the forged
   value, which can't be lowered. Same class as MCUboot's CVE-2024-32883.
   Now only the protected area's counter counts; `tests/test_profile.c`
   checks all three placements in every profile with MCUboot images.

2. **FIXED: Golden version floor not re-checked once the log knows the image**
   `golden_too_old()` (`kernel/policy.c`) runs only in `reconcile()` for images
   the log hasn't seen; `admit()` never checks golden against the protected
   golden floor. A log record (app-writable) that marked an older golden image
   NEW booted it. `admit()` now refuses a golden image below the protected
   floor on every boot (test: a forged log record in `tests/test_mimiboot.c`).

3. **FIXED: An SMP upload could erase the active, confirmed image**
   `proto/smp.c` `image_erase()` refused the active GOOD slot, but
   `image_upload()` with `"image": N` naming that slot erased it on the first
   chunk. Uploads now refuse it too, unless the board has a single slot (that
   layout replaces the image in place). Test: `smp_upload_to_a`.

4. **FIXED: Out-of-bounds read in SMP erase**
   `proto/smp.c` indexed `log->cur.slot[slot]` before `slot_ok_for_writes()`
   range-checked `slot` (UBSan: index 255 out of bounds with `"slot": 255` on a
   fresh log). The range check comes first now. Test: `smp_erase_255` on a fresh
   board; `tests/run.py` runs the host tests under ASan + UBSan on Linux.

5. **FIXED: CFG_SIGNED cost 4 Ed25519 verifications per config load**
   `state/config.c` `sly_config_load()` calls `newest()` twice, and each call
   verifies both copies' signatures. At the F103's measured 13.2 s per
   Ed25519 check, that is close to a minute per boot. Now the copies' CRCs
   are checked first and only the newer copy's signature (the older one's only
   if that fails), in one pass: one check per load (`tests/test_auth.c`).

## From reading

6. **FIXED: MCUboot RAM-load images could never boot** `kernel/policy.c` `stage_ram()`
   hashes the copied payload and compares it with the MCUboot digest, which
   covers header + image + protected TLVs. They never matched, and the image was
   marked "bad hash" (failed closed). Now the copy is hashed with the header and
   TLVs from flash around it, as the digest defines (`tests/test_profile.c`).

7. **FIXED: Console unlock challenge could repeat on chips without a hardware RNG**
   (`console/console.c` `make_nonce`, every chip but nRF) The nonce is built
   from the boot count, a session counter and milliseconds since reset. The
   boot count doesn't change while the board sits at the console, so a
   recorded unlock can be replayed after a reset at the same millisecond.
   docs/SECURITY.md says an attacker would first need to reset the boot log.
   Now, without a hardware RNG, a challenge first writes a log record and mixes
   in its sequence number, which only grows: no challenge comes back after a
   reset. If the record can't be written there is no challenge (`tests/test_auth.c`).

8. **FIXED (not run on hardware): nRF watchdog not fed during signature and hash checks**
   The nRF WDT survives a soft reset. The bootloader feeds it at start, in the
   break-in loop, in getc and during erases, but not during long checks. With
   a short app watchdog, `sly_client_reboot()` could turn into a watchdog reset
   that the crash-loop guard counts. The watchdog class has a `feed` now; the
   kernel calls it per 256 bytes hashed and before each signature check, on
   every Cortex-M part (STM32 and SAM D watchdogs can't be stopped either) and
   in stage 0. Host-tested (the simulator counts feeds); not run on an nRF.

9. **FIXED: An AVR build too big for its boot section failed at link time, not with the
   configurator's message** (`tools/mu/avr.py`). With SPM_API the measuring link
   already places `.mu_api` at FLASHEND-7, so a build that can't fit (the
   ATmega168's staged-update build: 2052 B for a 2048 B maximum) stops with
   "section .mu_api overlaps section .text" instead of "doesn't fit the largest
   boot section". The measuring link no longer pins the table; the build now says
   "2052 bytes don't fit the largest boot section (2048)". AVR images unchanged.

## Documentation (all fixed)

- docs/ZEPHYR-FREERTOS.md and the IMG_MCUBOOT help said SMP uploads aren't
  supported; they are (`proto/smp.c`, CONFIG_SMP).
- `include/sly/kernel.h` mentioned watch/graphics files that don't exist.
- tests/build.sh was stale; its kernel list now comes from the Kbuild files.
