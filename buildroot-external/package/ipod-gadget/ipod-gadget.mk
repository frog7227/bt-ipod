################################################################################
#
# ipod-gadget
#
################################################################################

IPOD_GADGET_VERSION = local
IPOD_GADGET_SITE = $(BR2_EXTERNAL_IPODBT_PATH)/../ipod-gadget/gadget
IPOD_GADGET_SITE_METHOD = local
IPOD_GADGET_LICENSE = MIT

define IPOD_GADGET_LINUX_CONFIG_FIXUPS
	$(call KCONFIG_ENABLE_OPT,CONFIG_USB_GADGET)
	$(call KCONFIG_ENABLE_OPT,CONFIG_USB_LIBCOMPOSITE)
	$(call KCONFIG_ENABLE_OPT,CONFIG_USB_CONFIGFS)
	$(call KCONFIG_ENABLE_OPT,CONFIG_USB_CONFIGFS_MASS_STORAGE)
	$(call KCONFIG_ENABLE_OPT,CONFIG_SND)
	$(call KCONFIG_ENABLE_OPT,CONFIG_SND_PCM)
endef

$(eval $(kernel-module))
$(eval $(generic-package))
