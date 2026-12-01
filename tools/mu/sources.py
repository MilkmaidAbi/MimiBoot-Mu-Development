"""The kernel's source files, in link order (one list for the builds, the host tests
and the fuzzers). Kbuild-style per-directory lists replace this once the build moves
to Kconfig."""

KERNEL = [
    "crypto/hash.c", "crypto/ed25519.c", "kernel/image.c", "state/bootlog.c", "state/config.c", "kernel/policy.c",
    "proto/recv.c", "console/console.c", "kernel/control.c", "state/grub.c", "kernel/formats.c", "state/store.c",
    "crypto/ecdsa.c", "kernel/stage0.c", "proto/smp.c", "crypto/enc.c", "crypto/lms.c", "kernel/mailbox.c",
]

# a two-stage build's stage 0: check stage-1 images, keep its records, start one
STAGE0 = ["crypto/hash.c", "crypto/ed25519.c", "kernel/image.c", "state/store.c", "crypto/ecdsa.c",
          "kernel/stage0.c", "crypto/lms.c"]
