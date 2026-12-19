include $(TOPDIR)/rules.mk

PKG_NAME:=cube3d
PKG_VERSION:=1.0
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-or-later

include $(INCLUDE_DIR)/package.mk

define Package/cube3d
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=Retro phosphor-green CRT 3D attitude cube (MPU6050 + ST7789V)
  DEPENDS:=+kmod-fb-tft-st7789v +kmod-iio-inv-mpu6050-i2c
endef

define Package/cube3d/description
  Retro P31 phosphor-green CRT oscilloscope style 3D attitude cube
  driven in real time by MPU6050 6-axis IMU on a 240x240 /dev/fb0 screen.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(TARGET_CC) $(TARGET_CFLAGS) -Wall -Wextra \
		-o $(PKG_BUILD_DIR)/cube3d \
		$(PKG_BUILD_DIR)/cube3d.c $(TARGET_LDFLAGS) -lm
endef

define Package/cube3d/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/cube3d $(1)/usr/bin/cube3d
endef

$(eval $(call BuildPackage,cube3d))
