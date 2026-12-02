# Rockchip RK3576 octa-core (4x A72 + 4x A53) 8GB LPDDR5 128GB eMMC MiniPCIe(PCIe0) USB3 HYM8563 AP6256 ES8388 RK628F
BOARD_NAME="CX-YH RK3576"
BOARD_VENDOR="cxdz"
BOARDFAMILY="rk35xx"
BOARD_MAINTAINER=""
INTRODUCED="2025"
BOOT_SOC="rk3576"
BOOTCONFIG="generic-rk3576_defconfig"
# vendor-next is the Rockchip 6.12 BSP: preserves full RK3576 MPP hardware video encode/decode
# (rkvdec2, rkvenc2 x2, jpegd/jpege, iep2, vdpp), RGA2 x2, and RKNPU.
KERNEL_TARGET="vendor-next"
KERNEL_TEST_TARGET="vendor-next"
FULL_DESKTOP="no"
BOOT_LOGO="no"
BOOT_FDT_FILE="rockchip/rk3576-cx-yh.dtb"
BOOT_SCENARIO="spl-blobs"
# Exact LPDDR5-2736MHz DDR blob verified on stock Android firmware and this board (Barycn JLC8GPB-SM6 8GB LPDDR5)
DDR_BLOB="rk35/rk3576_ddr_lp4_2112MHz_lp5_2736MHz_v1.09.bin"
BL31_BLOB="rk35/rk3576_bl31_v1.20.elf"
IMAGE_PARTITION_TABLE="gpt"
SERIALCON="ttyS0"

# Build the kernel with Clang 20 + LLD 20 + ThinLTO (scoped via KERNEL_COMPILER so it never leaks into rootfs chroot)
KERNEL_COMPILER="clang"
KERNEL_EXTRA_CFLAGS="-mtune=cortex-a72"

# Mainline U-Boot v2026.10 + Rockchip rkbin DDR v1.09 & BL31 v1.20 (boot_merger injects RK3576 boost)
function post_family_config__cx_yh_uboot() {
	display_alert "$BOARD" "Using mainline U-Boot v2026.10 + rkbin DDR v1.09 & BL31 v1.20 for $BOARD / $BRANCH" "info"

	declare -g BOOTSOURCE="https://github.com/u-boot/u-boot.git"
	declare -g BOOTBRANCH="tag:v2026.10"
	declare -g BOOTPATCHDIR="v2026.10"
	declare -g BOOTDELAY=1
	declare -g BOOTENV_FILE="cx-yh.txt"

	# boot_merger (uboot_custom_postprocess) builds idbloader.img with RK3576 FlashBoost + DDR v1.09 + SPL
	declare -g UBOOT_TARGET_MAP="BL31=${RKBIN_DIR}/${BL31_BLOB} ROCKCHIP_TPL=${RKBIN_DIR}/${DDR_BLOB};;idbloader.img u-boot.itb"

	unset write_uboot_platform write_uboot_platform_mtd

	function write_uboot_platform() {
		dd "if=$1/idbloader.img" "of=$2" seek=64 conv=notrunc status=none
		dd "if=$1/u-boot.itb" "of=$2" seek=16384 conv=notrunc status=none
	}
}

# Boot eMMC (mmc0) first, then SD/USB/NVMe/SCSI
function pre_config_uboot_target__cx_yh_boot_order() {
	declare -a rockchip_uboot_targets=("mmc0" "mmc1" "usb" "nvme" "scsi" "pxe" "dhcp")
	display_alert "u-boot for ${BOARD}/${BRANCH}" "u-boot: adjust boot order to '${rockchip_uboot_targets[*]}'" "info"
	sed -i -e "s/#define BOOT_TARGETS.*/#define BOOT_TARGETS \"${rockchip_uboot_targets[*]}\"/" include/configs/rockchip-common.h
	regular_git diff -u include/configs/rockchip-common.h || true
}

