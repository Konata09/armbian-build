# Centerm E720 (Phytium E2000Q 4-core ARMv8.0, 4GB RAM, 64GB eMMC, UEFI/ACPI)
declare -g BOARD_NAME="Centerm E720"
declare -g BOARD_VENDOR="centerm"
declare -g BOARDFAMILY="phytium-e2000"
declare -g BOARD_MAINTAINER=""
declare -g INTRODUCED="2024"
declare -g KERNEL_TARGET="current"
declare -g KERNEL_TEST_TARGET="current"
declare -g FULL_DESKTOP="no"
declare -g BOOT_LOGO="no"
declare -g IMAGE_PARTITION_TABLE="gpt"
declare -g SERIALCON="tty1"
declare -g UEFI_GRUB_TERMINAL="console"
declare -g UEFI_GRUB_TIMEOUT="3"
declare -g GRUB_CMDLINE_LINUX_DEFAULT="loglevel=4 mitigations=off"
declare -g BOARD_FIRMWARE_INSTALL=""

function post_family_tweaks__centerm_e720_hold_packages() {
	display_alert "$BOARD" "Holding custom kernel package" "info"
	chroot_sdcard apt-mark hold "linux-image-${BRANCH}-${LINUXFAMILY}" || true
}
