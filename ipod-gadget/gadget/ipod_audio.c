#define pr_fmt(fmt) "ipod-gadget-audio: " fmt

#include <linux/version.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/hrtimer.h>
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/platform_device.h>
#include <linux/usb/composite.h>
#include <linux/usb/gadget.h>
#include <linux/usb/audio.h>
#include <linux/usb/ch9.h>

#include <sound/core.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>

#include "ipod.h"

/*
 * 44.1 kHz, 16 bit stereo over a full speed isochronous endpoint: nine 1 ms
 * packets of 44 frames followed by one of 45, i.e. 441 frames every 10 ms.
 */
#define IPOD_RATE		44100
#define FRAME_BYTES		4
#define PACKET_SMALL		(44 * FRAME_BYTES)
#define PACKET_LARGE		(45 * FRAME_BYTES)
#define PACKETS_PER_CYCLE	10

#define FREERUN_PERIOD_NS	(10 * NSEC_PER_MSEC)
#define FREERUN_BYTES		(441 * FRAME_BYTES)

#define BUFFER_BYTES_MAX	(256 * 1024)	/* 1.5 s */
#define PERIOD_BYTES_MIN	FREERUN_BYTES
#define PERIOD_BYTES_MAX	(64 * 1024)

/* Packets queued to the UDC, i.e. how many ms of irq latency we survive. */
#define NUM_USB_AUDIO_TRANSFERS	16

struct ipod_audio {
	struct usb_function func;
	int ac_intf, ac_alt;
	int as_intf, as_alt;

	struct platform_device *pdev;
	struct snd_card *card;
	struct snd_pcm *pcm;

	/* protects everything down to in_elapsed */
	spinlock_t lock;
	struct snd_pcm_substream *ss;	/* non-NULL while the PCM is running */
	size_t hw_ptr;
	size_t period_pos;
	int cycle;
	unsigned long last_iso;		/* jiffies of the last packet sent */
	bool in_elapsed;

	struct hrtimer freerun;

	struct usb_ep *in_ep;
	bool in_ep_enabled;
	struct usb_request *in_req[NUM_USB_AUDIO_TRANSFERS];
	u8 *rbuf;
};

static inline struct ipod_audio *func_to_ipod_audio(struct usb_function *f)
{
	return container_of(f, struct ipod_audio, func);
}

/*
 * Consume `len` bytes of the ALSA ring buffer, copying them to `dst` unless it
 * is NULL. Returns true if a period boundary was crossed.
 * Must be called with audio->lock held and audio->ss set.
 */
static bool ipod_audio_consume(struct ipod_audio *audio, u8 *dst, size_t len)
{
	struct snd_pcm_runtime *runtime = audio->ss->runtime;
	size_t buf_bytes = snd_pcm_lib_buffer_bytes(audio->ss);
	size_t period_bytes = snd_pcm_lib_period_bytes(audio->ss);
	bool elapsed = false;

	if (dst) {
		size_t first = min(len, buf_bytes - audio->hw_ptr);

		memcpy(dst, runtime->dma_area + audio->hw_ptr, first);
		memcpy(dst + first, runtime->dma_area, len - first);
	}

	audio->hw_ptr = (audio->hw_ptr + len) % buf_bytes;
	audio->period_pos += len;
	if (audio->period_pos >= period_bytes) {
		audio->period_pos %= period_bytes;
		elapsed = true;
	}
	return elapsed;
}

/*
 * True while the host is really pulling audio. When it is not (cable
 * unplugged, radio selected, bus suspended) the free running timer consumes
 * the audio instead, so that the player never blocks on a stalled device.
 */
static bool ipod_audio_host_active(struct ipod_audio *audio)
{
	return audio->in_ep_enabled &&
		time_before(jiffies, audio->last_iso + msecs_to_jiffies(50));
}

static enum hrtimer_restart ipod_audio_freerun(struct hrtimer *timer)
{
	struct ipod_audio *audio = container_of(timer, struct ipod_audio, freerun);
	struct snd_pcm_substream *ss;
	unsigned long flags;
	bool elapsed = false;

	spin_lock_irqsave(&audio->lock, flags);
	ss = audio->ss;
	if (ss && !ipod_audio_host_active(audio))
		elapsed = ipod_audio_consume(audio, NULL, FREERUN_BYTES);
	spin_unlock_irqrestore(&audio->lock, flags);

	if (!ss)
		return HRTIMER_NORESTART;

	if (elapsed)
		snd_pcm_period_elapsed(ss);

