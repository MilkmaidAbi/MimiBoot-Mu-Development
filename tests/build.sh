#!/bin/sh
# Build and run the host tests (any C11 compiler: gcc, clang, MSYS2 ucrt64 gcc).
# The same as tests/run.py's first half. Needs python (the signed test vectors are
# made with mbtool's own code; the kernel's sources come from the Kbuild files).
set -e
cd "$(dirname "$0")/.."
CC=${CC:-gcc}
OUT=${OUT:-tests/mimiboot_tests}
PYTHON=${PYTHON:-python3}
$PYTHON tests/gen_signed.py > tests/gen_signed.h
KERNEL=$($PYTHON tools/mu/kbuild.py boot KERNEL_FULL --format make)
$CC -std=c11 -O1 -g -Wall -Wextra -Werror -Wno-misleading-indentation -I. -Iinclude \
    -DCONFIG_ECDSA=1 -DCONFIG_SMP=1 -DCONFIG_ENCRYPTED_IMAGES=1 -DCONFIG_BOOT_RECORD=1 -DCONFIG_LMS=1 \
    $KERNEL client/sly_client.c client/sly_ctl.c \
    tests/sim_port.c tests/test_crypto.c tests/test_mimiboot.c -o "$OUT"
"./$OUT"
