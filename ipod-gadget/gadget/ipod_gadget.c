#define pr_fmt(fmt) "ipod-gadget: " fmt

#include <linux/version.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/usb/composite.h>
#include <linux/usb/audio.h>
#include <linux/usb/ch9.h>
#include <linux/usb/gadget.h>
#include <linux/hid.h>
#include "ipod.h"



static bool only_ipod = false;
module_param(only_ipod, bool, 0);
MODULE_PARM_DESC(only_ipod, "Only ipod config");

static bool disable_audio = false;
module_param(disable_audio, bool, 0);
MODULE_PARM_DESC(disable_audio, "No audio intf");

static bool swap_configs = false;
module_param(swap_configs, bool, 0);
MODULE_PARM_DESC(swap_configs, "Present iPod USB config as #1");

static ushort product_id = 0;
module_param(product_id, ushort, 0);
MODULE_PARM_DESC(product_id, "Override USB Product ID");

static char *product = "iPod";
module_param(product, charp, 0);
MODULE_PARM_DESC(product, "USB product name");

static char *serial = "000A270012345678";
module_param(serial, charp, 0);
MODULE_PARM_DESC(serial, "USB serial number");

static bool high_speed = true;
module_param(high_speed, bool, 0);
MODULE_PARM_DESC(high_speed, "480 Mbit/s, like an iPod classic");

static bool log_usb = true;
module_param(log_usb, bool, 0);
MODULE_PARM_DESC(log_usb, "Log what the USB host asks for");

static struct usb_function_instance *fi_ms;
static struct usb_function *f_ms;

static int ipod_config_ptp_bind(struct usb_configuration *conf)
{
	int err;
	DBG(conf->cdev, " = %s() \n", __FUNCTION__);

	f_ms = usb_get_function(fi_ms);
	if(IS_ERR(f_ms)) {
		return PTR_ERR(f_ms);
	}
	err = usb_add_function(conf, f_ms);
	if(err < 0) {
		usb_put_function(f_ms);
		return err;
	}

	return 0;
}

static void ipod_config_ptp_unbind(struct usb_configuration *conf)
{
	DBG(conf->cdev, " = %s() \n", __FUNCTION__);
	if (!IS_ERR_OR_NULL(f_ms)) {
		usb_put_function(f_ms);
	}
}
static struct usb_configuration ipod_fake_ptp = {
	.label = "PTP",
	.bConfigurationValue = 1,
	/* .iConfiguration = DYNAMIC */
	.bmAttributes = USB_CONFIG_ATT_SELFPOWER,
	.MaxPower = 500,
	.unbind = ipod_config_ptp_unbind,
};

// usb config
static struct usb_function_instance *ipod_hid_fi;
static struct usb_function *ipod_hid_f;

static struct usb_function_instance *ipod_audio_fi;
static struct usb_function *ipod_audio_f;

static int ipod_config_bind(struct usb_configuration *conf)
{
	int err;

	if (!disable_audio) {
		err = usb_add_function(conf, ipod_audio_f);
		if (err)
			return err;
	}
	return usb_add_function(conf, ipod_hid_f);
}

static void ipod_config_unbind(struct usb_configuration *conf)
{
	DBG(conf->cdev, " = %s() \n", __FUNCTION__);
}
static struct usb_configuration ipod_configuration = {
	.label = "iPod interface",
	.bConfigurationValue = 2,
	/* .iConfiguration = DYNAMIC */
	.bmAttributes = USB_CONFIG_ATT_SELFPOWER,
	.MaxPower = 500,
	.unbind = ipod_config_unbind,
};


// driver

static struct usb_composite_driver ipod_driver;

/*
 * What Apple devices do beyond the standard, and a log that shows how a car
 * talks to an iPod before it gets to iAP. We sit between the
 * controller driver and the composite framework.
 */
#define LOG_MAX 400	/* per connection */

static int (*composite_setup_fn)(struct usb_gadget *, const struct usb_ctrlrequest *);
static void (*composite_reset_fn)(struct usb_gadget *);
static int log_count;

static void ipod_status_complete(struct usb_ep *ep, struct usb_request *req)
{
}

static int ipod_setup(struct usb_gadget *gadget, const struct usb_ctrlrequest *ctrl)
{
	int ret;

	/*
	 * "You may draw so much current". The one request of Apple's that an
	 * iPod classic accepts, the others it refuses.
	 */
	if (ctrl->bRequestType == (USB_DIR_OUT | USB_TYPE_VENDOR) && ctrl->bRequest == 0x40 &&
	    !ctrl->wLength) {
		struct usb_composite_dev *cdev = get_gadget_data(gadget);

		cdev->req->zero = 0;
		cdev->req->length = 0;
		cdev->req->context = cdev;
		cdev->req->complete = ipod_status_complete;
		ret = usb_ep_queue(gadget->ep0, cdev->req, GFP_ATOMIC);
	} else {
		ret = composite_setup_fn(gadget, ctrl);
	}

	/* the reports are iAP, which the daemon logs */
	if (ctrl->bRequestType == 0x21 && ctrl->bRequest == HID_REQ_SET_REPORT && ret >= 0)
		return ret;
	if (log_usb && log_count < LOG_MAX) {
		log_count++;
		pr_info("host: %02x %02x value %04x index %04x length %u: %s (%d)\n",
			ctrl->bRequestType, ctrl->bRequest, le16_to_cpu(ctrl->wValue),
			le16_to_cpu(ctrl->wIndex), le16_to_cpu(ctrl->wLength),
			ret < 0 ? "refused" : "ok", ret);
	}
	return ret;
}

