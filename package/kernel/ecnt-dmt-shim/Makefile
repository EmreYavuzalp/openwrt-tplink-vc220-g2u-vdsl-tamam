include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=ecnt-dmt-shim
PKG_RELEASE:=1

include $(INCLUDE_DIR)/package.mk

define KernelPackage/ecnt-dmt-shim
  SECTION:=kernel
  CATEGORY:=Kernel modules
  SUBMENU:=Network Devices
  DEPENDS:=@(TARGET_econet_en751221||TARGET_econet_en751627)
  TITLE:=EcoNet EN751221/EN751627 VDSL2/ADSL2+ DMT Open-Source ABI Shim
  FILES:=$(PKG_BUILD_DIR)/ecnt_dmt_shim.ko
  AUTOLOAD:=$(call AutoLoad,35,ecnt_dmt_shim)
endef

define KernelPackage/ecnt-dmt-shim/description
  Open-source Linux 6.18 ABI compatibility shim, GCC soft-fp exports, and
  kernel module metadata template (/usr/lib/ecnt-dmt/tmpl.ko) for loading the
  device's own factory tc3162_dmt.ko VDSL2/ADSL2+ DMT PHY driver at runtime.
  Contains zero proprietary binary code.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./ecnt_dmt_wrapper.c ./ecnt_softfp_exports.c ./ecnt_dmt_tmpl.c \
		./Kbuild ./build_softfp.sh $(PKG_BUILD_DIR)/
	TOOLCHAIN_BUILD_DIR="$(BUILD_DIR_TOOLCHAIN)" \
	GCC_BIN="$(TOOLCHAIN_DIR)/bin/$(TARGET_CROSS)gcc" \
	AR_BIN="$(TOOLCHAIN_DIR)/bin/$(TARGET_CROSS)ar" \
	LD_BIN="$(TOOLCHAIN_DIR)/bin/$(TARGET_CROSS)ld" \
		$(SHELL) $(PKG_BUILD_DIR)/build_softfp.sh \
		$(PKG_BUILD_DIR)/softfp_bundle.o
endef

define Build/Compile
	$(KERNEL_MAKE) M="$(PKG_BUILD_DIR)" modules
endef

define KernelPackage/ecnt-dmt-shim/install
	$(INSTALL_DIR) $(1)/usr/lib/ecnt-dmt
	$(INSTALL_DATA) $(PKG_BUILD_DIR)/tc3162_dmt.ko $(1)/usr/lib/ecnt-dmt/tmpl.ko
endef

$(eval $(call KernelPackage,ecnt-dmt-shim))
