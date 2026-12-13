. /lib/imx.sh
. /lib/upgrade/nand.sh

RAMFS_COPY_BIN='blkid jffs2reset'

imx_is_nand_boot() {
	grep -q "ubi.mtd=" /proc/cmdline
}

enable_image_metadata_check() {
	case "$(board_name)" in
	alientek,imx6ull-mini|\
	technexion,imx7d-pico-pi)
		REQUIRE_IMAGE_METADATA=1
		;;
	esac
}
enable_image_metadata_check

platform_check_image() {
	local board=$(board_name)

	case "$board" in
	alientek,imx6ull-mini|\
	technexion,imx7d-pico-pi)
		return 0
		;;
	esac

	echo "Sysupgrade is not yet supported on $board."
	return 1
}

platform_do_upgrade() {
	local board=$(board_name)

	case "$board" in
	alientek,imx6ull-mini)
		if imx_is_nand_boot; then
			nand_do_upgrade "$1"
		else
			imx_sdcard_do_upgrade "$1"
		fi
		;;
	technexion,imx7d-pico-pi)
		imx_sdcard_do_upgrade "$1"
		;;
	esac
}

platform_copy_config() {
	local board=$(board_name)

	case "$board" in
	alientek,imx6ull-mini)
		if ! imx_is_nand_boot; then
			imx_sdcard_copy_config
		fi
		;;
	technexion,imx7d-pico-pi)
		imx_sdcard_copy_config
		;;
	esac
}

platform_pre_upgrade() {
	local board=$(board_name)

	case "$board" in
	alientek,imx6ull-mini)
		if ! imx_is_nand_boot; then
			imx_sdcard_pre_upgrade
		fi
		;;
	technexion,imx7d-pico-pi)
		imx_sdcard_pre_upgrade
		;;
	esac
}