static void ipod_reset(struct usb_gadget *gadget)
{
	log_count = 0;
	if (log_usb)
		pr_info("host: bus reset\n");
	composite_reset_fn(gadget);
}

static void ipod_put_functions(void)
{
	if (!IS_ERR_OR_NULL(ipod_hid_f))
		usb_put_function(ipod_hid_f);
	if (!IS_ERR_OR_NULL(ipod_hid_fi))
		usb_put_function_instance(ipod_hid_fi);
	if (!IS_ERR_OR_NULL(ipod_audio_f))
		usb_put_function(ipod_audio_f);
	if (!IS_ERR_OR_NULL(ipod_audio_fi))
		usb_put_function_instance(ipod_audio_fi);
	if (!IS_ERR_OR_NULL(fi_ms))
		usb_put_function_instance(fi_ms);
	ipod_hid_f = ipod_audio_f = NULL;
	ipod_hid_fi = ipod_audio_fi = fi_ms = NULL;
}

static int ipod_bind(struct usb_composite_dev *cdev)
{
	int ret;

	if (ipod_driver.gadget_driver.setup != ipod_setup) {
		composite_setup_fn = ipod_driver.gadget_driver.setup;
		composite_reset_fn = ipod_driver.gadget_driver.reset;
		ipod_driver.gadget_driver.setup = ipod_setup;
		ipod_driver.gadget_driver.reset = ipod_reset;
	}

	ret = usb_string_ids_tab(cdev, strings_dev);
	if (ret < 0)
		return ret;
	device_desc.iManufacturer = strings_dev[USB_GADGET_MANUFACTURER_IDX].id;
	device_desc.iProduct = strings_dev[USB_GADGET_PRODUCT_IDX].id;
	device_desc.iSerialNumber = strings_dev[USB_GADGET_SERIAL_IDX].id;
	ipod_configuration.iConfiguration = strings_dev[STRING_IPOD_CONFIG].id;
	/* composite would put the version of the kernel here */
	cdev->desc.bcdDevice = device_desc.bcdDevice;

	/* whatever a failed attempt left behind */
	ipod_put_functions();

	ipod_audio_fi = usb_get_function_instance("ipod_audio");
	if (IS_ERR(ipod_audio_fi)) {
		ret = PTR_ERR(ipod_audio_fi);
		goto fail;
	}
	ipod_audio_f = usb_get_function(ipod_audio_fi);
	if (IS_ERR(ipod_audio_f)) {
		ret = PTR_ERR(ipod_audio_f);
		goto fail;
	}
	ipod_hid_fi = usb_get_function_instance("ipod_hid");
	if (IS_ERR(ipod_hid_fi)) {
		ret = PTR_ERR(ipod_hid_fi);
		goto fail;
	}
	ipod_hid_f = usb_get_function(ipod_hid_fi);
	if (IS_ERR(ipod_hid_f)) {
		ret = PTR_ERR(ipod_hid_f);
		goto fail;
	}

	if (!only_ipod) {
		fi_ms = usb_get_function_instance("mass_storage");
		if (IS_ERR(fi_ms)) {
			ret = PTR_ERR(fi_ms);
			goto fail;
		}
		ret = usb_add_config(cdev, &ipod_fake_ptp, ipod_config_ptp_bind);
		if (ret)
			goto fail;
	}

	ret = usb_add_config(cdev, &ipod_configuration, ipod_config_bind);
	if (ret)
		goto fail;
	return 0;

fail:
	/*
	 * Composite unwinds the configurations, which still refer to our
	 * functions, after we return and does not tell when it is done. So
	 * they are released by the next bind or by the module exit.
	 */
	return ret;
}

static int ipod_unbind(struct usb_composite_dev *cdev)
{
	ipod_put_functions();
	return 0;
}

static void ipod_disconnect(struct usb_composite_dev *cdev)
{
	pr_info("host: gone\n");
}

static void ipod_suspend(struct usb_composite_dev *cdev)
{
	pr_info("host: suspend\n");
}

static void ipod_resume(struct usb_composite_dev *cdev)
{
	pr_info("host: resume\n");
}

static struct usb_composite_driver ipod_driver = {
	.name = "g_ipod",
	.dev = &device_desc,
	.strings = ipod_strings,
	.max_speed = USB_SPEED_FULL,

	.bind = ipod_bind,
	.unbind = ipod_unbind,
	.disconnect = ipod_disconnect,

	.suspend = ipod_suspend,
	.resume = ipod_resume,

};



static int __init ipod_init(void)
{
	int ret;

	pr_info("init\n");

	if(swap_configs) {
		ipod_configuration.bConfigurationValue = 1;
		ipod_fake_ptp.bConfigurationValue = 2;
		pr_info("swapping usb configuration: ipod is #1\n");
	}

	if(product_id != 0) {
		device_desc.idProduct = cpu_to_le16(product_id);
		pr_info("override usb idProduct: %04x\n", product_id);
	}

	strings_dev[USB_GADGET_PRODUCT_IDX].s = product;
	strings_dev[USB_GADGET_SERIAL_IDX].s = serial;

	ipod_driver.max_speed = high_speed ? USB_SPEED_HIGH : USB_SPEED_FULL;
	ret = usb_composite_probe(&ipod_driver);
	if (ret)
		ipod_put_functions();
	return ret;
	
}

static void __exit ipod_exit(void)
{
	pr_info("exit\n");
	usb_composite_unregister(&ipod_driver);
	ipod_put_functions();
}

module_init(ipod_init);
module_exit(ipod_exit);

MODULE_DESCRIPTION("iPod USB composite gadget");
MODULE_AUTHOR("Andrew Onyshchuk");
MODULE_LICENSE("GPL");
