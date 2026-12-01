#!/bin/sh
# Build and run the host tests (any C11 compiler: gcc, clang, MSYS2 ucrt64 gcc).
# Needs python for the signed test vectors (made with mbtool's own code).
set -e
cd "$(dirname "$0")/.."
CC=${CC:-gcc}
OUT=${OUT:-tests/mimiboot_tests}
python tests/gen_signed.py > tests/gen_signed.h
$CC -std=c11 -O1 -g -Wall -Wextra -Werror -I. -Iinclude \
    crypto/hash.c crypto/ed25519.c kernel/image.c state/bootlog.c state/config.c kernel/policy.c \
    proto/recv.c console/console.c kernel/control.c state/grub.c kernel/formats.c state/store.c crypto/ecdsa.c kernel/stage0.c proto/smp.c crypto/enc.c client/sly_client.c \
    tests/sim_port.c tests/test_crypto.c tests/test_mimiboot.c -o "$OUT"
"./$OUT"