	/* the call above may have stopped the stream on an underrun */
	if (!READ_ONCE(audio->ss))
		return HRTIMER_NORESTART;

	hrtimer_forward_now(timer, ns_to_ktime(FREERUN_PERIOD_NS));
	return HRTIMER_RESTART;
}

static const struct snd_pcm_hardware ipod_audio_hw = {
	.info = SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_BLOCK_TRANSFER |
		SNDRV_PCM_INFO_MMAP | SNDRV_PCM_INFO_MMAP_VALID,
	.rates = SNDRV_PCM_RATE_44100,
	.rate_min = IPOD_RATE,
	.rate_max = IPOD_RATE,
	.channels_min = 2,
	.channels_max = 2,
	.formats = SNDRV_PCM_FMTBIT_S16_LE,
	.buffer_bytes_max = BUFFER_BYTES_MAX,
	.period_bytes_min = PERIOD_BYTES_MIN,
	.period_bytes_max = PERIOD_BYTES_MAX,
	.periods_min = 2,
	.periods_max = BUFFER_BYTES_MAX / PERIOD_BYTES_MIN,
};

/* Wait until neither the timer nor the USB irq can touch the substream. */
static void ipod_audio_sync(struct ipod_audio *audio)
{
	hrtimer_cancel(&audio->freerun);
	while (READ_ONCE(audio->in_elapsed))
		usleep_range(100, 200);
}

static int ipod_audio_pcm_open(struct snd_pcm_substream *substream)
{
	substream->runtime->hw = ipod_audio_hw;
	return snd_pcm_hw_constraint_integer(substream->runtime,
					     SNDRV_PCM_HW_PARAM_PERIODS);
}

static int ipod_audio_pcm_close(struct snd_pcm_substream *substream)
{
	ipod_audio_sync(snd_pcm_substream_chip(substream));
	return 0;
}

static int ipod_audio_pcm_hw_params(struct snd_pcm_substream *substream,
				    struct snd_pcm_hw_params *hw_params)
{
	ipod_audio_sync(snd_pcm_substream_chip(substream));
	return snd_pcm_lib_malloc_pages(substream, params_buffer_bytes(hw_params));
}

static int ipod_audio_pcm_hw_free(struct snd_pcm_substream *substream)
{
	ipod_audio_sync(snd_pcm_substream_chip(substream));
	return snd_pcm_lib_free_pages(substream);
}

static int ipod_audio_pcm_prepare(struct snd_pcm_substream *substream)
{
	struct ipod_audio *audio = snd_pcm_substream_chip(substream);
	unsigned long flags;

	ipod_audio_sync(audio);

	spin_lock_irqsave(&audio->lock, flags);
	audio->hw_ptr = 0;
	audio->period_pos = 0;
	spin_unlock_irqrestore(&audio->lock, flags);
	return 0;
}

static int ipod_audio_pcm_trigger(struct snd_pcm_substream *substream, int cmd)
{
	struct ipod_audio *audio = snd_pcm_substream_chip(substream);
	unsigned long flags;

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
		spin_lock_irqsave(&audio->lock, flags);
		audio->ss = substream;
		spin_unlock_irqrestore(&audio->lock, flags);
		hrtimer_start(&audio->freerun, ns_to_ktime(FREERUN_PERIOD_NS),
			      HRTIMER_MODE_REL_SOFT);
		return 0;
	case SNDRV_PCM_TRIGGER_STOP:
		/* The timer stops by itself, this may run from its callback. */
		spin_lock_irqsave(&audio->lock, flags);
		audio->ss = NULL;
		spin_unlock_irqrestore(&audio->lock, flags);
		return 0;
	default:
		return -EINVAL;
	}
}

static snd_pcm_uframes_t ipod_audio_pcm_pointer(struct snd_pcm_substream *substream)
{
	struct ipod_audio *audio = snd_pcm_substream_chip(substream);

	return bytes_to_frames(substream->runtime, READ_ONCE(audio->hw_ptr));
}

static const struct snd_pcm_ops ipod_audio_pcm_ops = {
	.open = ipod_audio_pcm_open,
	.close = ipod_audio_pcm_close,
	.ioctl = snd_pcm_lib_ioctl,
	.hw_params = ipod_audio_pcm_hw_params,
	.hw_free = ipod_audio_pcm_hw_free,
	.prepare = ipod_audio_pcm_prepare,
	.trigger = ipod_audio_pcm_trigger,
	.pointer = ipod_audio_pcm_pointer,
};