function post_config_uboot_target__cx_yh_features() {
	display_alert "$BOARD" "u-boot: set default FDT and enable external TPL, storage, USB and debug commands" "info"
	run_host_command_logged scripts/config --set-str CONFIG_DEFAULT_FDT_FILE "rockchip/rk3576-cx-yh.dtb"
	local opt
	for opt in ROCKCHIP_EXTERNAL_TPL \
		CMD_EXT4_WRITE FAT_WRITE CMD_I2C CMD_POWEROFF CMD_BOOTMENU \
		CMD_USB USB_XHCI_HCD USB_XHCI_DWC3 USB_STORAGE \
		CMD_NVME CMD_SCSI CMD_HASH DM_RNG RNG_ROCKCHIP CMD_RNG CMD_EFICONFIG; do
		run_host_command_logged scripts/config --enable "CONFIG_${opt}"
	done
}

# Pin LLVM/Clang kernel toolchain strictly to LLVM 20 (/usr/lib/llvm-20/bin)
function kernel_make_config__cx_yh_clang20() {
	[[ -x /usr/lib/llvm-20/bin/clang ]] || exit_with_error "$BOARD" "clang-20 not found in /usr/lib/llvm-20/bin"
	local i
	for i in "${!common_make_envs[@]}"; do
		if [[ "${common_make_envs[$i]}" == PATH=* ]]; then
			local val="${common_make_envs[$i]#PATH=}"
			val="${val#\'}"
			val="${val%\'}"
			common_make_envs[$i]="PATH=\'/usr/lib/llvm-20/bin:${val}\'"
		fi
	done
}

