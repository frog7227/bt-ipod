################################################################################
#
# ipod-bt
#
################################################################################

IPOD_BT_VERSION = local
IPOD_BT_SITE = $(BR2_EXTERNAL_IPODBT_PATH)/../ipod-bt
IPOD_BT_SITE_METHOD = local
IPOD_BT_GOMOD = ipodbt
IPOD_BT_LICENSE = MIT
IPOD_BT_LICENSE_FILES = iap/LICENSE
IPOD_BT_LDFLAGS = -s -w -X main.version=$(shell cat $(BR2_EXTERNAL_IPODBT_PATH)/../VERSION)
# no C in there
IPOD_BT_GO_ENV = CGO_ENABLED=0

$(eval $(golang-package))
