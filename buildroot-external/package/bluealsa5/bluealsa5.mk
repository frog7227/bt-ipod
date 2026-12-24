################################################################################
#
# bluealsa5
#
################################################################################

BLUEALSA5_VERSION = 5.0.0
BLUEALSA5_SITE = $(call github,arkq,bluez-alsa,v$(BLUEALSA5_VERSION))
BLUEALSA5_LICENSE = MIT
BLUEALSA5_LICENSE_FILES = LICENSE
BLUEALSA5_DEPENDENCIES = alsa-lib bluez5_utils fdk-aac host-pkgconf libglib2 \
	libopenaptx libsamplerate sbc
# git repo, no configure
BLUEALSA5_AUTORECONF = YES

# Buildroot's libtool takes -static literally, and would link everything
# statically. The internal libraries are static anyway.
define BLUEALSA5_NO_STATIC
	find $(@D) -name Makefile.am -exec $(SED) 's/^\([[:space:]]*\)-static$$/\1$$(NULL)/' {} +
endef
BLUEALSA5_POST_PATCH_HOOKS += BLUEALSA5_NO_STATIC

BLUEALSA5_CONF_OPTS = \
	--with-dbusconfdir=/usr/share/dbus-1/system.d \
	--with-alsaplugindir=/usr/lib/alsa-lib \
	--with-alsaconfdir=/etc/alsa/conf.d \
	--enable-aplay \
	--with-libsamplerate \
	--enable-aac \
	--with-libopenaptx \
	--enable-aptx \
	--enable-aptx-hd \
	--disable-ctl \
	--disable-midi \
	--disable-systemd \
	--disable-manpages

$(eval $(autotools-package))
