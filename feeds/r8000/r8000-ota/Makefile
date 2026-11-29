include $(TOPDIR)/rules.mk

PKG_NAME:=r8000-ota
PKG_VERSION:=1
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-only
PKG_MAINTAINER:=Myles Liu <lyx981mike@gmail.com>

include $(INCLUDE_DIR)/package.mk

define Package/r8000-ota
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=Firmware updates from GitHub releases (Netgear R8000)
  DEPENDS:=@TARGET_bcm53xx_generic_DEVICE_netgear_r8000 \
	+curl +ca-bundle +usign +jsonfilter +ucode +ucode-mod-fs
  PKGARCH:=all
endef

define Package/r8000-ota/description
  Looks up the newest GitHub release of the repository that built the
  image, verifies its checksums (and usign signature when signed), checks
  image compatibility with sysupgrade -T, and flashes it while keeping
  configuration.
endef

define Package/r8000-ota/conffiles
/etc/config/r8000-ota
endef

define Build/Compile
endef

define Package/r8000-ota/install
	$(INSTALL_DIR) $(1)/usr/sbin $(1)/etc/config $(1)/usr/share/r8000-ota $(1)/lib/upgrade/keep.d
	$(INSTALL_BIN) ./files/r8000-ota $(1)/usr/sbin/r8000-ota
	$(INSTALL_CONF) ./files/r8000-ota.config $(1)/etc/config/r8000-ota
	$(INSTALL_DATA) ./files/details.uc $(1)/usr/share/r8000-ota/details.uc
	$(INSTALL_DATA) ./files/r8000-ota.keep $(1)/lib/upgrade/keep.d/r8000-ota
endef

$(eval $(call BuildPackage,r8000-ota))