static void ipod_audio_iso_complete(struct usb_ep *ep, struct usb_request *req)
{
	struct ipod_audio *audio = req->context;
	struct snd_pcm_substream *ss;
	unsigned long flags;
	bool elapsed = false;
	int ret;

	switch (req->status) {
	case -ESHUTDOWN:
	case -ECONNRESET:
	case -ECONNABORTED:
		return;
	default:
		/*
		 * Anything else (e.g. a missed isochronous slot) only costs
		 * this packet. Never drop the request: once all of them are
		 * gone the stream is dead until the host reselects it.
		 */
		break;
	}

	spin_lock_irqsave(&audio->lock, flags);
	if (!audio->in_ep_enabled) {
		spin_unlock_irqrestore(&audio->lock, flags);
		return;
	}

	audio->last_iso = jiffies;
	req->length = audio->cycle == PACKETS_PER_CYCLE - 1 ?
		PACKET_LARGE : PACKET_SMALL;
	audio->cycle = (audio->cycle + 1) % PACKETS_PER_CYCLE;

	ss = audio->ss;
	if (ss) {
		elapsed = ipod_audio_consume(audio, req->buf, req->length);
		audio->in_elapsed = elapsed;
	} else {
		memset(req->buf, 0, req->length);
	}
	spin_unlock_irqrestore(&audio->lock, flags);

	ret = usb_ep_queue(ep, req, GFP_ATOMIC);
	if (ret && ret != -ESHUTDOWN)
		pr_err_ratelimited("iso queue err=%d\n", ret);

	if (elapsed) {
		snd_pcm_period_elapsed(ss);
		WRITE_ONCE(audio->in_elapsed, false);
	}
}

static int ipod_audio_setup(struct usb_function *func, const struct usb_ctrlrequest *ctrl)
{
	struct usb_composite_dev *cdev = func->config->cdev;
	struct usb_request *req = cdev->req;
	u16 w_length = le16_to_cpu(ctrl->wLength);
	u8 *buf = req->buf;
	int status;

	DBG(cdev, "audio control req: %02x.%02x v%04x i%04x l%d\n",
	    ctrl->bRequestType, ctrl->bRequest, le16_to_cpu(ctrl->wValue),
	    le16_to_cpu(ctrl->wIndex), w_length);

	switch (ctrl->bRequest) {
	case UAC_SET_CUR:
		break;
	case UAC_GET_CUR:
	case UAC_GET_MIN:
	case UAC_GET_MAX:
	case UAC_GET_RES:
		/* the only control we have is the sampling frequency */
		memset(buf, 0, w_length);
		if (w_length >= 3) {
			buf[0] = IPOD_RATE & 0xff;
			buf[1] = (IPOD_RATE >> 8) & 0xff;
			buf[2] = (IPOD_RATE >> 16) & 0xff;
		}
		break;
	default:
		return -EOPNOTSUPP;
	}

	req->zero = 0;
	req->length = w_length;
	status = usb_ep_queue(cdev->gadget->ep0, req, GFP_ATOMIC);
	if (status < 0)
		ERROR(cdev, "usb_ep_queue error on ep0 %d\n", status);
	return status;
}

static void ipod_audio_free_reqs(struct ipod_audio *audio)
{
	int i;

	for (i = 0; i < NUM_USB_AUDIO_TRANSFERS; i++) {
		if (audio->in_req[i]) {
			usb_ep_free_request(audio->in_ep, audio->in_req[i]);
			audio->in_req[i] = NULL;
		}
	}
}

static void ipod_audio_stop(struct ipod_audio *audio)
{
	unsigned long flags;
	bool was_enabled;

	spin_lock_irqsave(&audio->lock, flags);
	was_enabled = audio->in_ep_enabled;
	audio->in_ep_enabled = false;
	spin_unlock_irqrestore(&audio->lock, flags);

	if (!was_enabled)
		return;

	pr_info("host stopped streaming\n");
	/* gives back every queued request with -ESHUTDOWN */
	usb_ep_disable(audio->in_ep);
	ipod_audio_free_reqs(audio);
}