# Kernel configuration on top of linux-rk35xx-vendor-next.config:
#  - Clang 20 + LLD 20 ThinLTO + -O2 (-mtune=cortex-a72) + RELR relocations
#  - Headless multimedia & AI: RK3576 MPP video codecs, RGA2, IEP, VDPP, RKNPU kept enabled
#  - GPU & display drivers (Mali, DRM_ROCKCHIP, DW_HDMI, RK628) disabled (ported in DTS as disabled)
#  - Onboard Wi-Fi (AP6256), BT (AP6256/UART4), and Audio (ES8388/SAI1/SPDIF) built as modules
#    and blacklisted in /etc/modprobe.d/blacklist-cx-yh.conf so they are disabled in OS by default
#  - USB 2.5G LAN (RTL8152/RTL8156) built-in for reliable network bringup; MiniPCIe PCIe0 enabled
#  - All hardening, randomization, speculation mitigations, and runtime sanity overhead disabled
function custom_kernel_config__cx_yh() {
	display_alert "$BOARD" "Clang-20 ThinLTO + -O2, MPP/RGA/NPU on, GPU/display/mitigations/hardening off" "info"

	# Clang ThinLTO + speed optimization (-O2) + compact RELR relocations
	kernel_config_force_n "LTO_NONE" "LTO_CLANG_FULL" "CC_OPTIMIZE_FOR_SIZE"
	opts_y+=("LTO_CLANG_THIN" "CC_OPTIMIZE_FOR_PERFORMANCE" "RELR")

	# Core board hardware, storage, MiniPCIe, USB3 2.5G LAN, RTC, IR, hardware video codecs & NPU
	opts_y+=("CPU_RK3576" "ROCKCHIP_OPP" "ROCKCHIP_PVTM"
		"MFD_RK806_I2C" "REGULATOR_RK806" "PINCTRL_RK806"
		"RTC_DRV_HYM8563"
		"PCIE_ROCKCHIP_DW_HOST"
		"USB_RTL8152"
		"NET_VENDOR_INTEL" "IGC"
		"ROCKCHIP_MPP_SERVICE" "ROCKCHIP_MPP_RKVDEC2" "ROCKCHIP_MPP_RKVENC2"
		"ROCKCHIP_MPP_JPGDEC" "ROCKCHIP_MPP_JPGENC" "ROCKCHIP_MPP_IEP2"
		"ROCKCHIP_MPP_VDPP" "ROCKCHIP_MPP_AV1DEC"
		"ROCKCHIP_MULTI_RGA" "IEP" "ROCKCHIP_RKNPU"
		"ROCKCHIP_REMOTECTL" "ROCKCHIP_REMOTECTL_PWM")

	# Wi-Fi (AP6256 brcmfmac), BT (hci_uart BCM), and Audio (ES8388/SAI1/multicodecs/SPDIF) as modules
	# so they are fully ported yet cleanly disabled in OS via /etc/modprobe.d/blacklist-cx-yh.conf
	kernel_config_force_n "BCMDHD" "BCMDHD_PCIE" "BCMDHD_SDIO" "SND_SOC_ES8328_I2C"
	kernel_config_force_n "SND_SOC_ES8323" "SND_SOC_ROCKCHIP_SAI" "SND_SOC_ROCKCHIP_MULTICODECS" \
		"SND_SOC_ROCKCHIP_SPDIF" "SND_SOC_ROCKCHIP_HDMI"
	opts_y+=("BRCMFMAC_SDIO" "BT_HCIUART_BCM")
	opts_m+=("BRCMFMAC" "BT_HCIUART"
		"SND_SOC_ES8323" "SND_SOC_ROCKCHIP_SAI" "SND_SOC_ROCKCHIP_MULTICODECS"
		"SND_SOC_ROCKCHIP_SPDIF" "SND_SOC_ROCKCHIP_HDMI")

	# Disable GPU and display/bridge drivers (ported in DTS as disabled; core DRM kept for RKNPU GEM)
	kernel_config_force_n "MALI_MIDGARD" "MALI_VALHALL" "MALI_BIFROST" \
		"MALI_DEBUG" "MALI_VALHALL_DEBUG" \
		"DRM_PANFROST" "DRM_PANTHOR" \
		"DRM_ROCKCHIP" "ROCKCHIP_DW_HDMI" "ROCKCHIP_DW_HDMI_QP" \
		"DRM_DW_HDMI_I2S_AUDIO" "DRM_DW_HDMI_CEC" \
		"RK628_MISC" "RK628_MISC_HDMITX"

	# LED core, drivers and common triggers
	opts_y+=("NEW_LEDS" "LEDS_CLASS" "LEDS_TRIGGERS" "LEDS_GPIO" "LEDS_PWM")
	opts_m+=("LEDS_CLASS_MULTICOLOR" "LEDS_USER")
	opts_y+=("LEDS_TRIGGER_TIMER" "LEDS_TRIGGER_ONESHOT" "LEDS_TRIGGER_HEARTBEAT" "LEDS_TRIGGER_DEFAULT_ON"
		"LEDS_TRIGGER_ACTIVITY" "LEDS_TRIGGER_CPU" "LEDS_TRIGGER_DISK" "LEDS_TRIGGER_MTD" "LEDS_TRIGGER_GPIO"
		"LEDS_TRIGGER_NETDEV" "LEDS_TRIGGER_TTY" "LEDS_TRIGGER_PANIC" "LEDS_TRIGGER_TRANSIENT"
		"LEDS_TRIGGER_PATTERN" "LEDS_TRIGGER_BACKLIGHT" "LEDS_TRIGGER_CAMERA" "LEDS_TRIGGER_INPUT_EVENTS")
	opts_y+=("LED_TRIGGER_PHY" "USB_LED_TRIG" "USB_LEDS_TRIGGER_USBPORT" "INPUT_LEDS" "BT_LEDS" "RFKILL_LEDS")

	# Disable CPU speculation mitigations, KPTI, KASLR, software PAN, and unsupported ARMv8.3+/8.5+ PAC/BTI/MTE
	kernel_config_force_n "CPU_MITIGATIONS" "UNMAP_KERNEL_AT_EL0" "MITIGATE_SPECTRE_BRANCH_HISTORY" "ARM64_SW_TTBR0_PAN"
	kernel_config_force_n "RANDOMIZE_BASE" "RANDOMIZE_MODULE_REGION_FULL" "RANDOMIZE_KSTACK_OFFSET" "RANDOMIZE_KSTACK_OFFSET_DEFAULT"
	kernel_config_force_n "ARM64_PTR_AUTH" "ARM64_PTR_AUTH_KERNEL" "ARM64_BTI" "ARM64_BTI_KERNEL" "ARM64_MTE"
	# Avoid 4K page splitting of the linear map so large block TLB entries are used
	kernel_config_force_n "RODATA_FULL_DEFAULT_ENABLED"

	# Compiler & Clang hardening off
	kernel_config_force_n "STACKPROTECTOR" "STACKPROTECTOR_STRONG" "STACKPROTECTOR_PER_TASK"
	kernel_config_force_n "FORTIFY_SOURCE" "ZERO_CALL_USED_REGS" "UBSAN" "CFI_CLANG" "SHADOW_CALL_STACK"
	kernel_config_force_n "INIT_STACK_ALL_ZERO" "INIT_STACK_ALL_PATTERN"
	opts_y+=("INIT_STACK_NONE")

	# Heap, page allocator, and usercopy hardening / randomization off
	kernel_config_force_n "HARDENED_USERCOPY" "INIT_ON_ALLOC_DEFAULT_ON" "INIT_ON_FREE_DEFAULT_ON"
	kernel_config_force_n "SLAB_FREELIST_RANDOM" "SLAB_FREELIST_HARDENED" "SLAB_BUCKETS" "RANDOM_KMALLOC_CACHES"
	kernel_config_force_n "SHUFFLE_PAGE_ALLOCATOR" "PAGE_POISONING" "PAGE_TABLE_CHECK"

	# Runtime sanity checks, syscall auditing, and MAC LSM overhead off
	kernel_config_force_n "LIST_HARDENED" "DEBUG_LIST" "BUG_ON_DATA_CORRUPTION" "SCHED_STACK_END_CHECK" "KFENCE"
	kernel_config_force_n "AUDIT" "AUDITSYSCALL" "SECURITY_SELINUX" "SECURITY_APPARMOR" "BPF_LSM" \
		"SECURITY_YAMA" "SECURITY_LANDLOCK"
}

