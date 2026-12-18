################################################################################
#
# Build the Raspberry Pi device-tree overlays (.dtbo) from the *kernel* source
# rather than taking prebuilt ones from the rpi-firmware package, so that the
# overlays always match the kernel we ship. We need this for the Touch
# Display 2 10.1" overlay (vc4-kms-dsi-ili79600-10-1inch), which is newer
# than the firmware snapshot Buildroot pins.
#
################################################################################

ifeq ($(BR2_PACKAGE_RPI_FIRMWARE)$(BR2_LINUX_KERNEL),yy)

define RQUAKE_LINUX_BUILD_OVERLAYS
	$(LINUX_MAKE_ENV) $(BR2_MAKE) $(LINUX_MAKE_FLAGS) -C $(@D) dtbs
endef
LINUX_POST_BUILD_HOOKS += RQUAKE_LINUX_BUILD_OVERLAYS

define RQUAKE_LINUX_INSTALL_OVERLAYS
	mkdir -p $(BINARIES_DIR)/rpi-firmware/overlays
	$(INSTALL) -m 0644 $(LINUX_ARCH_PATH)/boot/dts/overlays/*.dtbo \
		$(LINUX_ARCH_PATH)/boot/dts/overlays/overlay_map.dtb \
		$(BINARIES_DIR)/rpi-firmware/overlays/
endef
LINUX_POST_INSTALL_IMAGES_HOOKS += RQUAKE_LINUX_INSTALL_OVERLAYS

endif
