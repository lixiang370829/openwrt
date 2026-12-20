include $(TOPDIR)/rules.mk

PKG_NAME:=dino3d
PKG_VERSION:=1.0
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-or-later

include $(INCLUDE_DIR)/package.mk

define Package/dino3d
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=Stardew-style 3D Chrome Dinosaur game (ST7789V + KEY0)
  DEPENDS:=+kmod-fb-tft-st7789v
endef

define Package/dino3d/description
  Cozy Stardew-Valley inspired 3D endless runner (Chrome Dinosaur 3D)
  rendered at 240x240 RGB565 on ST7789V /dev/fb0 and controlled by the
  on-board KEY0 button (GPIO1_IO18) with safe gpio-keys unbind/rebind.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(TARGET_CC) $(TARGET_CFLAGS) -O2 -Wall -Wextra \
		-o $(PKG_BUILD_DIR)/dino3d \
		$(PKG_BUILD_DIR)/dino3d.c $(TARGET_LDFLAGS) -lm
endef

define Package/dino3d/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/dino3d $(1)/usr/bin/dino3d
endef

$(eval $(call BuildPackage,dino3d))
