#define pr_fmt(fmt) "ipod-gadget-hid: " fmt

#include <linux/version.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/cdev.h>
#include <linux/hid.h>
#include <linux/kfifo.h>
#include <linux/poll.h>
#include <linux/sched.h>
#include <linux/types.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include <linux/usb/composite.h>
#include <linux/usb/audio.h>
#include <linux/usb/ch9.h>

#include "ipod.h"

#define REPORT_LENGTH 1024

static struct class *ipod_hid_class;

struct ipod_hid {
	struct usb_function func;

	atomic_t refcnt;
	bool bound;
	/* the host has selected our configuration */
	bool online;

	int intf;
	struct usb_ep *in_ep;

	int major;
	struct cdev cdev;

	wait_queue_head_t waitq;

	/*
	 * Readers and writers are serialized separately: a reader sleeping
	 * until the host sends something must not block a writer.
	 */
	struct mutex read_lock;
	struct mutex write_lock;

	/* host -> device, filled from the ep0 completion */
	STRUCT_KFIFO_REC_2(REPORT_LENGTH * 4) read_fifo;

	/* device -> host, drained by send_work */
	STRUCT_KFIFO_REC_2(REPORT_LENGTH * 4) write_fifo;
	struct usb_request *in_req;
	struct work_struct send_work;
	struct completion send_completion;
};

static inline struct ipod_hid *func_to_ipod_hid(struct usb_function *f)
{
	return container_of(f, struct ipod_hid, func);
}

static int ipod_mutex_lock(struct mutex *mutex, unsigned nonblock)
{
	if (nonblock)
		return mutex_trylock(mutex) ? 0 : -EAGAIN;
	return mutex_lock_interruptible(mutex);
}

/* the size a record needs in the fifo, including its header */
static bool ipod_hid_can_write(struct ipod_hid *hid, size_t count)
{
	return kfifo_avail(&hid->write_fifo) >= count;
}

static void ipod_hid_recv_complete(struct usb_ep *ep, struct usb_request *req)
{
	struct ipod_hid *hid = req->context;

	if (req->status || !req->actual)
		return;

	pr_debug("recv len=%d actual=%d\n", req->length, req->actual);
	if (kfifo_in(&hid->read_fifo, (u8 *)req->buf, req->actual) != req->actual) {
		pr_err_ratelimited("recv buffer full!\n");
		return;
	}
	wake_up_interruptible(&hid->waitq);
}

static ssize_t ipod_hid_dev_read(struct file *file, char __user *buffer,
				 size_t count, loff_t *ptr)
{
	struct ipod_hid *hid = file->private_data;
	unsigned int copied;
	int ret;

	if (!count)
		return 0;

	ret = ipod_mutex_lock(&hid->read_lock, file->f_flags & O_NONBLOCK);
	if (ret)
		return ret;

	if (kfifo_is_empty(&hid->read_fifo)) {
		if (file->f_flags & O_NONBLOCK) {
			ret = -EAGAIN;
			goto unlock;
		}
		ret = wait_event_interruptible(hid->waitq,
					       !kfifo_is_empty(&hid->read_fifo));
		if (ret)
			goto unlock;
	}

	if (count < kfifo_peek_len(&hid->read_fifo)) {
		ret = -EINVAL;
		goto unlock;
	}

	ret = kfifo_to_user(&hid->read_fifo, buffer, count, &copied);
	if (!ret)
		ret = copied;

unlock:
	mutex_unlock(&hid->read_lock);
	return ret;
}

static void ipod_hid_send_complete(struct usb_ep *ep, struct usb_request *req)
{
	struct ipod_hid *hid = req->context;

	complete(&hid->send_completion);
}

static void ipod_hid_send_workfn(struct work_struct *work)
{
	struct ipod_hid *hid = container_of(work, struct ipod_hid, send_work);
	int len, ret;

	while ((len = kfifo_out(&hid->write_fifo, (u8 *)hid->in_req->buf,
				REPORT_LENGTH)) > 0) {
		wake_up_interruptible(&hid->waitq);

		/* nobody is listening, a later host must not see this */
		if (!READ_ONCE(hid->online))
			continue;

		reinit_completion(&hid->send_completion);
		hid->in_req->status = 0;
		hid->in_req->zero = 0;
		hid->in_req->length = len;
		hid->in_req->context = hid;
		hid->in_req->complete = ipod_hid_send_complete;

		ret = usb_ep_queue(hid->in_ep, hid->in_req, GFP_KERNEL);
		if (ret) {
			pr_debug("usb_ep_queue error=%d\n", ret);
			continue;
		}

		/* also completed, with an error, when the endpoint is disabled */
		wait_for_completion(&hid->send_completion);
	}
}

