# What gets compiled. Each directory's Kbuild names its own files, per image:
#   boot-    the bootloader
#   stage0-  a two-stage build's stage 0 (TWO_STAGE)
#   client-  the library apps link to talk to the bootloader
# under the Kconfig symbols that need them (boot-$(CONFIG_SOC_STM32) += ...).
# tools/mu/kbuild.py reads them; the link order is the order they are met in.

subdir-y += arch kernel crypto state proto console client drivers soc boards
