# What build_qemu.sh compiles of QEMU's Arm devices: the MPS2 boards, one of which is AN521, and what the build needs.
CONFIG_MPS2=y
CONFIG_GENERIC_LOADER=y
CONFIG_ARM_GICV5=y
CONFIG_SEMIHOSTING=y
CONFIG_ARM_COMPATIBLE_SEMIHOSTING=y