function post_family_tweaks_bsp__cx_yh() {
	: "${destination:?}"
	display_alert "$BOARD" "Installing Rockchip media rules, AP6256 firmware/NVRAM, blacklist and ttyS0 autologin" "info"

	install -d "${destination}/etc/udev/rules.d"
	install -m 644 "${SRC}/packages/bsp/rockchip/60-media.rules" \
		"${destination}/etc/udev/rules.d/60-media.rules"

	install -d "${destination}/lib/firmware/brcm"
	install -m 644 "${USERPATCHES_PATH}/packages/bsp/cx-yh/brcmfmac43456-sdio.cxdz,cx-yh.txt" \
		"${destination}/lib/firmware/brcm/brcmfmac43456-sdio.cxdz,cx-yh.txt"
	install -m 644 "${USERPATCHES_PATH}/packages/bsp/cx-yh/brcmfmac43456-sdio.cxdz,cx-yh.bin" \
		"${destination}/lib/firmware/brcm/brcmfmac43456-sdio.cxdz,cx-yh.bin"

	install -d "${destination}/etc/modprobe.d"
	install -m 644 "${USERPATCHES_PATH}/packages/bsp/cx-yh/blacklist-cx-yh.conf" \
		"${destination}/etc/modprobe.d/blacklist-cx-yh.conf"

	install -d "${destination}/etc/systemd/system/serial-getty@ttyS0.service.d"
	cat > "${destination}/etc/systemd/system/serial-getty@ttyS0.service.d/autologin.conf" <<-AUTOLOGIN
		[Service]
		ExecStart=
		ExecStart=-/sbin/agetty --autologin root --noclear --keep-baud 1500000,115200,57600,38400,9600 %I $TERM
	AUTOLOGIN
	chmod 644 "${destination}/etc/systemd/system/serial-getty@ttyS0.service.d/autologin.conf"
}

function post_family_tweaks__cx_yh_hold_packages() {
	display_alert "$BOARD" "Holding custom kernel, dtb and u-boot packages" "info"
	chroot_sdcard apt-mark hold "linux-image-${BRANCH}-${LINUXFAMILY}" "linux-dtb-${BRANCH}-${LINUXFAMILY}" "linux-u-boot-${BOARD}-${BRANCH}"
}

function post_family_tweaks__cx_yh_install_oc_overlay() {
	display_alert "$BOARD" "Compiling and installing RK3576 PVTPLL OC overlay" "info"
	install -d "${SDCARD}/boot/overlay-user"
	install -m 644 "${USERPATCHES_PATH}/packages/bsp/cx-yh/rk3576-opp-oc.dts" \
		"${SDCARD}/boot/rk3576-opp-oc.dts"
	dtc -@ -I dts -O dtb \
		-o "${SDCARD}/boot/overlay-user/rk3576-opp-oc.dtbo" \
		"${USERPATCHES_PATH}/packages/bsp/cx-yh/rk3576-opp-oc.dts"
	chmod 644 "${SDCARD}/boot/overlay-user/rk3576-opp-oc.dtbo"
}
