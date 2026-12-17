include $(TOPDIR)/rules.mk

PKG_NAME:=ecnt-dmt-repatch
PKG_VERSION:=1.0
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-only

include $(INCLUDE_DIR)/package.mk

define Package/ecnt-dmt-repatch
  SECTION:=utils
  CATEGORY:=Utilities
  DEPENDS:=@(TARGET_econet_en751221||TARGET_econet_en751627) +liblzma
  TITLE:=EcoNet DMT runtime extractor and Linux 6.18 ELF repatcher
endef

define Package/ecnt-dmt-repatch/description
  Extracts tc3162_dmt.ko directly from the router's own factory SquashFS
  backup flash partition (LZMA1 or XZ) and repatches its ELF metadata and
  ABI symbols on-device to run cleanly against kmod-ecnt-dmt-shim.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(TARGET_CC) $(TARGET_CFLAGS) $(TARGET_CPPFLAGS) -Wall -Wextra -O2 \
		-o $(PKG_BUILD_DIR)/ecnt-dmt-repatch \
		$(PKG_BUILD_DIR)/ecnt_dmt_repatch.c \
		$(TARGET_LDFLAGS) -llzma
endef

define Package/ecnt-dmt-repatch/install
	$(INSTALL_DIR) $(1)/usr/sbin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/ecnt-dmt-repatch $(1)/usr/sbin/ecnt-dmt-repatch
endef

$(eval $(call BuildPackage,ecnt-dmt-repatch))
