################################################################################
#
# rquake-quake
#
################################################################################

RQUAKE_QUAKE_VERSION = 0.1
RQUAKE_QUAKE_SITE = $(BR2_EXTERNAL_RASPBERRY_QUAKE_PATH)/../WinQuake
RQUAKE_QUAKE_SITE_METHOD = local
RQUAKE_QUAKE_LICENSE = GPL-2.0+
RQUAKE_QUAKE_LICENSE_FILES = gnu.txt
RQUAKE_QUAKE_DEPENDENCIES = libdrm alsa-lib host-pkgconf

# The engine, its licence and the platform layer live in different
# directories of the repository; bring them into the build directory.
define RQUAKE_QUAKE_COPY_PLATFORM
	rsync -a $(BR2_EXTERNAL_RASPBERRY_QUAKE_PATH)/../src/platform/ $(@D)/platform/
	rsync -a $(BR2_EXTERNAL_RASPBERRY_QUAKE_PATH)/../src/cd/ $(@D)/cd/
	cp $(BR2_EXTERNAL_RASPBERRY_QUAKE_PATH)/../gnu.txt $(@D)/gnu.txt
endef
RQUAKE_QUAKE_POST_RSYNC_HOOKS += RQUAKE_QUAKE_COPY_PLATFORM

# 'clean' first: the local source dir may hold objects built on the host.
define RQUAKE_QUAKE_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) -f Makefile.rquake clean
	$(TARGET_MAKE_ENV) $(TARGET_CONFIGURE_OPTS) \
		PKG_CONFIG="$(PKG_CONFIG_HOST_BINARY)" \
		$(MAKE) -C $(@D) -f Makefile.rquake VIDEO=drm \
		PLATFORM_DIR=$(@D)/platform CD_DIR=$(@D)/cd
endef

define RQUAKE_QUAKE_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/build-drm/rquake $(TARGET_DIR)/usr/games/rquake
	$(INSTALL) -D -m 0755 $(@D)/build-drm/rquake-cd $(TARGET_DIR)/usr/bin/rquake-cd
endef

$(eval $(generic-package))