static ssize_t ipod_hid_dev_write(struct file *file, const char __user *buffer,
				  size_t count, loff_t *offp)
{
	struct ipod_hid *hid = file->private_data;
	unsigned int copied;
	int ret;

	if (!count)
		return 0;
	if (count > REPORT_LENGTH)
		return -EMSGSIZE;

	ret = ipod_mutex_lock(&hid->write_lock, file->f_flags & O_NONBLOCK);
	if (ret)
		return ret;

	if (!ipod_hid_can_write(hid, count)) {
		if (file->f_flags & O_NONBLOCK) {
			ret = -EAGAIN;
			goto unlock;
		}
		ret = wait_event_interruptible(hid->waitq,
					       ipod_hid_can_write(hid, count));
		if (ret)
			goto unlock;
	}

	ret = kfifo_from_user(&hid->write_fifo, buffer, count, &copied);
	if (ret)
		goto unlock;
	if (copied != count) {
		pr_err_ratelimited("send buffer full!\n");
		ret = -EFAULT;
		goto unlock;
	}
	ret = count;
	if (hid->bound)
		schedule_work(&hid->send_work);

unlock:
	mutex_unlock(&hid->write_lock);
	return ret;
}

static __poll_t ipod_hid_dev_poll(struct file *file, poll_table *wait)
{
	struct ipod_hid *hid = file->private_data;
	__poll_t ret = 0;

	poll_wait(file, &hid->waitq, wait);

	if (!kfifo_is_empty(&hid->read_fifo))
		ret |= EPOLLIN | EPOLLRDNORM;

	/* only when a write of any allowed size is going to succeed */
	if (ipod_hid_can_write(hid, REPORT_LENGTH))
		ret |= EPOLLOUT | EPOLLWRNORM;

	return ret;
}

static int ipod_hid_dev_open(struct inode *inode, struct file *fd)
{
	struct ipod_hid *hid = container_of(inode->i_cdev, struct ipod_hid, cdev);
	int ret;

	fd->private_data = hid;

	if (atomic_inc_return(&hid->refcnt) == 1 && hid->bound) {
		pr_info("activating\n");
		ret = usb_function_activate(&hid->func);
		if (ret) {
			pr_err("activating err=%d\n", ret);
			atomic_dec(&hid->refcnt);
			return ret;
		}
	}
	return 0;
}

static int ipod_hid_dev_release(struct inode *inode, struct file *fd)
{
	struct ipod_hid *hid = fd->private_data;
	int ret;

	if (atomic_dec_and_test(&hid->refcnt) && hid->bound) {
		pr_info("deactivating\n");
		ret = usb_function_deactivate(&hid->func);
		if (ret)
			pr_err("deactivating err=%d\n", ret);
	}
	return 0;
}

static const struct file_operations ipod_hid_dev_ops = {
	.owner = THIS_MODULE,
	.open = ipod_hid_dev_open,
	.release = ipod_hid_dev_release,
	.write = ipod_hid_dev_write,
	.read = ipod_hid_dev_read,
	.poll = ipod_hid_dev_poll,
};

// usb
static int ipod_hid_setup(struct usb_function *func, const struct usb_ctrlrequest *ctrl)
{
	struct ipod_hid *hid = func_to_ipod_hid(func);
	struct usb_composite_dev *cdev = func->config->cdev;
	struct usb_request *req = cdev->req;
	u16 w_value = le16_to_cpu(ctrl->wValue);
	u16 w_length = le16_to_cpu(ctrl->wLength);
	bool high = cdev->gadget->speed == USB_SPEED_HIGH;
	int length = w_length;
	int status;

	DBG(cdev, "hid control req: %02x.%02x v%04x i%04x l%d\n",
	    ctrl->bRequestType, ctrl->bRequest, w_value,
	    le16_to_cpu(ctrl->wIndex), w_length);

	switch (ctrl->bRequest) {
	case USB_REQ_GET_DESCRIPTOR:
		switch (w_value >> 8) {
		case HID_DT_HID:
			length = min_t(int, w_length, sizeof(ipod_hid_desc2_fs));
			memcpy(req->buf, high ? ipod_hid_desc2_hs : ipod_hid_desc2_fs, length);
			break;
		case HID_DT_REPORT:
			length = min_t(int, w_length, high ? sizeof(ipod_hid_report_hs) :
				       sizeof(ipod_hid_report_fs));
			memcpy(req->buf, high ? ipod_hid_report_hs : ipod_hid_report_fs, length);
			break;
		default:
			return -EOPNOTSUPP;
		}
		break;
	case HID_REQ_GET_REPORT:
		memset(req->buf, 0x00, w_length);
		break;
	case HID_REQ_SET_REPORT:
		req->complete = ipod_hid_recv_complete;
		req->context = hid;
		break;
	case HID_REQ_SET_IDLE:
		length = 0;
		break;
	default:
		return -EOPNOTSUPP;
	}

	req->zero = 0;
	req->length = length;
	status = usb_ep_queue(cdev->gadget->ep0, req, GFP_ATOMIC);
	if (status < 0)
		ERROR(cdev, "usb_ep_queue error on ep0 %d\n", status);
	return status;
}