static int ipod_audio_start(struct ipod_audio *audio)
{
	struct usb_composite_dev *cdev = audio->func.config->cdev;
	struct usb_request *req;
	unsigned long flags;
	int ret, i;

	if (audio->in_ep_enabled)
		return 0;

	ret = config_ep_by_speed(cdev->gadget, &audio->func, audio->in_ep);
	if (ret)
		return ret;

	ret = usb_ep_enable(audio->in_ep);
	if (ret < 0) {
		ERROR(cdev, "enabling the audio endpoint failed: %d\n", ret);
		return ret;
	}

	spin_lock_irqsave(&audio->lock, flags);
	audio->in_ep_enabled = true;
	audio->last_iso = jiffies;
	audio->cycle = 0;
	spin_unlock_irqrestore(&audio->lock, flags);

	for (i = 0; i < NUM_USB_AUDIO_TRANSFERS; i++) {
		req = usb_ep_alloc_request(audio->in_ep, GFP_ATOMIC);
		if (!req) {
			ipod_audio_stop(audio);
			return -ENOMEM;
		}
		audio->in_req[i] = req;
		req->context = audio;
		req->complete = ipod_audio_iso_complete;
		req->buf = audio->rbuf + i * PACKET_LARGE;
		req->length = PACKET_SMALL;
		memset(req->buf, 0, PACKET_LARGE);

		ret = usb_ep_queue(audio->in_ep, req, GFP_ATOMIC);
		if (ret)
			ERROR(cdev, "audio queue error %d\n", ret);
	}

	pr_info("host started streaming\n");
	return 0;
}

static int ipod_audio_set_alt(struct usb_function *func, unsigned intf, unsigned alt)
{
	struct ipod_audio *audio = func_to_ipod_audio(func);

	DBG(func->config->cdev, " = %s(%u,%u)\n", __func__, intf, alt);

	if (intf == audio->ac_intf)
		return alt ? -EINVAL : 0;

	if (intf != audio->as_intf || alt > 1)
		return -EINVAL;

	audio->as_alt = alt;
	if (alt)
		return ipod_audio_start(audio);
	ipod_audio_stop(audio);
	return 0;
}

static int ipod_audio_get_alt(struct usb_function *func, unsigned intf)
{
	struct ipod_audio *audio = func_to_ipod_audio(func);

	if (intf == audio->ac_intf)
		return audio->ac_alt;
	if (intf == audio->as_intf)
		return audio->as_alt;
	return -EINVAL;
}

static void ipod_audio_disable(struct usb_function *func)
{
	struct ipod_audio *audio = func_to_ipod_audio(func);

	audio->as_alt = 0;
	ipod_audio_stop(audio);
}

static int ipod_audio_bind(struct usb_configuration *conf, struct usb_function *func)
{
	struct ipod_audio *audio = func_to_ipod_audio(func);
	int ret;

	ret = usb_interface_id(conf, func);
	if (ret < 0)
		return ret;
	audio->ac_intf = ret;
	audio->ac_alt = 0;

	ret = usb_interface_id(conf, func);
	if (ret < 0)
		return ret;
	audio->as_intf = ret;
	audio->as_alt = 0;

	ipod_audio_control_desc.bInterfaceNumber = audio->ac_intf;
	ipod_audio_control_uac_header.baInterfaceNr[0] = audio->as_intf;
	ipod_audio_stream_0_desc.bInterfaceNumber = audio->as_intf;
	ipod_audio_stream_1_desc.bInterfaceNumber = audio->as_intf;

	audio->in_ep = usb_ep_autoconfig(conf->cdev->gadget, &ipod_audio_stream_1_endpoint_fs);
	if (!audio->in_ep) {
		ERROR(conf->cdev, "no isochronous endpoint available\n");
		return -ENODEV;
	}
	ipod_audio_stream_1_endpoint_hs.bEndpointAddress =
		ipod_audio_stream_1_endpoint_fs.bEndpointAddress;

	ret = usb_assign_descriptors(func, ipod_audio_desc_fs, ipod_audio_desc_hs, NULL, NULL);
	if (ret)
		return ret;

	audio->rbuf = kcalloc(NUM_USB_AUDIO_TRANSFERS, PACKET_LARGE, GFP_KERNEL);
	if (!audio->rbuf) {
		ret = -ENOMEM;
		goto fail_desc;
	}

	audio->pdev = platform_device_register_simple("snd_usb_ipod",
						      PLATFORM_DEVID_AUTO, NULL, 0);
	if (IS_ERR(audio->pdev)) {
		ret = PTR_ERR(audio->pdev);
		audio->pdev = NULL;
		goto fail_buf;
	}

	ret = snd_card_new(&audio->pdev->dev, -1, "iPodUSB", THIS_MODULE, 0, &audio->card);
	if (ret)
		goto fail_pdev;
	strscpy(audio->card->driver, "iPod USB", sizeof(audio->card->driver));
	strscpy(audio->card->shortname, "iPod USB", sizeof(audio->card->shortname));
	strscpy(audio->card->longname, "iPod USB gadget", sizeof(audio->card->longname));

	ret = snd_pcm_new(audio->card, "iPod PCM", 0, 1, 0, &audio->pcm);
	if (ret)
		goto fail_card;
	audio->pcm->private_data = audio;
	strscpy(audio->pcm->name, "iPod PCM", sizeof(audio->pcm->name));

	snd_pcm_set_ops(audio->pcm, SNDRV_PCM_STREAM_PLAYBACK, &ipod_audio_pcm_ops);
	snd_pcm_lib_preallocate_pages_for_all(audio->pcm, SNDRV_DMA_TYPE_CONTINUOUS,
					      NULL, BUFFER_BYTES_MAX, BUFFER_BYTES_MAX);
	ret = snd_card_register(audio->card);
	if (ret)
		goto fail_card;

	return 0;

fail_card:
	snd_card_free(audio->card);
	audio->card = NULL;
	audio->pcm = NULL;
fail_pdev:
	platform_device_unregister(audio->pdev);
	audio->pdev = NULL;
fail_buf:
	kfree(audio->rbuf);
	audio->rbuf = NULL;
fail_desc:
	usb_free_all_descriptors(func);
	return ret;
}

