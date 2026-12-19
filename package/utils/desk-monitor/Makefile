include $(TOPDIR)/rules.mk

PKG_NAME:=desk-monitor
PKG_VERSION:=1.0
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-or-later

include $(INCLUDE_DIR)/package.mk

define Package/desk-monitor
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=Braun-style desktop system monitor (ST7789V /dev/fb0 + MPU6050 tilt)
  DEPENDS:=+kmod-fb-tft-st7789v +kmod-iio-inv-mpu6050-i2c
endef

define Package/desk-monitor/description
  Dieter Rams / Braun inspired 240x240 desktop system monitor displaying
  IP address, CPU/ambient temperature, memory, live network speed chart,
  analog gauges and clock, with MPU6050 tilt-to-switch-page support.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(TARGET_CC) $(TARGET_CFLAGS) -Wall -Wextra \
		-o $(PKG_BUILD_DIR)/desk_monitor \
		$(PKG_BUILD_DIR)/desk_monitor.c $(TARGET_LDFLAGS) -lm
endef

define Package/desk-monitor/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/desk_monitor $(1)/usr/bin/desk_monitor
endef

$(eval $(call BuildPackage,desk-monitor))