static int ipod_hid_set_alt(struct usb_function *func, unsigned intf, unsigned alt)
{
	struct ipod_hid *hid = func_to_ipod_hid(func);
	int ret;

	if (intf != hid->intf || alt > 0)
		return -EINVAL;

	WRITE_ONCE(hid->online, false);
	usb_ep_disable(hid->in_ep);

	ret = config_ep_by_speed(func->config->cdev->gadget, &hid->func, hid->in_ep);
	if (ret)
		return ret;

	ret = usb_ep_enable(hid->in_ep);
	if (ret < 0) {
		ERROR(func->config->cdev, "enabling the hid endpoint failed: %d\n", ret);
		return ret;
	}

	WRITE_ONCE(hid->online, true);
	return 0;
}

static void ipod_hid_disable(struct usb_function *func)
{
	struct ipod_hid *hid = func_to_ipod_hid(func);

	WRITE_ONCE(hid->online, false);
	usb_ep_disable(hid->in_ep);
}

static int ipod_hid_bind(struct usb_configuration *conf, struct usb_function *func)
{
	struct ipod_hid *hid = func_to_ipod_hid(func);
	int ret;

	/* stay off the bus until somebody opens the char device */
	usb_function_deactivate(func);

	ret = usb_interface_id(conf, func);
	if (ret < 0)
		return ret;
	hid->intf = ret;
	ipod_hid_desc.bInterfaceNumber = hid->intf;

	hid->in_ep = usb_ep_autoconfig(conf->cdev->gadget, &ipod_hid_endpoint);
	if (!hid->in_ep) {
		ERROR(conf->cdev, "no interrupt endpoint available\n");
		return -ENODEV;
	}

	ret = usb_assign_descriptors(func, ipod_hid_desc_fs, ipod_hid_desc_hs, NULL, NULL);
	if (ret)
		return ret;

	ret = -ENOMEM;
	hid->in_req = usb_ep_alloc_request(hid->in_ep, GFP_KERNEL);
	if (!hid->in_req)
		goto fail_desc;
	hid->in_req->buf = kmalloc(REPORT_LENGTH, GFP_KERNEL);
	if (!hid->in_req->buf)
		goto fail_req;

	hid->bound = true;
	if (atomic_read(&hid->refcnt) > 0)
		usb_function_activate(&hid->func);

	return 0;

fail_req:
	usb_ep_free_request(hid->in_ep, hid->in_req);
	hid->in_req = NULL;
fail_desc:
	usb_free_all_descriptors(func);
	return ret;
}

static void ipod_hid_unbind(struct usb_configuration *conf, struct usb_function *func)
{
	struct ipod_hid *hid = func_to_ipod_hid(func);

	hid->bound = false;
	WRITE_ONCE(hid->online, false);

	if (atomic_read(&hid->refcnt) > 0)
		usb_function_deactivate(&hid->func);

	usb_ep_disable(hid->in_ep);
	cancel_work_sync(&hid->send_work);

	kfree(hid->in_req->buf);
	usb_ep_free_request(hid->in_ep, hid->in_req);
	hid->in_req = NULL;
	usb_ep_autoconfig_release(hid->in_ep);
	hid->in_ep = NULL;
	usb_free_all_descriptors(func);

	usb_function_activate(func);
}

// function

struct ipod_hid_opts {
	struct usb_function_instance fi;
	dev_t dev;
};

static void ipod_hid_free(struct usb_function *func)
{
	struct ipod_hid *hid = func_to_ipod_hid(func);

	device_destroy(ipod_hid_class, MKDEV(hid->major, 0));
	cdev_del(&hid->cdev);
	kfree(hid);
}

