include $(TOPDIR)/rules.mk

PKG_NAME:=spirit-level
PKG_VERSION:=1.0
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-or-later

include $(INCLUDE_DIR)/package.mk

define Package/spirit-level
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=Real-time digital spirit level (MPU6050 + ST7789V /dev/fb0)
  DEPENDS:=+kmod-iio-inv-mpu6050-i2c +kmod-fb-tft-st7789v
endef

define Package/spirit-level/description
  Real-time 240x240 digital spirit level using MPU6050 (Linux IIO)
  and ST7789V SPI TFT (/dev/fb0) with complementary filter and zeroing.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(TARGET_CC) $(TARGET_CFLAGS) -Wall -Wextra \
		-o $(PKG_BUILD_DIR)/spirit_level \
		$(PKG_BUILD_DIR)/spirit_level.c $(TARGET_LDFLAGS) -lm
endef

define Package/spirit-level/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/spirit_level $(1)/usr/bin/spirit_level
endef

$(eval $(call BuildPackage,spirit-level))