static void ipod_audio_unbind(struct usb_configuration *conf, struct usb_function *func)
{
	struct ipod_audio *audio = func_to_ipod_audio(func);

	ipod_audio_stop(audio);

	if (audio->card) {
		snd_card_free(audio->card);
		platform_device_unregister(audio->pdev);
		audio->card = NULL;
		audio->pcm = NULL;
		audio->pdev = NULL;
	}
	hrtimer_cancel(&audio->freerun);

	usb_ep_autoconfig_release(audio->in_ep);
	audio->in_ep = NULL;
	usb_free_all_descriptors(func);
	kfree(audio->rbuf);
	audio->rbuf = NULL;
}

static void ipod_audio_free(struct usb_function *func)
{
	kfree(func_to_ipod_audio(func));
}

static struct usb_function *ipod_audio_alloc(struct usb_function_instance *fi)
{
	struct ipod_audio *audio;

	audio = kzalloc(sizeof(*audio), GFP_KERNEL);
	if (!audio)
		return ERR_PTR(-ENOMEM);

	spin_lock_init(&audio->lock);
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0)
	hrtimer_setup(&audio->freerun, ipod_audio_freerun, CLOCK_MONOTONIC,
		      HRTIMER_MODE_REL_SOFT);
#else
	hrtimer_init(&audio->freerun, CLOCK_MONOTONIC, HRTIMER_MODE_REL_SOFT);
	audio->freerun.function = ipod_audio_freerun;
#endif

	audio->func.name = "ipod_audio";
	audio->func.bind = ipod_audio_bind;
	audio->func.unbind = ipod_audio_unbind;
	audio->func.set_alt = ipod_audio_set_alt;
	audio->func.get_alt = ipod_audio_get_alt;
	audio->func.setup = ipod_audio_setup;
	audio->func.disable = ipod_audio_disable;
	audio->func.free_func = ipod_audio_free;

	return &audio->func;
}

static void ipod_audio_free_inst(struct usb_function_instance *fi)
{
	kfree(fi);
}

static void ipod_attr_release(struct config_item *item)
{
	struct usb_function_instance *fi;

	fi = container_of(to_config_group(item), struct usb_function_instance, group);
	usb_put_function_instance(fi);
}

static struct configfs_item_operations ipod_item_ops = {
	.release	= ipod_attr_release,
};

static struct config_item_type ipod_audio_func_type = {
	.ct_owner	= THIS_MODULE,
	.ct_item_ops	= &ipod_item_ops,
};

static struct usb_function_instance *ipod_audio_alloc_inst(void)
{
	struct usb_function_instance *fi;

	fi = kzalloc(sizeof(*fi), GFP_KERNEL);
	if (!fi)
		return ERR_PTR(-ENOMEM);

	fi->free_func_inst = ipod_audio_free_inst;
	config_group_init_type_name(&fi->group, "", &ipod_audio_func_type);
	return fi;
}

DECLARE_USB_FUNCTION_INIT(ipod_audio, ipod_audio_alloc_inst, ipod_audio_alloc);

MODULE_AUTHOR("Andrew Onyshchuk");
MODULE_DESCRIPTION("iPod USB audio function");
MODULE_LICENSE("GPL");
