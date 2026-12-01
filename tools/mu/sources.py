"""The kernel's source files, in link order (one list for the builds, the host tests
and the fuzzers). Kbuild-style per-directory lists replace this once the build moves
to Kconfig."""

KERNEL = [
    "crypto/hash.c", "crypto/ed25519.c", "kernel/image.c", "state/bootlog.c", "state/config.c", "kernel/policy.c",
    "proto/recv.c", "console/console.c", "kernel/control.c", "state/grub.c", "kernel/formats.c", "state/store.c",
    "crypto/ecdsa.c", "kernel/stage0.c", "proto/smp.c", "crypto/enc.c", "crypto/lms.c", "kernel/mailbox.c",
    "kernel/platform.c",
]

# the micro kernel on megaAVR (built with -flto: splitting it into files costs no code space)
MICRO_AVR = [
    "arch/avr/head.S", "kernel/micro/micro.c", "proto/stk500.c", "arch/avr/boot.c", "drivers/flash/avr-spm.c",
    "drivers/serial/avr-usart.c", "drivers/timer/avr-timer1.c", "drivers/gpio/avr-led.c",
]

# a two-stage build's stage 0: check stage-1 images, keep its records, start one
STAGE0 = ["crypto/hash.c", "crypto/ed25519.c", "kernel/image.c", "state/store.c", "crypto/ecdsa.c",
          "kernel/stage0.c", "crypto/lms.c", "kernel/platform.c"]