static struct usb_function *ipod_hid_alloc(struct usb_function_instance *fi)
{
	struct ipod_hid_opts *opts = container_of(fi, struct ipod_hid_opts, fi);
	struct ipod_hid *hid;
	struct device *device;
	dev_t dev;
	int ret;

	hid = kzalloc(sizeof(*hid), GFP_KERNEL);
	if (!hid)
		return ERR_PTR(-ENOMEM);

	hid->func.name = "ipod_hid";
	hid->func.bind = ipod_hid_bind;
	hid->func.unbind = ipod_hid_unbind;
	hid->func.set_alt = ipod_hid_set_alt;
	hid->func.setup = ipod_hid_setup;
	hid->func.disable = ipod_hid_disable;
	hid->func.free_func = ipod_hid_free;
	hid->major = MAJOR(opts->dev);

	mutex_init(&hid->read_lock);
	mutex_init(&hid->write_lock);
	atomic_set(&hid->refcnt, 0);
	init_waitqueue_head(&hid->waitq);
	INIT_KFIFO(hid->read_fifo);
	INIT_KFIFO(hid->write_fifo);
	INIT_WORK(&hid->send_work, ipod_hid_send_workfn);
	init_completion(&hid->send_completion);

	cdev_init(&hid->cdev, &ipod_hid_dev_ops);
	hid->cdev.owner = THIS_MODULE;
	dev = MKDEV(hid->major, 0);
	ret = cdev_add(&hid->cdev, dev, 1);
	if (ret) {
		pr_err("cdev_add err=%d\n", ret);
		kfree(hid);
		return ERR_PTR(ret);
	}

	device = device_create(ipod_hid_class, NULL, dev, NULL, "iap%d", MINOR(dev));
	if (IS_ERR(device)) {
		cdev_del(&hid->cdev);
		kfree(hid);
		return ERR_CAST(device);
	}

	return &hid->func;
}

// ipod_hid instance
static void ipod_attr_release(struct config_item *item)
{
	struct ipod_hid_opts *opts
		= container_of(to_config_group(item), struct ipod_hid_opts, fi.group);

	usb_put_function_instance(&opts->fi);
}

static struct configfs_item_operations ipod_item_ops = {
	.release	= ipod_attr_release,
};

static struct config_item_type ipod_hid_func_type = {
	.ct_owner	= THIS_MODULE,
	.ct_item_ops	= &ipod_item_ops,
};

static void ipod_hid_free_inst(struct usb_function_instance *fi)
{
	struct ipod_hid_opts *opts = container_of(fi, struct ipod_hid_opts, fi);

	unregister_chrdev_region(opts->dev, 1);
	kfree(opts);
}

static struct usb_function_instance *ipod_hid_alloc_inst(void)
{
	struct ipod_hid_opts *opts;
	int err;

	opts = kzalloc(sizeof(*opts), GFP_KERNEL);
	if (!opts)
		return ERR_PTR(-ENOMEM);

	err = alloc_chrdev_region(&opts->dev, 0, 1, "iap");
	if (err) {
		pr_err("alloc_chrdev_region err=%d\n", err);
		kfree(opts);
		return ERR_PTR(err);
	}

	opts->fi.free_func_inst = ipod_hid_free_inst;
	config_group_init_type_name(&opts->fi.group, "", &ipod_hid_func_type);
	return &opts->fi;
}

DECLARE_USB_FUNCTION(ipod_hid, ipod_hid_alloc_inst, ipod_hid_alloc);

static int __init ipod_hid_mod_init(void)
{
	int ret;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
	ipod_hid_class = class_create("iap");
#else
	ipod_hid_class = class_create(THIS_MODULE, "iap");
#endif
	if (IS_ERR(ipod_hid_class))
		return PTR_ERR(ipod_hid_class);

	ret = usb_function_register(&ipod_hidusb_func);
	if (ret)
		class_destroy(ipod_hid_class);
	return ret;
}

static void __exit ipod_hid_mod_exit(void)
{
	usb_function_unregister(&ipod_hidusb_func);
	class_destroy(ipod_hid_class);
}

module_init(ipod_hid_mod_init);
module_exit(ipod_hid_mod_exit);

MODULE_AUTHOR("Andrew Onyshchuk");
MODULE_DESCRIPTION("iPod USB HID (iAP) function");
MODULE_LICENSE("GPL");
