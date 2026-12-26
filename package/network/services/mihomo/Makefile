include $(TOPDIR)/rules.mk

PKG_NAME:=mihomo
PKG_VERSION:=1.19.36
PKG_RELEASE:=1

METACUBEXD_VERSION:=1.281.1

PKG_SOURCE:=mihomo-linux-armv7-v$(PKG_VERSION).gz
PKG_SOURCE_URL:=https://github.com/MetaCubeX/mihomo/releases/download/v$(PKG_VERSION)/
PKG_HASH:=e280af3d2ddec6b0d9d41d11c3369cd5e12104668750c1f044ec62375192df6c

PKG_UNPACK:=true
PKG_LICENSE:=GPL-3.0-only
PKG_MAINTAINER:=ALIENTEK i.MX6ULL OpenWrt Port

STRIP:=:
RSTRIP:=:

include $(INCLUDE_DIR)/package.mk

define Download/metacubexd
  FILE:=metacubexd-$(METACUBEXD_VERSION).tgz
  URL:=https://github.com/MetaCubeX/metacubexd/releases/download/v$(METACUBEXD_VERSION)/
  URL_FILE:=compressed-dist.tgz
  HASH:=fc9da9bdeebfad817584379cb955d38188417a961e3ba2f0a345de1cdf9b0b1e
endef
$(eval $(call Download,metacubexd))

define Package/mihomo
  SECTION:=net
  CATEGORY:=Network
  SUBMENU:=Web Servers/Proxies
  TITLE:=mihomo (Clash.Meta) proxy core with nftables TProxy & metacubexd
  URL:=https://github.com/MetaCubeX/mihomo
  DEPENDS:=@arm +ca-bundle +kmod-nft-tproxy +kmod-nft-socket +kmod-inet-diag +ip-tiny +curl
endef

define Package/mihomo/description
  Official prebuilt mihomo (Clash.Meta) ARMv7 core bundled with offline
  metacubexd Web UI, procd service with low-RAM tuning (GOMEMLIMIT/GOGC),
  and native OpenWrt 25.12 nftables TProxy transparent proxy scripts.
endef

define Package/mihomo/conffiles
/etc/config/mihomo
/etc/mihomo/config.yaml
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)/ui
	gzip -dc $(DL_DIR)/$(PKG_SOURCE) > $(PKG_BUILD_DIR)/mihomo
	chmod 0755 $(PKG_BUILD_DIR)/mihomo
	tar -xzf $(DL_DIR)/metacubexd-$(METACUBEXD_VERSION).tgz -C $(PKG_BUILD_DIR)/ui
endef

define Build/Configure
endef

define Build/Compile
endef

define Package/mihomo/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/mihomo $(1)/usr/bin/mihomo
	$(INSTALL_BIN) ./files/mihomo-ctl $(1)/usr/bin/mihomo-ctl

	$(INSTALL_DIR) $(1)/usr/libexec
	$(INSTALL_BIN) ./files/mihomo-tproxy.sh $(1)/usr/libexec/mihomo-tproxy.sh

	$(INSTALL_DIR) $(1)/etc/init.d
	$(INSTALL_BIN) ./files/mihomo.init $(1)/etc/init.d/mihomo

	$(INSTALL_DIR) $(1)/etc/config
	$(INSTALL_CONF) ./files/mihomo.config $(1)/etc/config/mihomo

	$(INSTALL_DIR) $(1)/etc/mihomo/ui
	$(INSTALL_CONF) ./files/config.yaml $(1)/etc/mihomo/config.yaml
	$(CP) $(PKG_BUILD_DIR)/ui/. $(1)/etc/mihomo/ui/
endef

$(eval $(call BuildPackage,mihomo))
