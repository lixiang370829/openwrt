DEVICE_VARS += UBOOT

include common.mk

define Build/imx-sdcard-imx-uboot
	$(Build/imx-combined-image-prepare)

	$(Build/imx-combined-image)
	dd if=$(STAGING_DIR_IMAGE)/$(UBOOT)-u-boot-dtb.imx of=$@ bs=1024 seek=1 conv=notrunc

	$(Build/imx-combined-image-clean)
endef

define Device/Default
  PROFILES := Default
  FILESYSTEMS := squashfs ext4
  KERNEL_INSTALL := 1
  KERNEL_SUFFIX := -uImage
  KERNEL_NAME := zImage
  KERNEL := kernel-bin | uImage none
  KERNEL_LOADADDR := 0x80008000
  DTS_DIR := $(DTS_DIR)/nxp/imx
  IMAGES :=
endef

define Device/alientek_imx6ull-mini
  DEVICE_VENDOR := ALIENTEK
  DEVICE_MODEL := i.MX6ULL Mini
  UBOOT := mx6ull_alientek_mini
  DEVICE_DTS := imx6ull-alientek-mini
  DEVICE_PACKAGES := kmod-can kmod-can-flexcan kmod-can-raw kmod-leds-gpio \
	kmod-gpio-button-hotplug kmod-usb-chipidea2 kmod-usb-storage \
	kmod-usb-net-rtl8152 kobs-ng
  KERNEL := kernel-bin | fit none $$(KDIR)/image-$$(firstword $$(DEVICE_DTS)).dtb
  DEVICE_DTS_LOADADDR := 0x83000000
  KERNEL_IN_UBI := 1
  PAGESIZE := 2048
  BLOCKSIZE := 128k
  SUBPAGESIZE := 2048
  FILESYSTEMS := squashfs
  IMAGES := combined.bin nand-factory.ubi sysupgrade.bin
  IMAGE/combined.bin := append-rootfs | pad-extra 128k | imx-sdcard-imx-uboot
  IMAGE/nand-factory.ubi := append-ubi
  IMAGE/sysupgrade.bin := sysupgrade-tar | append-metadata
endef
TARGET_DEVICES += alientek_imx6ull-mini

define Device/technexion_imx7d-pico-pi
  DEVICE_VENDOR := TechNexion
  DEVICE_MODEL := PICO-PI-IMX7D
  UBOOT := pico-pi-imx7d
  DEVICE_DTS := imx7d-pico-pi
  DEVICE_PACKAGES := kmod-sound-core kmod-sound-soc-imx kmod-sound-soc-imx-sgtl5000 \
	kmod-can kmod-can-flexcan kmod-can-raw kmod-leds-gpio \
	kmod-input-touchscreen-edt-ft5x06 kmod-usb-hid kmod-btsdio \
	kmod-brcmfmac brcmfmac-firmware-4339-sdio cypress-nvram-4339-sdio
  FILESYSTEMS := squashfs
  IMAGES := combined.bin sysupgrade.bin
  IMAGE/combined.bin := append-rootfs | pad-extra 128k | imx-sdcard-raw-uboot
  IMAGE/sysupgrade.bin := sysupgrade-tar | append-metadata
endef
TARGET_DEVICES += technexion_imx7d-pico-pi
