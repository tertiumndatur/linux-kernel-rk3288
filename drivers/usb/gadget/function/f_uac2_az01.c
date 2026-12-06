/*
 * f_uac2_az01.c -- USB Audio Class 2.0 Function for AZ01 products
 *
 * Copyright (C) 2011
 *    Yadwinder Singh (yadi.brar01@gmail.com)
 *    Jaswinder Singh (jaswinder.singh@linaro.org)
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

//#define DEBUG

#include <linux/usb/audio.h>
#include <linux/usb/audio-v2.h>
#include <linux/module.h>
#ifdef CONFIG_USB_CONFIGFS_F_UAC2_AZ01_DEBUGFS
#include <linux/debugfs.h>
#endif
#include <linux/vmalloc.h>

#include <sound/core.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
// #ifdef CONFIG_USB_CONFIGFS_F_UAC2_AZ01_ENABLE_SYNC
#include <sound/pcm_sync_stream.h>
// #endif

#include "u_uac2_az01.h"

/* Keep everyone on toes */
#define USB_FS_FRAMES_FREQ	1000
#define USB_HS_FRAMES_FREQ	8000
#define USB_XFERS			4
#define USB_XFER_FREQ		1000	// Every 1ms
#define USB_REQUESTS		(USB_HS_FRAMES_FREQ / USB_XFER_FREQ * USB_XFERS)	// Max number of requests for HS endpoint with bInterval=1

#define USB_REQUEST_BUF_ALIGNMENT	32

#define USB_XFER_INTERVAL_MIN_US	900
#define USB_XFER_INTERVAL_MAX_US	1100

/*
 * The driver implements a simple UAC_2 topology.
 * USB-OUT -> IT_1 -> OT_3 -> ALSA_Capture
 * ALSA_Playback -> IT_2 -> OT_4 -> USB-IN
 * Capture and Playback sampling rates are
 *  controlled by single clock source :
 *    CLK_5 := srate
 */
#define USB_OUT_IT_ID	1
#define IO_IN_IT_ID		2
#define IO_OUT_OT_ID	3
#define USB_IN_OT_ID	4
#define USB_CLK_ID		5

#define CONTROL_ABSENT	0
#define CONTROL_RDONLY	1
#define CONTROL_RDWR	3

#define CLK_FREQ_CTRL	0
#define CLK_VLD_CTRL	2

#define COPY_CTRL	0
#define CONN_CTRL	2
#define OVRLD_CTRL	4
#define CLSTR_CTRL	6
#define UNFLW_CTRL	8
#define OVFLW_CTRL	10

#define SYNCLIST_SIZE 8
#define SYNCLIST_SYNC_START_LEVEL	(SYNCLIST_SIZE / 2)
#define SYNCLIST_ENTRY_MIN_FRAMES	2048
#define SYNCLIST_ENTRY_SWITCH_LEVEL	512


#define SYNCLIST_ERR_OK				0
#define SYNCLIST_ERR_LIST_EMPTY		-1
#define SYNCLIST_ERR_LIST_FULL		-2
#define SYNCLIST_ERR_ENTRY_FULL		-3
#define SYNCLIST_ERR_RATE_MISMATCH	-4
#define SYNCLIST_ERR_LOCK			-5
#define SYNCLIST_ERR_BAD_ENTRY		-6

struct uac2_req {
	struct uac2_rtd_params *pp; /* parent param */
	struct usb_request *req;
	unsigned int index;
};


struct uac2_rtd_stat {
	ktime_t			last_report_tstamp;
	unsigned int	xfer_count;
	unsigned int	xfer_complete_late_count;
	unsigned int	xfer_sync_count;
	unsigned int	xfer_nosync_count;
	unsigned int	xfer_sync_late_count;
};


struct uac2_rtd_params {
	struct snd_uac2_chip *uac2; /* parent chip */
	bool ep_enabled; /* if the ep is enabled */

	struct snd_pcm_substream *ss;

	/* Ring buffer */
	ssize_t hw_ptr;

	void *rbuf;
	void *rbuf_aligned;						// Aligned to USB_REQUEST_BUF_ALIGNMENT

	unsigned int	framesize;				// Sample frame size in bytes

	unsigned int	xfer_freq;				// Transfers frequency in Hz
	unsigned int	ureq_per_xfer;			// Number of USB request per transfer
	struct uac2_req	ureq[USB_REQUESTS];		// List of USB requests

	unsigned int	max_pkt_frames;			// Max sample frames per isoch packet
	unsigned int	max_xfer_frames;		// Max sample frames per transfer

	unsigned int	max_pkt_size;			// Max bytes per isoch packet
	unsigned int	max_xfer_size;			// Max bytes per transfer

	unsigned int	max_pkt_size_aligned;	// Number of bytes occupied by packet in rbuf
											// It's max_pkt_size rounded up tothe next USB_REQUEST_BUF_ALIGNMENT

	ktime_t			last_copmlete_tstamp;	// Timestamp when last comppletion routing was called

	struct uac2_rtd_stat stat;				// Some statistics

	spinlock_t		lock;					// Lock
};


struct uac2_sync_entry {
	ktime_t tstamp_delta;
	snd_pcm_uframes_t frames_delta;
	unsigned int nominal_srate;
	unsigned int num_callbacks;
};


struct uac2_synclist_stat {
	unsigned int reset_count;

	unsigned int producer_drop_bad_count;
	unsigned int producer_conv_error_count;
	unsigned int producer_full_error_count;
	unsigned int producer_clce_error_count;
	unsigned int producer_lock_error_count;

	unsigned int consumer_drop_bad_count;
	unsigned int consumer_empt_error_count;
	unsigned int consumer_clce_error_count;
	unsigned int consumer_lock_error_count;
};


struct uac2_synclist {
	struct uac2_sync_entry list[SYNCLIST_SIZE];	// List of sync entries ready for consumer
	struct uac2_sync_entry acc;					// Sync entry used to accumulate incoming data before adding it to
	atomic_t head;
	atomic_t tail;

	struct uac2_synclist_stat stat;
};


struct snd_uac2_debug_pcm {
	bool					write_enabled;
	unsigned int			position;
	unsigned int			size;
	unsigned char *			buffer;
	struct snd_uac2_chip *	uac2;
};


struct snd_uac2_chip {
	struct uac2_rtd_params p_prm;
	struct uac2_rtd_params c_prm;

	struct snd_card *card;
	struct snd_pcm *pcm;

	atomic_t				cp_xfer_diff;			// Difference between capture and render transfers,
													// used to catch host streaming stop

	bool					c_host_streaming;
	unsigned int			c_cont_empty_xfers;		// Number of continuous empty capture transfers

	bool					p_sync_reset;			// Set to ask isoch completion routine to reset synchronization

	unsigned int			p_xfer_nsrate_frames;	// Frames per xfer for nominal srate
	unsigned int			p_xfer_nsrate_residue;	// Residue of frames per xfer for nominal srate

	unsigned int			p_xfer_ssrate_frames;	// Frames per xfer for sync srate
	unsigned int			p_xfer_ssrate_residue;	// Residue of frames per xfer for sync srate

	unsigned int			p_residue_acc;			// Accumulator for residue values

	bool					p_sync_in_use;			// Do we use sync list
	struct uac2_synclist	p_synclist;				// Ring buffer of sync entries
	struct uac2_sync_entry	p_sync_entry;			// Copy of sync list entry currently in use

	ktime_t					p_sync_tstamp;			// Timestamp of sync period start
	unsigned int			p_sync_scheduled;		// Number of frames scheduled since the period start

	unsigned int			p_sync_nsrate;				// Nominal srate for playback
	unsigned int			p_sync_nsrate_conv_residue;	// Residue from sample rate conversion when adding data to synclist

	struct dentry *				dentry_root;
	struct snd_uac2_debug_pcm	dfile_p_alsa;
	struct snd_uac2_debug_pcm	dfile_c_alsa;
};

#define BUFF_SIZE_MAX	(PAGE_SIZE * 16)
#define PRD_SIZE_MAX	PAGE_SIZE
#define MIN_PERIODS	4

static struct snd_pcm_hardware uac2_pcm_hardware = {
	.info = SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_BLOCK_TRANSFER
		 | SNDRV_PCM_INFO_MMAP | SNDRV_PCM_INFO_MMAP_VALID
		 | SNDRV_PCM_INFO_PAUSE | SNDRV_PCM_INFO_RESUME,
	.rates = SNDRV_PCM_RATE_CONTINUOUS,
	.periods_max = BUFF_SIZE_MAX / PRD_SIZE_MAX,
	.buffer_bytes_max = BUFF_SIZE_MAX,
	.period_bytes_max = PRD_SIZE_MAX,
	.periods_min = MIN_PERIODS,
};

struct audio_dev {
	u8 ac_intf, ac_alt;
	u8 as_out_intf, as_out_alt;
	u8 as_in_intf, as_in_alt;

	struct usb_ep *in_ep, *out_ep;
	struct usb_function func;
	struct usb_gadget *gadget;

	/* The ALSA Sound Card it represents on the USB-Client side */
	struct snd_uac2_chip uac2;
};

static inline
struct audio_dev *func_to_agdev(struct usb_function *f)
{
	return container_of(f, struct audio_dev, func);
}

static inline
struct audio_dev *uac2_to_agdev(struct snd_uac2_chip *u)
{
	return container_of(u, struct audio_dev, uac2);
}

static inline
struct f_uac2_opts *agdev_to_uac2_opts(struct audio_dev *agdev)
{
	return container_of(agdev->func.fi, struct f_uac2_opts, func_inst);
}

static inline
uint num_channels(uint chanmask)
{
	uint num = 0;

	while (chanmask) {
		num += (chanmask & 1);
		chanmask >>= 1;
	}

	return num;
}


static inline unsigned int
agdev_synclist_get_size(struct uac2_synclist *synclist)
{
	return sizeof(synclist->list) / sizeof(synclist->list[0]);
}


static inline unsigned int
agdev_synclist_consumer_get_available(struct uac2_synclist *synclist)
{
	const unsigned int head = atomic_read(&synclist->head);
	const unsigned int tail = atomic_read(&synclist->tail);
	const unsigned int size = agdev_synclist_get_size(synclist);

	return (head - tail + size) % size;
}


static inline unsigned int
agdev_synclist_get_prev(struct uac2_synclist *synclist, unsigned int index)
{
	return (index - 1) % agdev_synclist_get_size(synclist);
}


static inline unsigned int
agdev_synclist_get_next(struct uac2_synclist *synclist, unsigned int index)
{
	return (index + 1) % agdev_synclist_get_size(synclist);
}


static inline int
agdev_synclist_push(struct uac2_synclist *synclist, const struct uac2_sync_entry *entry)
{
	const unsigned int head = atomic_read(&synclist->head);
	const unsigned int tail = atomic_read(&synclist->tail);
	const unsigned int head_next = agdev_synclist_get_next(synclist, head);
	int result;

	if (head_next == tail)
		return SYNCLIST_ERR_LIST_FULL;	// No more place

	// Write entry to the current head
	synclist->list[head] = *entry;

	// Move head forward, only the producer can move head, so the cmpxchg
	// must always succeeded
	result = atomic_cmpxchg(&synclist->head, head, head_next) == head ? SYNCLIST_ERR_OK : SYNCLIST_ERR_LOCK;
	WARN_ON(result != SYNCLIST_ERR_OK);

	return result;
}


static inline int
agdev_synclist_pop(struct uac2_synclist *synclist, struct uac2_sync_entry *entry)
{
	const unsigned int head = atomic_read(&synclist->head);
	const unsigned int tail = atomic_read(&synclist->tail);
	const unsigned int tail_next = agdev_synclist_get_next(synclist, tail);
	int result;

	if (tail == head)
		return SYNCLIST_ERR_LIST_EMPTY;	// List is empty

	// Read entry from current tail
	*entry = synclist->list[tail];

	// Move tail forward
	result = atomic_cmpxchg(&synclist->tail, tail, tail_next) == tail ? SYNCLIST_ERR_OK : SYNCLIST_ERR_LOCK;
	WARN_ON(result != SYNCLIST_ERR_OK);

	return result;
}


static inline void
agdev_synclist_drop_all(struct uac2_synclist *synclist)
{
	// Consume all available entries
	atomic_set(&synclist->tail, atomic_read(&synclist->head));
}


static inline void
agdev_synclist_clear_producer_stat(struct uac2_synclist *synclist)
{
	synclist->stat.producer_drop_bad_count = 0;
	synclist->stat.producer_conv_error_count = 0;
	synclist->stat.producer_full_error_count = 0;
	synclist->stat.producer_clce_error_count = 0;
	synclist->stat.producer_lock_error_count = 0;
}


static inline void
agdev_synclist_clear_consumer_stat(struct uac2_synclist *synclist)
{
	synclist->stat.consumer_drop_bad_count = 0;
	synclist->stat.consumer_empt_error_count = 0;
	synclist->stat.consumer_clce_error_count = 0;
	synclist->stat.consumer_lock_error_count = 0;
}


static inline void
agdev_synclist_clear_stat(struct uac2_synclist *synclist)
{
	synclist->stat.reset_count = 0;
	agdev_synclist_clear_producer_stat(synclist);
	agdev_synclist_clear_consumer_stat(synclist);
}


static inline int
agdev_synclist_coalese_entry(struct uac2_sync_entry *entry, struct snd_pcm_sync_stream_syncdata *syncdata)
{
	if (entry->nominal_srate == 0)
	{
		WARN_ON(ktime_to_ns(entry->tstamp_delta) != 0);
		WARN_ON(entry->num_callbacks != 0);

		entry->tstamp_delta = syncdata->tstamp_delta;
		entry->frames_delta = syncdata->frames_delta;
		entry->nominal_srate = syncdata->nominal_srate;
		entry->num_callbacks = 1;
	} else {
		if (entry->nominal_srate != syncdata->nominal_srate)
			return SYNCLIST_ERR_RATE_MISMATCH;

		if (entry->frames_delta >= SYNCLIST_ENTRY_MIN_FRAMES)
			return SYNCLIST_ERR_ENTRY_FULL;

		entry->frames_delta += syncdata->frames_delta;
		entry->tstamp_delta = ktime_add(entry->tstamp_delta, syncdata->tstamp_delta);
		entry->num_callbacks++;
	}
	return SYNCLIST_ERR_OK;
}


static inline int
agdev_synclist_convert_entry(struct uac2_sync_entry *entry, unsigned int target_srate, unsigned int *frames_residue)
{
	if (entry->nominal_srate != target_srate) {
		const unsigned int frames = entry->frames_delta * target_srate;
		entry->frames_delta = frames / entry->nominal_srate;
		*frames_residue += frames % entry->nominal_srate;
		if (*frames_residue >= entry->nominal_srate)
		{
			entry->frames_delta++;
			*frames_residue -= entry->nominal_srate;
		}
		entry->nominal_srate = target_srate;
	}
	return SYNCLIST_ERR_OK;
}


static inline void
agdev_synclist_clear_entry(struct uac2_sync_entry *entry)
{
	entry->tstamp_delta = ns_to_ktime(0);
	entry->frames_delta = 0;
	entry->nominal_srate = 0;
	entry->num_callbacks = 0;
}


static inline void
agdev_synclist_init(struct uac2_synclist *synclist)
{
	atomic_set(&synclist->tail, 0);
	atomic_set(&synclist->head, 0);
	agdev_synclist_clear_entry(&synclist->acc);
	agdev_synclist_clear_stat(synclist);
}


static inline void
agdev_synclist_trace_entry(struct device *dev, struct uac2_sync_entry *entry)
{
	const s64 tstamp_delta_us = ktime_to_us(entry->tstamp_delta);

	if (tstamp_delta_us == 0) {
		dev_err(dev, "%s:%d ERR: fdelta=%lu, tsdelta=%llu, callbacks=%d, nsrate=%d, srate=inf\n",
			__func__, __LINE__,
			entry->frames_delta, tstamp_delta_us, entry->num_callbacks, entry->nominal_srate);
	} else {
		u64 srate = (u64)entry->frames_delta * NSEC_PER_SEC;
		do_div(srate, ktime_to_ns(entry->tstamp_delta));

		dev_info(dev, "%s:%d INFO: fdelta=%lu, tsdelta=%llu, callbacks=%d, nsrate=%d, srate=%llu\n",
			__func__, __LINE__,
			entry->frames_delta, tstamp_delta_us, entry->num_callbacks, entry->nominal_srate, srate);
	}
}


static inline bool
agdev_synclist_is_entry_good(struct device * dev, struct uac2_sync_entry *entry)
{
	if (ktime_to_us(entry->tstamp_delta) == 0LL) {
		dev_err(dev, "%s:%d ERR: Sync data: fdelta=%lu, tsdelta=%lld, nsrate=%d\n",
			__func__, __LINE__,
			entry->frames_delta, ktime_to_us(entry->tstamp_delta), entry->nominal_srate);
		return false;
	} else {
		const int min_nominal_srate = ((entry->nominal_srate / MSEC_PER_SEC) - 2) * MSEC_PER_SEC;
		const int max_nominal_srate = ((entry->nominal_srate / MSEC_PER_SEC) + 2) * MSEC_PER_SEC;
		u64 ssrate = (u64)entry->frames_delta * NSEC_PER_SEC;
		do_div(ssrate, ktime_to_ns(entry->tstamp_delta));
		if (ssrate < min_nominal_srate || ssrate > max_nominal_srate) {
			dev_warn(dev, "%s:%d WARN: Sync data out of tolerance: fdelta=%lu, tsdelta=%lld, nsrate=%d, ssrate=%lld\n",
				__func__, __LINE__,
				entry->frames_delta, ktime_to_us(entry->tstamp_delta), entry->nominal_srate, ssrate);
			return false;
		}
	}
	return true;
}


static inline void
snd_uac2_init_sync(struct snd_uac2_chip *uac2)
{
	dev_info(NULL, "%s:%d INFO: init synchronization\n",
		__func__, __LINE__);

	uac2->p_sync_in_use = false;
	uac2->p_sync_scheduled = 0;
	uac2->p_sync_tstamp = ns_to_ktime(0);
	uac2->p_sync_nsrate = agdev_to_uac2_opts(uac2_to_agdev(uac2))->srate;
	uac2->p_sync_nsrate_conv_residue = 0;

	agdev_synclist_init(&uac2->p_synclist);
}


static inline void
snd_uac2_query_reset_sync(struct snd_uac2_chip *uac2)
{
	if (!uac2->p_sync_reset) {
		dev_info(uac2->card->dev, "%s:%d INFO: Sync reset scheduled\n",
			__func__, __LINE__);
		uac2->p_sync_reset = true;
	}
}


static inline bool
snd_uac2_is_sync_reset_pending(struct snd_uac2_chip *uac2)
{
	return uac2->p_sync_reset;
}


static inline void
agdev_as_intf_reset_stat(struct uac2_rtd_stat *stat) {
	stat->last_report_tstamp = ktime_get();
	stat->xfer_count = 0;
	stat->xfer_complete_late_count = 0;
	stat->xfer_sync_count = 0;
	stat->xfer_nosync_count = 0;
	stat->xfer_sync_late_count = 0;
};


static void
agdev_iso_complete(struct usb_ep *ep, struct usb_request *req);

static int
agdev_iso_alloc_xfer(struct uac2_rtd_params *prm, unsigned int xfer_index, struct usb_ep *ep)
{
	const unsigned int req_index_begin = xfer_index * prm->ureq_per_xfer;
	const unsigned int req_index_end = req_index_begin + prm->ureq_per_xfer;
	int ix;
	int ret = 0;
	for (ix = req_index_begin; ix < req_index_end; ++ix) {
		struct uac2_req *ureq = &prm->ureq[ix];
		if (!ureq->req) {
			struct usb_request *req = usb_ep_alloc_request(ep, GFP_ATOMIC);
			if (req == NULL) {
				ret = -ENOMEM;
				break;
			}

			ureq->req = req;
			ureq->pp = prm;
			ureq->index = ix;

			req->zero = 0;
			req->context = ureq;
			req->buf = prm->rbuf_aligned + ix * prm->max_pkt_size_aligned;
			if ((ix % prm->ureq_per_xfer) == (prm->ureq_per_xfer - 1))
				req->complete = agdev_iso_complete;
			else
				req->complete = NULL;

			dev_info(prm->uac2->card->dev, "%s:%d INFO: Allocated isoch ureq: xfer_index=%d, pkt_index=%d, buf=%p, callback=%p\n",
				__func__, __LINE__, xfer_index, ix, req->buf, req->complete);
		}
	}
	return ret;
}


static inline void
agdev_iso_fill_playback_xfer(struct uac2_rtd_params *prm, unsigned int xfer_index, unsigned int xfer_frames)
{
	struct device *dev = prm->uac2->card->dev;
	const unsigned int req_index_begin = xfer_index * prm->ureq_per_xfer;
	const unsigned int req_index_end = req_index_begin + prm->ureq_per_xfer;
	const unsigned int req_frames = xfer_frames / prm->ureq_per_xfer;
	const unsigned int req_frames_residue = xfer_frames % prm->ureq_per_xfer;
	unsigned int residue = 0;
	unsigned int ix;
	for (ix = req_index_begin; ix < req_index_end; ++ix) {
		struct usb_request *req = prm->ureq[ix].req;
		req->length = req_frames * prm->framesize;
		residue += req_frames_residue;
		if (residue >= prm->ureq_per_xfer) {
			req->length += prm->framesize;
			residue -= prm->ureq_per_xfer;
		}
		if (unlikely(req->length > prm->max_pkt_size)) {
			dev_err(dev, "%s:%d ERR: overflow: req->length=%d, max_pkt_size=%d\n",
				__func__, __LINE__, req->length, prm->max_pkt_size);
			req->length = prm->max_pkt_size;
		}
		req->actual = req->length;
	}
	BUG_ON(residue != 0);
}


static inline void
agdev_iso_fill_capture_xfer(struct uac2_rtd_params *prm, unsigned int xfer_index)
{
	const unsigned int req_index_begin = xfer_index * prm->ureq_per_xfer;
	const unsigned int req_index_end = req_index_begin + prm->ureq_per_xfer;
	unsigned int ix;
	for (ix = req_index_begin; ix < req_index_end; ++ix) {
		struct usb_request *req = prm->ureq[ix].req;
		req->length = prm->max_pkt_size;
		req->actual = 0;
	}
}


static inline void
agdev_iso_queue_xfer(struct uac2_rtd_params *prm, unsigned int xfer_index, struct usb_ep *ep)
{
	const unsigned int req_index_begin = xfer_index * prm->ureq_per_xfer;
	const unsigned int req_index_end = req_index_begin + prm->ureq_per_xfer;
	unsigned int ix;
	int ret = 0;
	for (ix = req_index_begin; ix < req_index_end; ++ix) {
		struct usb_request *req = prm->ureq[ix].req;
		ret = usb_ep_queue(ep, req, GFP_ATOMIC);
		if (ret) {
			dev_err(prm->uac2->card->dev, "%s:%d ERR: Failed to queue USB request: xfer=%d, req=%d, ret=%d\n",
				__func__, __LINE__, xfer_index, ix, ret);
		}
	}
}


static inline void
agdev_iso_free_xfer(struct uac2_rtd_params *prm, unsigned int xfer_index, struct usb_ep *ep)
{
	const unsigned int req_index_begin = xfer_index * prm->ureq_per_xfer;
	const unsigned int req_index_end = req_index_begin + prm->ureq_per_xfer;
	unsigned int ix;
	for (ix = req_index_begin; ix < req_index_end; ++ix) {
		struct uac2_req *ureq = &prm->ureq[ix];
		if (ureq->req) {
			usb_ep_dequeue(ep, ureq->req);
			usb_ep_free_request(ep, ureq->req);
			ureq->req = NULL;
		}
	}
}


static inline bool
agdev_iso_xfer_is_shutting_down(struct uac2_rtd_params *prm, unsigned int xfer_index)
{
	const unsigned int req_index_begin = xfer_index * prm->ureq_per_xfer;
	const unsigned int req_index_end = req_index_begin + prm->ureq_per_xfer;
	bool is_playback = prm == &prm->uac2->p_prm;
	unsigned int ix;
	bool is_shutting_down = false;
	for (ix = req_index_begin; ix < req_index_end; ++ix) {
		struct usb_request *req = prm->ureq[ix].req;
		if (req && req->status) {
			if (req->status == -ESHUTDOWN)
				is_shutting_down = true;
			if (is_playback || req->status != -ENODATA) {
				dev_warn(prm->uac2->card->dev, "%s:%d WARN: playback=%d, xfer=%d, req=%d, status=%d, %d/%d\n",
					__func__, __LINE__, is_playback, xfer_index, ix % prm->ureq_per_xfer, req->status, req->actual, req->length);
			}
		}
	}
	return is_shutting_down;
}


static inline unsigned int
agdev_iso_get_xfer_length(struct uac2_rtd_params *prm, unsigned int xfer_index)
{
	const unsigned int req_index_begin = xfer_index * prm->ureq_per_xfer;
	const unsigned int req_index_end = req_index_begin + prm->ureq_per_xfer;
	unsigned int ix;
	unsigned int xfer_length = 0;
	for (ix = req_index_begin; ix < req_index_end; ++ix) {
		struct uac2_req *ureq = &prm->ureq[ix];
		if (ureq->req) {
			xfer_length += ureq->req->length;
		}
	}
	return xfer_length;
}


static inline unsigned int
agdev_iso_get_xfer_actual(struct uac2_rtd_params *prm, unsigned int xfer_index)
{
	const unsigned int req_index_begin = xfer_index * prm->ureq_per_xfer;
	const unsigned int req_index_end = req_index_begin + prm->ureq_per_xfer;
	unsigned int ix;
	unsigned int xfer_actual = 0;
	for (ix = req_index_begin; ix < req_index_end; ++ix) {
		struct uac2_req *ureq = &prm->ureq[ix];
		if (ureq->req) {
			xfer_actual += ureq->req->actual;
		}
	}
	return xfer_actual;
}


static inline void
agdev_iso_copy_data_from_alsa(struct uac2_rtd_params *prm, unsigned int xfer_index, unsigned int hw_ptr)
{
	struct snd_pcm_runtime *runtime = prm->ss->runtime;
	const unsigned int req_index_begin = xfer_index * prm->ureq_per_xfer;
	const unsigned int req_index_end = req_index_begin + prm->ureq_per_xfer;
	unsigned int size_till_wrap = runtime->dma_bytes - hw_ptr;
	unsigned int data_size = 0;
	unsigned int ix;
	for (ix = req_index_begin; ix < req_index_end; ++ix) {
		struct usb_request *req = prm->ureq[ix].req;
		if (unlikely(size_till_wrap < req->actual)) {
			memcpy(req->buf, runtime->dma_area + hw_ptr, size_till_wrap);
			memcpy(req->buf + size_till_wrap, runtime->dma_area, req->actual - size_till_wrap);
		} else {
			memcpy(req->buf, runtime->dma_area + hw_ptr, req->actual);
		}
		data_size += req->actual;
		hw_ptr = (hw_ptr + req->actual) % runtime->dma_bytes;
		size_till_wrap = runtime->dma_bytes - hw_ptr;
	}
}


static inline void
agdev_iso_copy_data_to_alsa(struct uac2_rtd_params *prm, unsigned int xfer_index, unsigned int hw_ptr)
{
	struct snd_pcm_runtime *runtime = prm->ss->runtime;
	const unsigned int req_index_begin = xfer_index * prm->ureq_per_xfer;
	const unsigned int req_index_end = req_index_begin + prm->ureq_per_xfer;
	unsigned int size_till_wrap = runtime->dma_bytes - hw_ptr;
	unsigned int ix;
	for (ix = req_index_begin; ix < req_index_end; ++ix) {
		struct usb_request *req = prm->ureq[ix].req;
		if (unlikely(size_till_wrap < req->actual)) {
			memcpy(runtime->dma_area + hw_ptr, req->buf, size_till_wrap);
			memcpy(runtime->dma_area, req->buf + size_till_wrap, req->actual - size_till_wrap);
		} else {
			memcpy(runtime->dma_area + hw_ptr, req->buf, req->actual);
		}
		hw_ptr = (hw_ptr + req->actual) % runtime->dma_bytes;
		size_till_wrap = runtime->dma_bytes - hw_ptr;
	}
}


#ifdef CONFIG_USB_CONFIGFS_F_UAC2_AZ01_DEBUGFS
static inline void
agdev_copy_iso_data_to_debug_pcm_file(struct uac2_rtd_params *prm, unsigned int xfer_index, struct snd_uac2_debug_pcm *dfile)
{
	const unsigned int req_index_begin = xfer_index * prm->ureq_per_xfer;
	const unsigned int req_index_end = req_index_begin + prm->ureq_per_xfer;
	unsigned int size_till_wrap = dfile->size - dfile->position;
	unsigned int ix;

	if (!dfile->write_enabled)
		return;

	for (ix = req_index_begin; ix < req_index_end; ++ix) {
		struct usb_request *req = prm->ureq[ix].req;
		if (unlikely(size_till_wrap < req->actual)) {
			memcpy(dfile->buffer + dfile->position, req->buf, size_till_wrap);
			memcpy(dfile->buffer, req->buf + size_till_wrap, req->actual - size_till_wrap);
		} else {
			memcpy(dfile->buffer + dfile->position, req->buf, req->actual);
		}
		dfile->position = (dfile->position + req->actual) % dfile->size;
		size_till_wrap = dfile->size - dfile->position;
	}
}


static inline void
agdev_copy_alsa_data_to_debug_pcm_file(struct uac2_rtd_params *prm, unsigned int hw_ptr, unsigned int size, struct snd_uac2_debug_pcm *dfile)
{
	struct snd_pcm_runtime *runtime = prm->ss->runtime;

	if (!dfile->write_enabled)
		return;

	hw_ptr %= runtime->dma_bytes;
	dfile->position %= dfile->size;

	while (size > 0) {
		unsigned int src_size_till_wrap = runtime->dma_bytes - hw_ptr;
		unsigned int dst_size_till_wrap = dfile->size - dfile->position;
		unsigned int size_to_copy = min_t(unsigned int, src_size_till_wrap, dst_size_till_wrap);
		size_to_copy = min_t(unsigned int, size_to_copy, size);

		memcpy(dfile->buffer + dfile->position, runtime->dma_area + hw_ptr, size_to_copy);

		hw_ptr = (hw_ptr + size_to_copy) % runtime->dma_bytes;
		dfile->position = (dfile->position + size_to_copy) % dfile->size;
		size -= size_to_copy;
	}
}
#endif


// static inline void
// agdev_iso_xfer_clear(struct uac2_rtd_params *prm, unsigned int xfer_index)
// {
//	const unsigned int req_index_begin = xfer_index * prm->ureq_per_xfer;
//	const unsigned int req_index_end = req_index_begin + prm->ureq_per_xfer;
//	unsigned int ix;
//	for (ix = req_index_begin; ix < req_index_end; ++ix) {
//		struct usb_request *req = prm->ureq[ix].req;
//		memset(req->buf, 0, req->actual);
//	}
// }


static inline void
agdev_iso_complete_reset_sync(struct snd_uac2_chip *uac2)
{
	uac2->p_sync_in_use = false;
	uac2->p_sync_scheduled = 0;
	uac2->p_sync_tstamp = ns_to_ktime(0);
	agdev_synclist_drop_all(&uac2->p_synclist);
	uac2->p_synclist.stat.reset_count++;
	//agdev_synclist_clear_stat(&uac2->p_synclist);
}


static inline int
agdev_iso_complete_pop_sync_entry(struct snd_uac2_chip *uac2, struct uac2_sync_entry *entry)
{
	struct device *dev = uac2->card->dev;
	struct uac2_synclist *synclist = &uac2->p_synclist;
	struct uac2_synclist_stat *stat = &synclist->stat;
	int ret = agdev_synclist_pop(synclist, entry);
	if (ret == SYNCLIST_ERR_OK) {
		if (!agdev_synclist_is_entry_good(dev, entry)) {
			if (stat->consumer_drop_bad_count++ == 0) {
				dev_warn(dev, "%s:%d WARN: Bad sync entry\n",
					__func__, __LINE__);
				agdev_synclist_trace_entry(dev, entry);
				ret = SYNCLIST_ERR_BAD_ENTRY;
			}
		}
	} else {
		if (ret == SYNCLIST_ERR_LIST_EMPTY) {
			if (stat->consumer_empt_error_count++ == 0) {
				dev_warn(dev, "%s:%d WARN: Sync list empty\n",
					__func__, __LINE__);
			}
		} else if (ret == SYNCLIST_ERR_LOCK) {
			if (stat->consumer_lock_error_count++ == 0) {
				dev_err(dev, "%s:%d ERR: Synclist read lock error\n",
					__func__, __LINE__);
			}
		} else {
			dev_err(dev, "%s:%d ERR: Synclist unknown read error: ret=%d\n",
				__func__, __LINE__, ret);
		}
	}
	return ret;
}


static void
agdev_iso_complete(struct usb_ep *ep, struct usb_request *req)
{
	unsigned pending;
	unsigned long flags;
	unsigned int hw_ptr;
	bool update_alsa = false;
	struct uac2_req *ur = req->context;
	struct snd_pcm_substream *substream;
	struct uac2_rtd_params *prm = ur->pp;
	struct snd_uac2_chip *uac2 = prm->uac2;
	struct device *dev = uac2->card->dev;
	const bool is_playback = prm == &uac2->p_prm;
	const ktime_t tstamp = ktime_get();
	const unsigned int xfer_index = ((ur->index + 1) / prm->ureq_per_xfer) - 1;
	unsigned int xfer_frames;
	s64 xfer_complete_interval_us;
	bool report = false;

	if (xfer_index >= USB_XFERS) {
		dev_err(dev, "%s:%d ERR: playback=%d, xfer_index=%d\n",
			__func__, __LINE__, is_playback, xfer_index);
		return;
	}

	/* i/f shutting down */
	if (!prm->ep_enabled || agdev_iso_xfer_is_shutting_down(prm, xfer_index)) {
		dev_warn(dev, "%s:%d WARN: playback=%d, shutting down\n",
			__func__, __LINE__, is_playback);
		return;
	}

	spin_lock_irqsave(&prm->lock, flags);

	// Time for report output?
	if (ktime_to_ns(ktime_sub(tstamp, prm->stat.last_report_tstamp)) > NSEC_PER_SEC) {
		report = true;
		prm->stat.last_report_tstamp = tstamp;
	}

	prm->stat.xfer_count++;

	xfer_complete_interval_us = ktime_to_us(ktime_sub(tstamp, prm->last_copmlete_tstamp));
	if (unlikely(xfer_complete_interval_us < USB_XFER_INTERVAL_MIN_US ||
				 xfer_complete_interval_us > USB_XFER_INTERVAL_MAX_US))
	{
		prm->stat.xfer_complete_late_count++;
	}
	prm->last_copmlete_tstamp = tstamp;

	if (is_playback) {
		struct uac2_synclist *synclist = &uac2->p_synclist;
		struct uac2_sync_entry *entry = NULL;
		unsigned int frames_delta;
		ktime_t tstamp_delta;

		int cp_xfer_diff = atomic_sub_return(1, &uac2->cp_xfer_diff);

		// Sync reset flag set?
		if (uac2->p_sync_reset && uac2->c_host_streaming) {
			dev_info(uac2->card->dev, "%s:%d INFO: resetting synchronization\n",
				__func__, __LINE__);
			agdev_iso_complete_reset_sync(uac2);
			uac2->p_sync_reset = false;
		}

		// Do we use synclist now?
		if (!uac2->p_sync_in_use) {
			// Check if at least SYNCLIST_SYNC_START_LEVEL sync entries are available
			if (uac2->c_host_streaming &&
			    agdev_synclist_consumer_get_available(synclist) >= SYNCLIST_SYNC_START_LEVEL) {
				int ret;
				// Skip all bad entries if any
				do {
					ret = agdev_iso_complete_pop_sync_entry(uac2, &uac2->p_sync_entry);
				} while (ret == SYNCLIST_ERR_BAD_ENTRY);

				if (ret == SYNCLIST_ERR_OK) {
					u64 ssrate;

					entry = &uac2->p_sync_entry;

					uac2->p_sync_in_use = true;

					uac2->p_sync_tstamp = tstamp;
					uac2->p_sync_scheduled = 0;

					ssrate = (u64)entry->frames_delta * NSEC_PER_SEC;
					do_div(ssrate, ktime_to_ns(entry->tstamp_delta));

					uac2->p_xfer_ssrate_frames  = (unsigned int)ssrate / prm->xfer_freq;
					uac2->p_xfer_ssrate_residue = (unsigned int)ssrate % prm->xfer_freq;

					dev_info(dev, "%s:%d INFO: ssrate=%lld\n",
						__func__, __LINE__, ssrate);

				} else {
					dev_warn(dev, "%s:%d WARN: Could not start sync, resetting: ret=%d.\n",
						__func__, __LINE__, ret);
					agdev_iso_complete_reset_sync(uac2);
				}
			}
		} else {
			if (!uac2->c_host_streaming || cp_xfer_diff < -4) {
				dev_warn(dev, "%s:%d WARN: Stop using synclist: host not streaming\n",
					__func__, __LINE__);
				agdev_iso_complete_reset_sync(uac2);
			}
		}

		// Do we use synclist now?
		if (uac2->p_sync_in_use) {
			// Get our sync entry
			entry = &uac2->p_sync_entry;
			// how many frames left from current sync period
			frames_delta = entry->frames_delta - uac2->p_sync_scheduled;
			// Timestamp delta since sync period start
			tstamp_delta = ktime_sub(tstamp, uac2->p_sync_tstamp);

			// Check if this transfer has completed too late
			if (ktime_compare(tstamp_delta, entry->tstamp_delta) >= 0 &&
				frames_delta != 0) {
				// This transfer completed later than sync period.
				dev_warn(dev, "%s:%d WARN: Stop using synclist: transfer completion is too late\n",
					__func__, __LINE__);
				agdev_iso_complete_reset_sync(uac2);
			}
		}

		// Do we use synclist now?
		if (uac2->p_sync_in_use) {
			// Get our sync entry
			entry = &uac2->p_sync_entry;
			// how many frames left from current sync period
			frames_delta = entry->frames_delta - uac2->p_sync_scheduled;
			// timestamp delta since sync period start
			tstamp_delta = ktime_sub(tstamp, uac2->p_sync_tstamp);
			// How much time left within this sync period
			tstamp_delta = ktime_sub(entry->tstamp_delta, tstamp_delta);

			// check if we are close to sync period end
			if (frames_delta < SYNCLIST_ENTRY_SWITCH_LEVEL ||
				entry->frames_delta < SYNCLIST_ENTRY_SWITCH_LEVEL)
			{
				struct uac2_sync_entry next_entry;
				int ret;
				do {
					ret = agdev_iso_complete_pop_sync_entry(uac2, &next_entry);
				} while (ret == SYNCLIST_ERR_BAD_ENTRY);

				if (ret == SYNCLIST_ERR_OK) {

					next_entry.frames_delta += frames_delta;
					next_entry.tstamp_delta = ktime_add(next_entry.tstamp_delta, tstamp_delta);

					if (agdev_synclist_is_entry_good(dev, &next_entry)) {
						u64 ssrate;

						uac2->p_sync_entry = next_entry;

						uac2->p_sync_tstamp = tstamp;
						uac2->p_sync_scheduled = 0;

						ssrate = (u64)entry->frames_delta * NSEC_PER_SEC;
						do_div(ssrate, ktime_to_ns(entry->tstamp_delta));

						uac2->p_xfer_ssrate_frames  = (unsigned int)ssrate / prm->xfer_freq;
						uac2->p_xfer_ssrate_residue = (unsigned int)ssrate % prm->xfer_freq;
					} else {
						if (synclist->stat.consumer_clce_error_count++ == 0) {
							dev_warn(dev, "%s:%d WARN: Bad sync entry after coalesing, reseting\n",
								__func__, __LINE__);
							agdev_synclist_trace_entry(dev, &next_entry);
							agdev_iso_complete_reset_sync(uac2);
						}
					}
				} else {
					dev_warn(dev, "%s:%d WARN: Failed to get sync entry, reseting: ret=%d\n",
						__func__, __LINE__, ret);
					agdev_iso_complete_reset_sync(uac2);
				}
			}
		}

		// Do we use synclist now?
		if (uac2->p_sync_in_use) {

			xfer_frames = uac2->p_xfer_ssrate_frames;
			uac2->p_residue_acc += uac2->p_xfer_ssrate_residue;

			if (uac2->p_residue_acc / prm->xfer_freq >= 1) {
				xfer_frames++;
				uac2->p_residue_acc -= prm->xfer_freq;
			}

			if (xfer_frames > prm->max_xfer_frames) {
				const unsigned int xfer_pkt_frames_max = DIV_ROUND_UP(xfer_frames, prm->ureq_per_xfer);
				dev_warn(dev, "%s:%d WARN: Transfer size limit hit: xfer_frames=%d, max_xfer_frames=%d\n",
					__func__, __LINE__,
					xfer_frames, prm->max_xfer_frames);
				if (xfer_pkt_frames_max > prm->max_pkt_frames) {
					dev_warn(dev, "%s:%d WARN: Packet size limit hit: xfer_frames=%d, max_xfer_frames=%d, xfer_pkt_frames_max=%d\n",
						__func__, __LINE__,
						xfer_frames, prm->max_xfer_frames, xfer_pkt_frames_max);
					xfer_frames = prm->max_xfer_frames;
				}
				//xfer_frames = prm->max_xfer_frames;
			}

			uac2->p_sync_scheduled += xfer_frames;

			if (report)
				dev_dbg(dev, "%s:%d DBG: playback: xfer=%d, xfer_frames=%d, residue=%05d, xferfreq=%d\n",
					__func__, __LINE__,
					xfer_index, xfer_frames, uac2->p_xfer_ssrate_residue, prm->xfer_freq);
		} else {

			xfer_frames = uac2->p_xfer_nsrate_frames;
			uac2->p_residue_acc += uac2->p_xfer_nsrate_residue;

			if (uac2->p_residue_acc / prm->xfer_freq >= 1) {
				xfer_frames++;
				uac2->p_residue_acc -= prm->xfer_freq;
			}

			if (report)
				dev_dbg(dev, "%s:%d DBG: playback: xfer=%d, xfer_frames=%d, residue=%05d, xferfreq=%d\n",
					__func__, __LINE__,
					xfer_index, xfer_frames, uac2->p_xfer_nsrate_residue, prm->xfer_freq);
		}

		agdev_iso_fill_playback_xfer(prm, xfer_index, xfer_frames);

	} else {
		const unsigned int xfer_size = agdev_iso_get_xfer_actual(prm, xfer_index);

		if (xfer_size % prm->framesize != 0)
			dev_warn(dev, "%s:%d WARN: Not whole number of frames captured: xfer_size=%d\n",
				__func__, __LINE__, xfer_size);

		xfer_frames = xfer_size / prm->framesize;

		if (uac2->c_host_streaming && xfer_frames == 0) {
			uac2->c_cont_empty_xfers++;
		}

		if (uac2->c_host_streaming && uac2->c_cont_empty_xfers > USB_XFERS) {
			uac2->c_host_streaming = false;
			dev_info(dev, "%s:%d INFO: Host stopped render streaming\n",
				__func__, __LINE__);
		} else if (!uac2->c_host_streaming && xfer_size != 0) {
			atomic_set(&uac2->cp_xfer_diff, 0);
			uac2->c_cont_empty_xfers = 0;
			uac2->c_host_streaming = true;
			dev_info(dev, "%s:%d INFO: Host started render streaming\n",
				__func__, __LINE__);
		}

		atomic_inc(&uac2->cp_xfer_diff);

		if (report) {
			const unsigned int xfer_reserved_size = agdev_iso_get_xfer_length(prm, xfer_index);
			const unsigned int xfer_reserved_frames = xfer_reserved_size / prm->framesize;

			dev_dbg(dev, "%s:%d DBG: capture: xfer=%d, xfersize=%d, xferframes=%d/%d\n",
				__func__, __LINE__,
				xfer_index, xfer_size, xfer_frames, xfer_reserved_frames);
		}
	}

	substream = prm->ss;

	/* Do nothing if ALSA isn't active */
	if (!substream)
	{
		goto exit;
	}

	pending = prm->hw_ptr % substream->runtime->period_size;
	pending += xfer_frames * prm->framesize;
	if (pending >= substream->runtime->period_size)
		update_alsa = true;

	hw_ptr = prm->hw_ptr;

	/* Pack USB load in ALSA ring buffer */
	if (substream->stream == SNDRV_PCM_STREAM_PLAYBACK) {
		agdev_iso_copy_data_from_alsa(prm, xfer_index, hw_ptr);
#ifdef CONFIG_USB_CONFIGFS_F_UAC2_AZ01_DEBUGFS
		agdev_copy_alsa_data_to_debug_pcm_file(prm, hw_ptr, xfer_frames * prm->framesize, &uac2->dfile_p_alsa);
#endif
	} else {
		agdev_iso_copy_data_to_alsa(prm, xfer_index, hw_ptr);
#ifdef CONFIG_USB_CONFIGFS_F_UAC2_AZ01_DEBUGFS
		agdev_copy_alsa_data_to_debug_pcm_file(prm, hw_ptr, xfer_frames * prm->framesize, &uac2->dfile_c_alsa);
#endif
	}

	prm->hw_ptr = (prm->hw_ptr + xfer_frames * prm->framesize) % substream->runtime->dma_bytes;

	if (report && is_playback) {
		const unsigned int rbframes = substream->runtime->buffer_size;
		const unsigned int hw_ptr_alsa = substream->runtime->status->hw_ptr;
		const unsigned int appl_ptr_alsa = substream->runtime->control->appl_ptr;
		const unsigned int diff = appl_ptr_alsa - hw_ptr_alsa;
		dev_info(dev, "%s:%d INFO: hw=%04d (%04d), appl=%04d (%04d), diff=%04d (%04d)\n",
			__func__, __LINE__,
			hw_ptr_alsa, hw_ptr_alsa % rbframes,
			appl_ptr_alsa, appl_ptr_alsa % rbframes,
			diff, diff % rbframes);
	}

exit:
	spin_unlock_irqrestore(&prm->lock, flags);

	agdev_iso_queue_xfer(prm, xfer_index, ep);

	if (update_alsa)
		snd_pcm_period_elapsed(substream);

	return;
}


#ifdef CONFIG_USB_CONFIGFS_F_UAC2_AZ01_ENABLE_SYNC
static void
alsa_uac2_on_sync_stream_started(void *handle)
{
	struct snd_uac2_chip *uac2 = (struct snd_uac2_chip *) handle;

	dev_info(uac2->card->dev, "%s:%d INFO: Clock stream started\n",
		__func__, __LINE__);

	agdev_synclist_clear_entry(&uac2->p_synclist.acc);
	snd_uac2_query_reset_sync(uac2);
}


static void
alsa_uac2_on_sync_stream_stopped(void *handle)
{
	struct snd_uac2_chip *uac2 = (struct snd_uac2_chip *) handle;

	dev_info(uac2->card->dev, "%s:%d INFO: Clock stream stopped\n",
		__func__, __LINE__);

	agdev_synclist_clear_entry(&uac2->p_synclist.acc);
}


static void
alsa_uac2_on_sync_stream_period_elapsed(void *handle, struct snd_pcm_sync_stream_syncdata *syncdata)
{
	struct snd_uac2_chip *uac2 = (struct snd_uac2_chip *) handle;
	struct device *dev = uac2->card->dev;
	struct uac2_synclist *synclist = &uac2->p_synclist;
	int ret;

	// Check is syncdata is valid
	if (ktime_to_ns(syncdata->tstamp_delta) == 0 ||
		syncdata->nominal_srate == 0) {
		if (synclist->stat.producer_drop_bad_count++ == 0) {
			dev_warn(dev, "%s:%d WARN: Droping invalid sync data: fdelta=%lu, tsdelta=%lld, nsrate=%d\n",
				__func__, __LINE__,
				syncdata->frames_delta, ktime_to_us(syncdata->tstamp_delta), syncdata->nominal_srate);
		}
		return;
	}

	if (snd_uac2_is_sync_reset_pending(uac2)) {
		agdev_synclist_clear_entry(&synclist->acc);
		return;
	}

	ret = agdev_synclist_coalese_entry(&synclist->acc, syncdata);
	if (ret == SYNCLIST_ERR_ENTRY_FULL){
		ret = agdev_synclist_convert_entry(&synclist->acc, uac2->p_sync_nsrate, &uac2->p_sync_nsrate_conv_residue);
		if (ret == SYNCLIST_ERR_OK) {
			ret = agdev_synclist_push(synclist, &synclist->acc);
			if (ret == SYNCLIST_ERR_OK) {
				//agdev_synclist_trace_entry(dev, &synclist->acc);
			} else {
				if (ret == SYNCLIST_ERR_LIST_FULL) {
					// The buffer is full
					if (synclist->stat.producer_full_error_count++ == 0) {
						dev_warn(dev, "%s:%d WARN: Failed to add sync entry, buffer is full\n",
							__func__, __LINE__);
					}
				} else if (ret == SYNCLIST_ERR_LOCK) {
					// Should never happen
					if (synclist->stat.producer_lock_error_count++ == 0) {
						dev_err(dev, "%s:%d ERR: Failed to add sync entry, lock error\n",
							__func__, __LINE__);
					}
				}
				snd_uac2_query_reset_sync(uac2);
			}
		} else {
			if (synclist->stat.producer_conv_error_count++ == 0) {
				dev_warn(dev, "%s:%d WARN: Failed to convert to nominal srate: ret=%d\n",
					__func__, __LINE__, ret);
			}
		}
		agdev_synclist_clear_entry(&synclist->acc);
		agdev_synclist_coalese_entry(&synclist->acc, syncdata);

	} else if (ret != SYNCLIST_ERR_OK) {
		if (synclist->stat.producer_clce_error_count++ == 0) {
			dev_warn(dev, "%s:%d WARN: Failed to coalece sync data: ret=%d\n",
				__func__, __LINE__, ret);
		}
	}
}
#endif


static int
uac2_pcm_trigger(struct snd_pcm_substream *substream, int cmd)
{
	struct snd_uac2_chip *uac2 = snd_pcm_substream_chip(substream);
	struct uac2_rtd_params *prm;
	unsigned long flags;
	int err = 0;

	if (substream->stream == SNDRV_PCM_STREAM_PLAYBACK)
		prm = &uac2->p_prm;
	else
		prm = &uac2->c_prm;

	spin_lock_irqsave(&prm->lock, flags);

	dev_info(uac2->card->dev, "%s:%d INFO: playback=%d, dma_bytes=%d\n",
		__func__, __LINE__, substream->stream == SNDRV_PCM_STREAM_PLAYBACK,
		substream->runtime->dma_bytes);

	/* Reset */
	prm->hw_ptr = 0;

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
		prm->ss = substream;
		break;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
		prm->ss = NULL;
		break;
	default:
		err = -EINVAL;
	}

	spin_unlock_irqrestore(&prm->lock, flags);

	/* Clear buffer after Play stops */
	if (substream->stream == SNDRV_PCM_STREAM_PLAYBACK && !prm->ss)
		memset(prm->rbuf_aligned, 0, prm->max_pkt_size_aligned * USB_REQUESTS);

	return err;
}

static snd_pcm_uframes_t uac2_pcm_pointer(struct snd_pcm_substream *substream)
{
	struct snd_uac2_chip *uac2 = snd_pcm_substream_chip(substream);
	struct uac2_rtd_params *prm;

	if (substream->stream == SNDRV_PCM_STREAM_PLAYBACK)
		prm = &uac2->p_prm;
	else
		prm = &uac2->c_prm;

	return bytes_to_frames(substream->runtime, prm->hw_ptr);
}

static int uac2_pcm_open(struct snd_pcm_substream *substream)
{
	struct snd_uac2_chip *uac2 = snd_pcm_substream_chip(substream);
	struct snd_pcm_runtime *runtime = substream->runtime;
	struct audio_dev *audio_dev;
	struct f_uac2_opts *opts;
	int srate;
	int p_ssize, c_ssize;
	int p_chmask, c_chmask;

	audio_dev = uac2_to_agdev(uac2);
	opts = container_of(audio_dev->func.fi, struct f_uac2_opts, func_inst);
	srate = opts->srate;
	p_ssize = opts->p_ssize;
	c_ssize = opts->c_ssize;
	p_chmask = opts->p_chmask;
	c_chmask = opts->c_chmask;
	uac2->p_residue_acc = 0;

	runtime->hw = uac2_pcm_hardware;
	runtime->hw.rate_min = srate;

	if (substream->stream == SNDRV_PCM_STREAM_PLAYBACK) {
		switch (p_ssize) {
		case 3:
			runtime->hw.formats = SNDRV_PCM_FMTBIT_S24_3LE;
			break;
		case 4:
			runtime->hw.formats = SNDRV_PCM_FMTBIT_S32_LE;
			break;
		default:
			runtime->hw.formats = SNDRV_PCM_FMTBIT_S16_LE;
			break;
		}
		runtime->hw.channels_min = num_channels(p_chmask);
		runtime->hw.period_bytes_min = 2 * uac2->p_prm.max_xfer_size
						/ runtime->hw.periods_min;
	} else {
		switch (c_ssize) {
		case 3:
			runtime->hw.formats = SNDRV_PCM_FMTBIT_S24_3LE;
			break;
		case 4:
			runtime->hw.formats = SNDRV_PCM_FMTBIT_S32_LE;
			break;
		default:
			runtime->hw.formats = SNDRV_PCM_FMTBIT_S16_LE;
			break;
		}
		runtime->hw.channels_min = num_channels(c_chmask);
		runtime->hw.period_bytes_min = 2 * uac2->c_prm.max_xfer_size
						/ runtime->hw.periods_min;
	}

	runtime->hw.rate_max = runtime->hw.rate_min;
	runtime->hw.channels_max = runtime->hw.channels_min;

	snd_pcm_hw_constraint_integer(runtime, SNDRV_PCM_HW_PARAM_PERIODS);

	return 0;
}

/* ALSA cries without these function pointers */
static int uac2_pcm_null(struct snd_pcm_substream *substream)
{
	return 0;
}

static struct snd_pcm_ops uac2_pcm_ops = {
	.open = uac2_pcm_open,
	.close = uac2_pcm_null,
	.trigger = uac2_pcm_trigger,
	.pointer = uac2_pcm_pointer,
	.prepare = uac2_pcm_null,
};

static int snd_uac2_probe(struct audio_dev *audio_dev)
{
	struct snd_uac2_chip *uac2 = &audio_dev->uac2;
	struct snd_card *card;
	struct snd_pcm *pcm;
	struct f_uac2_opts *opts;
	int err;
	int p_chmask, c_chmask;

	opts = container_of(audio_dev->func.fi, struct f_uac2_opts, func_inst);
	p_chmask = opts->p_chmask;
	c_chmask = opts->c_chmask;

	/* Choose any slot, with no id */
	err = snd_card_new(&audio_dev->gadget->dev,
			   -1, NULL, THIS_MODULE, 0, &card);
	if (err < 0)
		return err;

	uac2->card = card;

	/*
	 * Create first PCM device
	 * Create a substream only for non-zero channel streams
	 */
	err = snd_pcm_new(uac2->card, "UAC2 PCM", 0,
			       p_chmask ? 1 : 0, c_chmask ? 1 : 0, &pcm);
	if (err < 0)
		goto snd_fail;

	strcpy(pcm->name, "UAC2 PCM");
	pcm->private_data = uac2;

	uac2->pcm = pcm;

	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_PLAYBACK, &uac2_pcm_ops);
	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_CAPTURE, &uac2_pcm_ops);

	strcpy(card->driver, "UAC2_Gadget");
	strcpy(card->shortname, "UAC2_Gadget");
	sprintf(card->longname, "UAC2_Gadget %i", card->dev->id);

	snd_pcm_set_managed_buffer_all(pcm, SNDRV_DMA_TYPE_CONTINUOUS,
				       NULL, 0, BUFF_SIZE_MAX);

	err = snd_card_register(card);
	if (!err)
		return 0;

snd_fail:
	snd_card_free(card);

	uac2->pcm = NULL;
	uac2->card = NULL;

	return err;
}

static int snd_uac2_remove(struct audio_dev *audio_dev)
{
	struct snd_card *card = audio_dev->uac2.card;

	if (card)
		snd_card_free(card);

	return 0;
}

#ifdef CONFIG_USB_CONFIGFS_F_UAC2_AZ01_DEBUGFS
static int debug_file_open(struct inode *inode, struct file *fp)
{
	struct snd_uac2_debug_pcm *dfile = inode->i_private;

	dfile->write_enabled = false;
	fp->private_data = dfile;

	return 0;
}


static int debug_file_release(struct inode *inode, struct file *fp)
{
	struct snd_uac2_debug_pcm *dfile = inode->i_private;

	dfile->position = 0;
	dfile->write_enabled = true;

	return 0;
}


static ssize_t debug_file_read(struct file *fp,	char __user *user_buffer, size_t count, loff_t *position)
{
	struct snd_uac2_debug_pcm *dfile = fp->private_data;

	const unsigned int read_position = (dfile->position + (unsigned int)*position) % dfile->size;
	const unsigned int bytes_till_wrap = dfile->size - read_position;

	if (*position < 0)
		return -EINVAL;

	if (*position >= dfile->size || !count)
		return 0;


	if (count > bytes_till_wrap) {
		ssize_t ret1, ret2;
		unsigned int to_offset;
		unsigned int bytes_to_read;
		loff_t rpos;

		to_offset = 0;
		bytes_to_read = bytes_till_wrap;
		rpos = read_position;
		ret1 = simple_read_from_buffer(user_buffer + to_offset, bytes_to_read, &rpos, dfile->buffer, dfile->size);
		if (ret1 < 0) {
			return ret1;
		}

		to_offset = bytes_till_wrap;
		bytes_to_read = count - bytes_till_wrap;
		rpos = 0;
		ret2 = simple_read_from_buffer(user_buffer + to_offset, bytes_to_read, &rpos, dfile->buffer, dfile->position);
		if (ret2 < 0) {
			return ret2;
		}

		*position = *position + ret1 + ret2;

		return ret1 + ret2;

	} else {
		size_t available = read_position >= dfile->position ? dfile->size : dfile->position;
		ssize_t ret;

		loff_t rpos = read_position;
		ret = simple_read_from_buffer(user_buffer, count, &rpos, dfile->buffer, available);
		if (ret < 0) {
			return ret;
		}

		*position = *position + ret;

		return ret;
	}
}


static const struct file_operations debug_fops = {
	.open = debug_file_open,
	.release = debug_file_release,
	.read = debug_file_read,
};


static void alsa_uac2_debug_pcm_file_create(struct snd_uac2_chip *uac2,
	const char *name,
	bool is_playback,
	struct snd_uac2_debug_pcm *dfile,
	struct dentry *parent,
	unsigned int buffertime)
{
	struct device *dev = uac2->card->dev;
	struct audio_dev *agdev = uac2_to_agdev(uac2);
	struct f_uac2_opts *opts = agdev_to_uac2_opts(agdev);
	const unsigned int ssize  = is_playback ? opts->p_ssize  : opts->c_ssize;
	const unsigned int chmask = is_playback ? opts->p_chmask : opts->c_chmask;
	const unsigned int framesize = ssize * num_channels(chmask);
	const unsigned int frames = opts->srate * buffertime;
	const unsigned int buffersize = frames * framesize;

	dfile->write_enabled = false;
	dfile->position = 0;
	dfile->size = 0;
	dfile->buffer = NULL;
	dfile->uac2 = NULL;

	dev_info(dev, "%s:%d INFO: Creating debug pcm file: name=%s, playback=%d, time=%d, frames=%d, size=%d\n",
		__func__, __LINE__,
		name, is_playback, buffertime, frames, buffersize);

	/* Don't try to allocate a zero-size buffer. */
	if (!buffersize)
		return;

	dfile->buffer = vmalloc(buffersize);
	if (!dfile->buffer)
		return;

	dfile->write_enabled = true;
	dfile->position = 0;
	dfile->size = buffersize;
	dfile->uac2 = uac2;

	/* create a file in the above directory
	This requires read and write file operations */
	debugfs_create_file_size(name, 0444, parent, dfile, &debug_fops, buffersize);
}


static void alsa_uac2_debug_pcm_file_delete(struct snd_uac2_debug_pcm *dfile)
{
	dfile->write_enabled = false;

	if (dfile->buffer) {
		vfree(dfile->buffer);
		dfile->buffer = NULL;
		dfile->size = 0;
	}

	dfile->position = 0;
}



static void alsa_uac2_debug_init(struct audio_dev *agdev)
{
	struct snd_uac2_chip *uac2 = &agdev->uac2;

	dev_info(uac2->card->dev, "%s:%d INFO: Preparing debugfs\n",
		__func__, __LINE__);

	/* create a directory by the name f_uac2 in /sys/kernel/debugfs */
	uac2->dentry_root = debugfs_create_dir("f_uac2", NULL);

	alsa_uac2_debug_pcm_file_create(uac2, "p_alsa_pcm", true, &uac2->dfile_p_alsa, uac2->dentry_root, 20);
	alsa_uac2_debug_pcm_file_create(uac2, "c_alsa_pcm", false, &uac2->dfile_c_alsa, uac2->dentry_root, 20);
}


static void alsa_uac2_debug_exit(struct audio_dev *agdev)
{
	struct snd_uac2_chip *uac2 = &agdev->uac2;

	dev_info(&agdev->gadget->dev, "%s:%d INFO: Unpreparing debugfs\n",
		__func__, __LINE__);

	alsa_uac2_debug_pcm_file_delete(&uac2->dfile_p_alsa);
	alsa_uac2_debug_pcm_file_delete(&uac2->dfile_c_alsa);

	debugfs_remove_recursive(uac2->dentry_root);
	uac2->dentry_root = NULL;
}
#endif


static int alsa_uac2_init(struct audio_dev *agdev)
{
	struct snd_uac2_chip *uac2 = &agdev->uac2;
	int err;

	dev_info(&agdev->gadget->dev, "%s:%d INFO: UAC2 Init\n", __func__, __LINE__);

	snd_uac2_init_sync(uac2);

	err = snd_uac2_probe(agdev);
	if (err)
		return err;

#ifdef CONFIG_USB_CONFIGFS_F_UAC2_AZ01_ENABLE_SYNC
	{
		struct snd_pcm_sync_stream_callbacks callbacks;
		dev_info(uac2->card->dev, "%s:%d INFO: Registering clock stream callbacks\n",
			__func__, __LINE__);
		callbacks.on_sync_stream_started = alsa_uac2_on_sync_stream_started;
		callbacks.on_sync_stream_period_elapsed = alsa_uac2_on_sync_stream_period_elapsed;
		callbacks.on_sync_stream_stopped = alsa_uac2_on_sync_stream_stopped;
		snd_pcm_register_sync_stream_callbacks(uac2, &callbacks);
	}
#endif

#ifdef CONFIG_USB_CONFIGFS_F_UAC2_AZ01_DEBUGFS
	dev_info(uac2->card->dev, "%s:%d INFO: Setting up debugfs\n",
		__func__, __LINE__);

	alsa_uac2_debug_init(agdev);
#endif

	return err;
}

static void alsa_uac2_exit(struct audio_dev *agdev)
{
	struct snd_uac2_chip *uac2 = &agdev->uac2;

	snd_uac2_remove(agdev);

#ifdef CONFIG_USB_CONFIGFS_F_UAC2_AZ01_DEBUGFS
	dev_info(&agdev->gadget->dev, "%s:%d INFO: Cleaning up debugfs\n",
		__func__, __LINE__);

	alsa_uac2_debug_exit(agdev);
#endif

#ifdef CONFIG_USB_CONFIGFS_F_UAC2_AZ01_ENABLE_SYNC
	dev_info(&agdev->gadget->dev, "%s:%d INFO: Unregistering clock stream callbacks\n",
		__func__, __LINE__);
	snd_pcm_unregister_sync_stream_callbacks(uac2);
#endif
	dev_info(&agdev->gadget->dev, "%s:%d INFO: UAC2 Exit\n", __func__, __LINE__);
}



/* --------- USB Function Interface ------------- */

enum {
	STR_ASSOC,
	STR_IF_CTRL,
	STR_CLKSRC,
	STR_USB_IT,
	STR_IO_IT,
	STR_USB_OT,
	STR_IO_OT,
	STR_AS_OUT_ALT0,
	STR_AS_OUT_ALT1,
	STR_AS_IN_ALT0,
	STR_AS_IN_ALT1,
};

static char clksrc[8];

static struct usb_string strings_fn[] = {
	[STR_ASSOC].s = CONFIG_USB_CONFIGFS_F_UAC2_AZ01_AC_IF_NAME,
	[STR_IF_CTRL].s = CONFIG_USB_CONFIGFS_F_UAC2_AZ01_AC_IF_NAME,
	[STR_CLKSRC].s = clksrc,
	[STR_USB_IT].s = "USBH Out",
	[STR_IO_IT].s = "USBD Out",
	[STR_USB_OT].s = "USBH In",
	[STR_IO_OT].s = "USBD In",
	[STR_AS_OUT_ALT0].s = "Playback",
	[STR_AS_OUT_ALT1].s = "Playback",
	[STR_AS_IN_ALT0].s = "Capture",
	[STR_AS_IN_ALT1].s = "Capture",
	{ },
};

static struct usb_gadget_strings str_fn = {
	.language = 0x0409,	/* en-us */
	.strings = strings_fn,
};

static struct usb_gadget_strings *fn_strings[] = {
	&str_fn,
	NULL,
};

static struct usb_interface_assoc_descriptor iad_desc = {
	.bLength = sizeof iad_desc,
	.bDescriptorType = USB_DT_INTERFACE_ASSOCIATION,

	.bFirstInterface = 0,
	.bInterfaceCount = 3,
	.bFunctionClass = USB_CLASS_AUDIO,
	.bFunctionSubClass = UAC2_FUNCTION_SUBCLASS_UNDEFINED,
	.bFunctionProtocol = UAC_VERSION_2,
};

/* Audio Control Interface */
static struct usb_interface_descriptor std_ac_if_desc = {
	.bLength = sizeof std_ac_if_desc,
	.bDescriptorType = USB_DT_INTERFACE,

	.bAlternateSetting = 0,
	.bNumEndpoints = 0,
	.bInterfaceClass = USB_CLASS_AUDIO,
	.bInterfaceSubClass = USB_SUBCLASS_AUDIOCONTROL,
	.bInterfaceProtocol = UAC_VERSION_2,
};

/* Clock source for both input and output */
static struct uac_clock_source_descriptor clk_src_desc = {
	.bLength = sizeof clk_src_desc,
	.bDescriptorType = USB_DT_CS_INTERFACE,

	.bDescriptorSubtype = UAC2_CLOCK_SOURCE,
	.bClockID = USB_CLK_ID,
	.bmAttributes = UAC_CLOCK_SOURCE_TYPE_INT_FIXED,
	.bmControls = (CONTROL_RDONLY << CLK_FREQ_CTRL),
	.bAssocTerminal = 0,
};

/* Input Terminal for USB_OUT */
static struct uac2_input_terminal_descriptor usb_out_it_desc = {
	.bLength = sizeof usb_out_it_desc,
	.bDescriptorType = USB_DT_CS_INTERFACE,

	.bDescriptorSubtype = UAC_INPUT_TERMINAL,
	.bTerminalID = USB_OUT_IT_ID,
	.wTerminalType = cpu_to_le16(UAC_TERMINAL_STREAMING),
	.bAssocTerminal = 0,
	.bCSourceID = USB_CLK_ID,
	.iChannelNames = 0,
	.bmControls = (CONTROL_RDWR << COPY_CTRL),
};

/* Input Terminal for I/O-In */
static struct uac2_input_terminal_descriptor io_in_it_desc = {
	.bLength = sizeof io_in_it_desc,
	.bDescriptorType = USB_DT_CS_INTERFACE,

	.bDescriptorSubtype = UAC_INPUT_TERMINAL,
	.bTerminalID = IO_IN_IT_ID,
	.wTerminalType = cpu_to_le16(UAC_INPUT_TERMINAL_UNDEFINED),
	.bAssocTerminal = 0,
	.bCSourceID = USB_CLK_ID,
	.iChannelNames = 0,
	.bmControls = (CONTROL_RDWR << COPY_CTRL),
};

/* Ouput Terminal for USB_IN */
static struct uac2_output_terminal_descriptor usb_in_ot_desc = {
	.bLength = sizeof usb_in_ot_desc,
	.bDescriptorType = USB_DT_CS_INTERFACE,

	.bDescriptorSubtype = UAC_OUTPUT_TERMINAL,
	.bTerminalID = USB_IN_OT_ID,
	.wTerminalType = cpu_to_le16(UAC_TERMINAL_STREAMING),
	.bAssocTerminal = 0,
	.bSourceID = IO_IN_IT_ID,
	.bCSourceID = USB_CLK_ID,
	.bmControls = (CONTROL_RDWR << COPY_CTRL),
};

/* Ouput Terminal for I/O-Out */
static struct uac2_output_terminal_descriptor io_out_ot_desc = {
	.bLength = sizeof io_out_ot_desc,
	.bDescriptorType = USB_DT_CS_INTERFACE,

	.bDescriptorSubtype = UAC_OUTPUT_TERMINAL,
	.bTerminalID = IO_OUT_OT_ID,
	.wTerminalType = cpu_to_le16(UAC_OUTPUT_TERMINAL_UNDEFINED),
	.bAssocTerminal = 0,
	.bSourceID = USB_OUT_IT_ID,
	.bCSourceID = USB_CLK_ID,
	.bmControls = (CONTROL_RDWR << COPY_CTRL),
};

static struct uac2_ac_header_descriptor ac_hdr_desc = {
	.bLength = sizeof ac_hdr_desc,
	.bDescriptorType = USB_DT_CS_INTERFACE,

	.bDescriptorSubtype = UAC_MS_HEADER,
	.bcdADC = cpu_to_le16(0x200),
	.bCategory = UAC2_FUNCTION_IO_BOX,
	.wTotalLength = sizeof clk_src_desc
			 + sizeof usb_out_it_desc + sizeof io_in_it_desc
			+ sizeof usb_in_ot_desc + sizeof io_out_ot_desc,
	.bmControls = 0,
};

/* Audio Streaming OUT Interface - Alt0 */
static struct usb_interface_descriptor std_as_out_if0_desc = {
	.bLength = sizeof std_as_out_if0_desc,
	.bDescriptorType = USB_DT_INTERFACE,

	.bAlternateSetting = 0,
	.bNumEndpoints = 0,
	.bInterfaceClass = USB_CLASS_AUDIO,
	.bInterfaceSubClass = USB_SUBCLASS_AUDIOSTREAMING,
	.bInterfaceProtocol = UAC_VERSION_2,
};

/* Audio Streaming OUT Interface - Alt1 */
static struct usb_interface_descriptor std_as_out_if1_desc = {
	.bLength = sizeof std_as_out_if1_desc,
	.bDescriptorType = USB_DT_INTERFACE,

	.bAlternateSetting = 1,
	.bNumEndpoints = 1,
	.bInterfaceClass = USB_CLASS_AUDIO,
	.bInterfaceSubClass = USB_SUBCLASS_AUDIOSTREAMING,
	.bInterfaceProtocol = UAC_VERSION_2,
};

/* Audio Stream OUT Intface Desc */
static struct uac2_as_header_descriptor as_out_hdr_desc = {
	.bLength = sizeof as_out_hdr_desc,
	.bDescriptorType = USB_DT_CS_INTERFACE,

	.bDescriptorSubtype = UAC_AS_GENERAL,
	.bTerminalLink = USB_OUT_IT_ID,
	.bmControls = 0,
	.bFormatType = UAC_FORMAT_TYPE_I,
	.bmFormats = cpu_to_le32(UAC_FORMAT_TYPE_I_PCM),
	.iChannelNames = 0,
};

/* Audio USB_OUT Format */
static struct uac2_format_type_i_descriptor as_out_fmt1_desc = {
	.bLength = sizeof as_out_fmt1_desc,
	.bDescriptorType = USB_DT_CS_INTERFACE,
	.bDescriptorSubtype = UAC_FORMAT_TYPE,
	.bFormatType = UAC_FORMAT_TYPE_I,
};

/* STD AS ISO OUT Endpoint */
static struct usb_endpoint_descriptor fs_epout_desc = {
	.bLength = USB_DT_ENDPOINT_SIZE,
	.bDescriptorType = USB_DT_ENDPOINT,

	.bEndpointAddress = USB_DIR_OUT,
	.bmAttributes = USB_ENDPOINT_XFER_ISOC | USB_ENDPOINT_SYNC_ASYNC,
	.wMaxPacketSize = cpu_to_le16(1023),
	.bInterval = 1,
};

static struct usb_endpoint_descriptor hs_epout_desc = {
	.bLength = USB_DT_ENDPOINT_SIZE,
	.bDescriptorType = USB_DT_ENDPOINT,

	.bmAttributes = USB_ENDPOINT_XFER_ISOC | USB_ENDPOINT_SYNC_ASYNC,
	.wMaxPacketSize = cpu_to_le16(1024),
	.bInterval = 1,
};

/* CS AS ISO OUT Endpoint */
static struct uac2_iso_endpoint_descriptor as_iso_out_desc = {
	.bLength = sizeof as_iso_out_desc,
	.bDescriptorType = USB_DT_CS_ENDPOINT,

	.bDescriptorSubtype = UAC_EP_GENERAL,
	.bmAttributes = 0,
	.bmControls = 0,
	.bLockDelayUnits = 0,
	.wLockDelay = 0,
};

/* Audio Streaming IN Interface - Alt0 */
static struct usb_interface_descriptor std_as_in_if0_desc = {
	.bLength = sizeof std_as_in_if0_desc,
	.bDescriptorType = USB_DT_INTERFACE,

	.bAlternateSetting = 0,
	.bNumEndpoints = 0,
	.bInterfaceClass = USB_CLASS_AUDIO,
	.bInterfaceSubClass = USB_SUBCLASS_AUDIOSTREAMING,
	.bInterfaceProtocol = UAC_VERSION_2,
};

/* Audio Streaming IN Interface - Alt1 */
static struct usb_interface_descriptor std_as_in_if1_desc = {
	.bLength = sizeof std_as_in_if1_desc,
	.bDescriptorType = USB_DT_INTERFACE,

	.bAlternateSetting = 1,
	.bNumEndpoints = 1,
	.bInterfaceClass = USB_CLASS_AUDIO,
	.bInterfaceSubClass = USB_SUBCLASS_AUDIOSTREAMING,
	.bInterfaceProtocol = UAC_VERSION_2,
};

/* Audio Stream IN Intface Desc */
static struct uac2_as_header_descriptor as_in_hdr_desc = {
	.bLength = sizeof as_in_hdr_desc,
	.bDescriptorType = USB_DT_CS_INTERFACE,

	.bDescriptorSubtype = UAC_AS_GENERAL,
	.bTerminalLink = USB_IN_OT_ID,
	.bmControls = 0,
	.bFormatType = UAC_FORMAT_TYPE_I,
	.bmFormats = cpu_to_le32(UAC_FORMAT_TYPE_I_PCM),
	.iChannelNames = 0,
};

/* Audio USB_IN Format */
static struct uac2_format_type_i_descriptor as_in_fmt1_desc = {
	.bLength = sizeof as_in_fmt1_desc,
	.bDescriptorType = USB_DT_CS_INTERFACE,
	.bDescriptorSubtype = UAC_FORMAT_TYPE,
	.bFormatType = UAC_FORMAT_TYPE_I,
};

/* STD AS ISO IN Endpoint */
static struct usb_endpoint_descriptor fs_epin_desc = {
	.bLength = USB_DT_ENDPOINT_SIZE,
	.bDescriptorType = USB_DT_ENDPOINT,

	.bEndpointAddress = USB_DIR_IN,
	.bmAttributes = USB_ENDPOINT_XFER_ISOC | USB_ENDPOINT_SYNC_ASYNC | USB_ENDPOINT_USAGE_IMPLICIT_FB,
	.wMaxPacketSize = cpu_to_le16(1023),
	.bInterval = 1,
};

static struct usb_endpoint_descriptor hs_epin_desc = {
	.bLength = USB_DT_ENDPOINT_SIZE,
	.bDescriptorType = USB_DT_ENDPOINT,

	.bmAttributes = USB_ENDPOINT_XFER_ISOC | USB_ENDPOINT_SYNC_ASYNC | USB_ENDPOINT_USAGE_IMPLICIT_FB,
	.wMaxPacketSize = cpu_to_le16(1024),
	.bInterval = 1,
};

/* CS AS ISO IN Endpoint */
static struct uac2_iso_endpoint_descriptor as_iso_in_desc = {
	.bLength = sizeof as_iso_in_desc,
	.bDescriptorType = USB_DT_CS_ENDPOINT,

	.bDescriptorSubtype = UAC_EP_GENERAL,
	.bmAttributes = 0,
	.bmControls = 0,
	.bLockDelayUnits = 0,
	.wLockDelay = 0,
};

static struct usb_descriptor_header *fs_audio_desc[] = {
	(struct usb_descriptor_header *)&iad_desc,
	(struct usb_descriptor_header *)&std_ac_if_desc,

	(struct usb_descriptor_header *)&ac_hdr_desc,
	(struct usb_descriptor_header *)&clk_src_desc,
	(struct usb_descriptor_header *)&usb_out_it_desc,
	(struct usb_descriptor_header *)&io_in_it_desc,
	(struct usb_descriptor_header *)&usb_in_ot_desc,
	(struct usb_descriptor_header *)&io_out_ot_desc,

	(struct usb_descriptor_header *)&std_as_out_if0_desc,
	(struct usb_descriptor_header *)&std_as_out_if1_desc,

	(struct usb_descriptor_header *)&as_out_hdr_desc,
	(struct usb_descriptor_header *)&as_out_fmt1_desc,
	(struct usb_descriptor_header *)&fs_epout_desc,
	(struct usb_descriptor_header *)&as_iso_out_desc,

	(struct usb_descriptor_header *)&std_as_in_if0_desc,
	(struct usb_descriptor_header *)&std_as_in_if1_desc,

	(struct usb_descriptor_header *)&as_in_hdr_desc,
	(struct usb_descriptor_header *)&as_in_fmt1_desc,
	(struct usb_descriptor_header *)&fs_epin_desc,
	(struct usb_descriptor_header *)&as_iso_in_desc,
	NULL,
};

static struct usb_descriptor_header *hs_audio_desc[] = {
	(struct usb_descriptor_header *)&iad_desc,
	(struct usb_descriptor_header *)&std_ac_if_desc,

	(struct usb_descriptor_header *)&ac_hdr_desc,
	(struct usb_descriptor_header *)&clk_src_desc,
	(struct usb_descriptor_header *)&usb_out_it_desc,
	(struct usb_descriptor_header *)&io_in_it_desc,
	(struct usb_descriptor_header *)&usb_in_ot_desc,
	(struct usb_descriptor_header *)&io_out_ot_desc,

	(struct usb_descriptor_header *)&std_as_out_if0_desc,
	(struct usb_descriptor_header *)&std_as_out_if1_desc,

	(struct usb_descriptor_header *)&as_out_hdr_desc,
	(struct usb_descriptor_header *)&as_out_fmt1_desc,
	(struct usb_descriptor_header *)&hs_epout_desc,
	(struct usb_descriptor_header *)&as_iso_out_desc,

	(struct usb_descriptor_header *)&std_as_in_if0_desc,
	(struct usb_descriptor_header *)&std_as_in_if1_desc,

	(struct usb_descriptor_header *)&as_in_hdr_desc,
	(struct usb_descriptor_header *)&as_in_fmt1_desc,
	(struct usb_descriptor_header *)&hs_epin_desc,
	(struct usb_descriptor_header *)&as_iso_in_desc,
	NULL,
};

struct cntrl_cur_lay3 {
	__u32	dCUR;
};

struct cntrl_range_lay3 {
	__u16	wNumSubRanges;
	__u32	dMIN;
	__u32	dMAX;
	__u32	dRES;
} __packed;

static inline void
free_ep(struct uac2_rtd_params *prm, struct usb_ep *ep)
{
	struct snd_uac2_chip *uac2 = prm->uac2;
	int ret;
	int i;

	if (!prm->ep_enabled)
		return;

	prm->ep_enabled = false;

	dev_info(uac2->card->dev, "%s:%d INFO: Freeing isoch transfers\n",
		__func__, __LINE__);

	for (i = 0; i < USB_XFERS; i++) {
		agdev_iso_free_xfer(prm, i, ep);
	}

	ret = usb_ep_disable(ep);
	if (ret)
		dev_err(uac2->card->dev, "%s:%d ERR: Failed to disable endpoint: ret=%d\n",
			__func__, __LINE__, ret);
}

static void set_ep_max_packet_size(struct audio_dev *agdev,
	struct usb_endpoint_descriptor *ep_desc,
	unsigned int usb_pkt_freq, bool is_playback)
{
	const struct f_uac2_opts *opts = agdev_to_uac2_opts(agdev);
	const unsigned int chmask = is_playback ? opts->p_chmask : opts->c_chmask;
	const unsigned int ssize  = is_playback ? opts->p_ssize  : opts->c_ssize;
	const unsigned int srate = opts->srate;
	const u16 pkt_size_limit = usb_pkt_freq == 1000 ? 1023 : 1024;
	const unsigned int ep_pkt_freq = usb_pkt_freq / (1 << (ep_desc->bInterval - 1));

	u16 max_pkt_size = srate / ep_pkt_freq * num_channels(chmask) * ssize;
	max_pkt_size += num_channels(chmask) * ssize;
	WARN_ON(max_pkt_size > pkt_size_limit && usb_pkt_freq == 8000);
	ep_desc->wMaxPacketSize = cpu_to_le16(min_t(u16, max_pkt_size, pkt_size_limit));

	dev_info(NULL, "%s:%d INFO: playback=%d, usb_pkt_freq=%d, wMaxPacketSize=%hu\n",
		__func__, __LINE__,	is_playback, usb_pkt_freq, le16_to_cpu(fs_epin_desc.wMaxPacketSize));
}

static int
afunc_bind(struct usb_configuration *cfg, struct usb_function *fn)
{
	struct audio_dev *agdev = func_to_agdev(fn);
	struct snd_uac2_chip *uac2 = &agdev->uac2;
	struct usb_composite_dev *cdev = cfg->cdev;
	struct usb_gadget *gadget = cdev->gadget;
	struct device *dev = &gadget->dev;
	struct uac2_rtd_params *prm;
	struct f_uac2_opts *uac2_opts;
	struct usb_string *us;
	int ret;

	uac2_opts = container_of(fn->fi, struct f_uac2_opts, func_inst);

	us = usb_gstrings_attach(cdev, fn_strings, ARRAY_SIZE(strings_fn));
	if (IS_ERR(us))
		return PTR_ERR(us);
	iad_desc.iFunction = us[STR_ASSOC].id;
	std_ac_if_desc.iInterface = us[STR_IF_CTRL].id;
	clk_src_desc.iClockSource = us[STR_CLKSRC].id;
	usb_out_it_desc.iTerminal = us[STR_USB_IT].id;
	io_in_it_desc.iTerminal = us[STR_IO_IT].id;
	usb_in_ot_desc.iTerminal = us[STR_USB_OT].id;
	io_out_ot_desc.iTerminal = us[STR_IO_OT].id;
	std_as_out_if0_desc.iInterface = us[STR_AS_OUT_ALT0].id;
	std_as_out_if1_desc.iInterface = us[STR_AS_OUT_ALT1].id;
	std_as_in_if0_desc.iInterface = us[STR_AS_IN_ALT0].id;
	std_as_in_if1_desc.iInterface = us[STR_AS_IN_ALT1].id;


	/* Initialize the configurable parameters */
	usb_out_it_desc.bNrChannels = num_channels(uac2_opts->c_chmask);
	usb_out_it_desc.bmChannelConfig = cpu_to_le32(uac2_opts->c_chmask);
	io_in_it_desc.bNrChannels = num_channels(uac2_opts->p_chmask);
	io_in_it_desc.bmChannelConfig = cpu_to_le32(uac2_opts->p_chmask);
	as_out_hdr_desc.bNrChannels = num_channels(uac2_opts->c_chmask);
	as_out_hdr_desc.bmChannelConfig = cpu_to_le32(uac2_opts->c_chmask);
	as_in_hdr_desc.bNrChannels = num_channels(uac2_opts->p_chmask);
	as_in_hdr_desc.bmChannelConfig = cpu_to_le32(uac2_opts->p_chmask);
	as_out_fmt1_desc.bSubslotSize = uac2_opts->c_ssize;
	as_out_fmt1_desc.bBitResolution = uac2_opts->c_ssize * 8;
	as_in_fmt1_desc.bSubslotSize = uac2_opts->p_ssize;
	as_in_fmt1_desc.bBitResolution = uac2_opts->p_ssize * 8;

	snprintf(clksrc, sizeof(clksrc), "%uHz", uac2_opts->srate);

	ret = usb_interface_id(cfg, fn);
	if (ret < 0) {
		dev_err(dev, "%s:%d ERR: ret=%d\n", __func__, __LINE__, ret);
		return ret;
	}
	iad_desc.bFirstInterface = ret;

	std_ac_if_desc.bInterfaceNumber = ret;
	agdev->ac_intf = ret;
	agdev->ac_alt = 0;

	ret = usb_interface_id(cfg, fn);
	if (ret < 0) {
		dev_err(dev, "%s:%d ERR: ret=%d\n", __func__, __LINE__, ret);
		return ret;
	}
	std_as_out_if0_desc.bInterfaceNumber = ret;
	std_as_out_if1_desc.bInterfaceNumber = ret;
	agdev->as_out_intf = ret;
	agdev->as_out_alt = 0;

	ret = usb_interface_id(cfg, fn);
	if (ret < 0) {
		dev_err(dev, "%s:%d ERR: ret=%d\n", __func__, __LINE__, ret);
		return ret;
	}
	std_as_in_if0_desc.bInterfaceNumber = ret;
	std_as_in_if1_desc.bInterfaceNumber = ret;
	agdev->as_in_intf = ret;
	agdev->as_in_alt = 0;

	agdev->out_ep = usb_ep_autoconfig(gadget, &fs_epout_desc);
	if (!agdev->out_ep) {
		dev_err(dev, "%s:%d ERR: ret=%d\n", __func__, __LINE__, ret);
		return ret;
	}

	agdev->in_ep = usb_ep_autoconfig(gadget, &fs_epin_desc);
	if (!agdev->in_ep) {
		dev_err(dev, "%s:%d ERR: ret=%d\n", __func__, __LINE__, ret);
		return ret;
	}

	uac2->p_prm.uac2 = uac2;
	uac2->c_prm.uac2 = uac2;

	/* Calculate wMaxPacketSize according to audio bandwidth */
	set_ep_max_packet_size(agdev, &fs_epin_desc, 1000, true);
	set_ep_max_packet_size(agdev, &fs_epout_desc, 1000, false);
	set_ep_max_packet_size(agdev, &hs_epin_desc, 8000, true);
	set_ep_max_packet_size(agdev, &hs_epout_desc, 8000, false);

	hs_epout_desc.bEndpointAddress = fs_epout_desc.bEndpointAddress;
	hs_epin_desc.bEndpointAddress = fs_epin_desc.bEndpointAddress;

	ret = usb_assign_descriptors(fn, fs_audio_desc, hs_audio_desc, NULL, NULL);
	if (ret)
		return ret;

	agdev->gadget = gadget;

	prm = &agdev->uac2.c_prm;
	prm->max_pkt_size = hs_epout_desc.wMaxPacketSize;
	prm->max_pkt_size_aligned = roundup(prm->max_pkt_size, USB_REQUEST_BUF_ALIGNMENT);
	prm->rbuf = kzalloc(prm->max_pkt_size_aligned * USB_REQUESTS + USB_REQUEST_BUF_ALIGNMENT - 1, GFP_KERNEL);
	if (!prm->rbuf) {
		prm->max_pkt_size = 0;
		prm->max_pkt_size_aligned = 0;
		goto err_free_descs;
	}
	prm->rbuf_aligned = (void *) roundup((size_t) prm->rbuf, USB_REQUEST_BUF_ALIGNMENT);

	prm = &agdev->uac2.p_prm;
	prm->max_pkt_size = hs_epin_desc.wMaxPacketSize;
	prm->max_pkt_size_aligned = roundup(prm->max_pkt_size, USB_REQUEST_BUF_ALIGNMENT);
	prm->rbuf = kzalloc(prm->max_pkt_size_aligned * USB_REQUESTS + 31, GFP_KERNEL);
	if (!prm->rbuf) {
		prm->max_pkt_size = 0;
		prm->max_pkt_size_aligned = 0;
		goto err;
	}
	prm->rbuf_aligned = (void *) roundup((size_t) prm->rbuf, USB_REQUEST_BUF_ALIGNMENT);

	ret = alsa_uac2_init(agdev);
	if (ret)
		goto err;
	return 0;

err:
	kfree(agdev->uac2.p_prm.rbuf);
	kfree(agdev->uac2.c_prm.rbuf);
err_free_descs:
	usb_free_all_descriptors(fn);
	agdev->gadget = NULL;
	return -EINVAL;
}

static void
set_as_intf_params_by_speed(struct audio_dev *agdev, unsigned int speed, struct uac2_rtd_params *prm, bool is_playback)
{
	struct device *dev = &agdev->gadget->dev;
	const struct f_uac2_opts *opts = agdev_to_uac2_opts(agdev);
	const unsigned int ssize  = is_playback ? opts->p_ssize  : opts->c_ssize;
	const unsigned int chmask = is_playback ? opts->p_chmask : opts->c_chmask;
	const unsigned int usb_pkt_freq = speed == USB_SPEED_HIGH ? USB_HS_FRAMES_FREQ : USB_FS_FRAMES_FREQ;
	const struct usb_endpoint_descriptor *ep_desc = speed == USB_SPEED_HIGH ? &hs_epout_desc : &fs_epout_desc;
	const unsigned int interval = 1 << (ep_desc->bInterval - 1);
	const unsigned int ep_pkt_freq = usb_pkt_freq / interval;

	prm->xfer_freq = USB_XFER_FREQ;
	BUG_ON(ep_pkt_freq % USB_XFER_FREQ != 0);
	prm->ureq_per_xfer = ep_pkt_freq / USB_XFER_FREQ;
	BUG_ON(prm->ureq_per_xfer == 0);
	prm->framesize = ssize * num_channels(chmask);
	BUG_ON(prm->max_pkt_size % prm->framesize != 0);
	prm->max_pkt_frames = prm->max_pkt_size / prm->framesize;
	prm->max_xfer_frames = ((opts->srate / 1000) + 2) * 1000 / prm->xfer_freq;
	prm->max_xfer_frames = min_t(unsigned int, prm->max_xfer_frames, prm->max_pkt_frames * prm->ureq_per_xfer);
	prm->max_xfer_size = prm->max_xfer_frames * prm->framesize;
	BUG_ON(prm->max_xfer_size % prm->framesize != 0);

	dev_info(dev, "%s:%d INFO: speed=%d, usb_pkt_freq=%d, interval=%d, ep_pkt_freq=%d\n",
		__func__, __LINE__,	speed, usb_pkt_freq, interval, ep_pkt_freq);
	dev_info(dev, "%s:%d INFO: prm->xfer_freq=%d\n",
		__func__, __LINE__,	prm->xfer_freq);
	dev_info(dev, "%s:%d INFO: prm->ureq_per_xfer=%d\n",
		__func__, __LINE__,	prm->ureq_per_xfer);
	dev_info(dev, "%s:%d INFO: prm->framesize=%d\n",
		__func__, __LINE__,	prm->framesize);
	dev_info(dev, "%s:%d INFO: prm->max_pkt_frames=%d\n",
		__func__, __LINE__,	prm->max_pkt_frames);
	dev_info(dev, "%s:%d INFO: prm->max_xfer_frames=%d\n",
		__func__, __LINE__,	prm->max_xfer_frames);
	dev_info(dev, "%s:%d INFO: prm->max_pkt_size=%d\n",
		__func__, __LINE__,	prm->max_pkt_size);
	dev_info(dev, "%s:%d INFO: prm->max_pkt_size_aligned=%d\n",
		__func__, __LINE__,	prm->max_pkt_size_aligned);
	dev_info(dev, "%s:%d INFO: prm->max_xfer_size=%d\n",
		__func__, __LINE__,	prm->max_xfer_size);
}

static int
afunc_set_alt(struct usb_function *fn, unsigned intf, unsigned alt)
{
	struct usb_composite_dev *cdev = fn->config->cdev;
	struct audio_dev *agdev = func_to_agdev(fn);
	struct snd_uac2_chip *uac2 = &agdev->uac2;
	struct usb_gadget *gadget = cdev->gadget;
	struct device *dev = uac2->card->dev;
	struct usb_ep *ep;
	struct uac2_rtd_params *prm;
	unsigned int usb_pkt_freq;
	unsigned int xfer_frames;
	int i;

	dev_info(dev, "%s:%d INFO:\n",
		__func__, __LINE__);

	/* No i/f has more than 2 alt settings */
	if (alt > 1) {
		dev_err(dev, "%s:%d ERR: invalid alt setting, alt=%d\n",
			__func__, __LINE__, alt);
		return -EINVAL;
	}

	if (intf == agdev->ac_intf) {
		/* Control I/f has only 1 AltSetting - 0 */
		if (alt) {
			dev_err(dev, "%s:%d ERR: no alt setting for control interface\n", __func__, __LINE__);
			return -EINVAL;
		}
		return 0;
	}

	usb_pkt_freq = gadget->speed == USB_SPEED_FULL ? USB_FS_FRAMES_FREQ : USB_HS_FRAMES_FREQ;

	if (intf == agdev->as_out_intf) {
		ep = agdev->out_ep;
		prm = &uac2->c_prm;
		dev_info(dev, "%s:%d INFO: fn=%p, intf=%u, alt=%u->%u\n",
			__func__, __LINE__, fn, intf, agdev->as_out_alt, alt);
		if (agdev->as_out_alt != alt) {
			config_ep_by_speed(gadget, fn, ep);
			agdev->as_out_alt = alt;

			uac2->c_host_streaming = false;
			set_as_intf_params_by_speed(agdev, gadget->speed, prm, false);
			// Clear capture ring buffer
			memset(prm->rbuf_aligned, 0, prm->max_pkt_size_aligned * USB_REQUESTS);

			xfer_frames = prm->max_xfer_frames;
		}
	} else if (intf == agdev->as_in_intf) {
		// unsigned int flags;
		struct f_uac2_opts *opts = agdev_to_uac2_opts(agdev);
		ep = agdev->in_ep;
		prm = &uac2->p_prm;
		dev_info(dev, "%s:%d INFO: fn=%p, intf=%u, alt=%u->%u\n",
			__func__, __LINE__, fn, intf, agdev->as_in_alt, alt);
		if (agdev->as_in_alt != alt) {
			config_ep_by_speed(gadget, fn, ep);
			agdev->as_in_alt = alt;

			set_as_intf_params_by_speed(agdev, gadget->speed, prm, true);

			uac2->p_xfer_nsrate_frames = opts->srate / prm->xfer_freq;
			uac2->p_xfer_nsrate_residue = opts->srate % prm->xfer_freq;
			uac2->p_residue_acc = 0;

			atomic_set(&uac2->cp_xfer_diff, 0);
			uac2->c_cont_empty_xfers = 0;

			if (alt == 1) {
				snd_uac2_query_reset_sync(uac2);
			}

			xfer_frames = uac2->p_xfer_nsrate_frames;

			dev_info(dev, "%s:%d INFO: prm->p_xfer_nsrate_frames=%d\n",
				__func__, __LINE__,	uac2->p_xfer_nsrate_frames);
			dev_info(dev, "%s:%d INFO: prm->p_xfer_nsrate_residue=%d\n",
				__func__, __LINE__,	uac2->p_xfer_nsrate_residue);
			dev_info(dev, "%s:%d INFO: prm->p_residue_acc=%d\n",
				__func__, __LINE__,	uac2->p_residue_acc);
		}
	} else {
		dev_err(dev, "%s:%d ERR: invalid interface, intf=%d\n",
			__func__, __LINE__,	intf);
		return -EINVAL;
	}

	if (alt == 0) {
		dev_info(dev, "%s:%d INFO: Freeing EP resources\n",
			__func__, __LINE__);
		free_ep(prm, ep);
		return 0;
	}

	prm->ep_enabled = true;
	usb_ep_enable(ep);

	dev_info(dev, "%s:%d INFO: Scheduling %d transfers with %d requests each\n",
		__func__, __LINE__, USB_XFERS, prm->ureq_per_xfer);

	agdev_as_intf_reset_stat(&prm->stat);

	for (i = 0; i < USB_XFERS; i++) {
		if (agdev_iso_alloc_xfer(prm, i, ep))
			return -ENOMEM;

		if (intf == agdev->as_out_intf) {
			agdev_iso_fill_capture_xfer(prm, i);
		} else if (intf == agdev->as_in_intf) {
			agdev_iso_fill_playback_xfer(prm, i, xfer_frames);
		}

		agdev_iso_queue_xfer(prm, i, ep);
	}

	return 0;
}

static int
afunc_get_alt(struct usb_function *fn, unsigned intf)
{
	struct audio_dev *agdev = func_to_agdev(fn);
	struct snd_uac2_chip *uac2 = &agdev->uac2;

	if (intf == agdev->ac_intf)
		return agdev->ac_alt;
	else if (intf == agdev->as_out_intf)
		return agdev->as_out_alt;
	else if (intf == agdev->as_in_intf)
		return agdev->as_in_alt;
	else
		dev_err(uac2->card->dev, "%s:%d ERR: Invalid interface, intf=%d\n",
			__func__, __LINE__, intf);

	return -EINVAL;
}

static void
afunc_disable(struct usb_function *fn)
{
	struct audio_dev *agdev = func_to_agdev(fn);
	struct snd_uac2_chip *uac2 = &agdev->uac2;

	dev_info(uac2->card->dev, "%s:%d INFO: Audio function is disabling\n",
		__func__, __LINE__);

	free_ep(&uac2->p_prm, agdev->in_ep);
	agdev->as_in_alt = 0;

	free_ep(&uac2->c_prm, agdev->out_ep);
	agdev->as_out_alt = 0;
}

static int
in_rq_cur(struct usb_function *fn, const struct usb_ctrlrequest *cr)
{
	struct usb_request *req = fn->config->cdev->req;
	struct audio_dev *agdev = func_to_agdev(fn);
	struct snd_uac2_chip *uac2 = &agdev->uac2;
	struct f_uac2_opts *opts;
	u16 w_length = le16_to_cpu(cr->wLength);
	u16 w_index = le16_to_cpu(cr->wIndex);
	u16 w_value = le16_to_cpu(cr->wValue);
	u8 entity_id = (w_index >> 8) & 0xff;
	u8 control_selector = w_value >> 8;
	int value = -EOPNOTSUPP;
	int srate;

	opts = agdev_to_uac2_opts(agdev);
	srate = opts->srate;

	if (control_selector == UAC2_CS_CONTROL_SAM_FREQ) {
		struct cntrl_cur_lay3 c;
		memset(&c, 0, sizeof(struct cntrl_cur_lay3));

		if (entity_id == USB_CLK_ID)
			c.dCUR = srate;

		value = min_t(unsigned, w_length, sizeof c);
		memcpy(req->buf, &c, value);
	} else if (control_selector == UAC2_CS_CONTROL_CLOCK_VALID) {
		*(u8 *)req->buf = 1;
		value = min_t(unsigned, w_length, 1);
	} else {
		dev_err(uac2->card->dev, "%s:%d ERR: control selector unsupported, cs=%d\n",
			__func__, __LINE__, control_selector);
	}

	return value;
}

static int
in_rq_range(struct usb_function *fn, const struct usb_ctrlrequest *cr)
{
	struct usb_request *req = fn->config->cdev->req;
	struct audio_dev *agdev = func_to_agdev(fn);
	struct snd_uac2_chip *uac2 = &agdev->uac2;
	struct f_uac2_opts *opts;
	u16 w_length = le16_to_cpu(cr->wLength);
	u16 w_index = le16_to_cpu(cr->wIndex);
	u16 w_value = le16_to_cpu(cr->wValue);
	u8 entity_id = (w_index >> 8) & 0xff;
	u8 control_selector = w_value >> 8;
	struct cntrl_range_lay3 r;
	int value = -EOPNOTSUPP;
	int srate;

	opts = agdev_to_uac2_opts(agdev);
	srate = opts->srate;

	if (control_selector == UAC2_CS_CONTROL_SAM_FREQ) {
		if (entity_id == USB_CLK_ID)
			r.dMIN = srate;
		else
			return -EOPNOTSUPP;

		r.dMAX = r.dMIN;
		r.dRES = 0;
		r.wNumSubRanges = 1;

		value = min_t(unsigned, w_length, sizeof r);
		memcpy(req->buf, &r, value);
	} else {
		dev_err(uac2->card->dev, "%s:%d ERR: control selector unsupported, cs=%d\n",
			__func__, __LINE__, control_selector);
	}

	return value;
}

static int
ac_rq_in(struct usb_function *fn, const struct usb_ctrlrequest *cr)
{
	if (cr->bRequest == UAC2_CS_CUR)
		return in_rq_cur(fn, cr);
	else if (cr->bRequest == UAC2_CS_RANGE)
		return in_rq_range(fn, cr);
	else
		return -EOPNOTSUPP;
}

static int
out_rq_cur(struct usb_function *fn, const struct usb_ctrlrequest *cr)
{
	u16 w_length = le16_to_cpu(cr->wLength);
	u16 w_value = le16_to_cpu(cr->wValue);
	u8 control_selector = w_value >> 8;

	if (control_selector == UAC2_CS_CONTROL_SAM_FREQ)
		return w_length;

	return -EOPNOTSUPP;
}

static int
setup_rq_inf(struct usb_function *fn, const struct usb_ctrlrequest *cr)
{
	struct audio_dev *agdev = func_to_agdev(fn);
	struct snd_uac2_chip *uac2 = &agdev->uac2;
	u16 w_index = le16_to_cpu(cr->wIndex);
	u8 intf = w_index & 0xff;

	if (intf != agdev->ac_intf) {
		dev_err(uac2->card->dev, "%s:%d ERR: Invalid interface, intf=%d\n",
			__func__, __LINE__, intf);
		return -EOPNOTSUPP;
	}

	if (cr->bRequestType & USB_DIR_IN)
		return ac_rq_in(fn, cr);
	else if (cr->bRequest == UAC2_CS_CUR)
		return out_rq_cur(fn, cr);

	return -EOPNOTSUPP;
}

static int
afunc_setup(struct usb_function *fn, const struct usb_ctrlrequest *cr)
{
	struct usb_composite_dev *cdev = fn->config->cdev;
	struct audio_dev *agdev = func_to_agdev(fn);
	struct snd_uac2_chip *uac2 = &agdev->uac2;
	struct usb_request *req = cdev->req;
	u16 w_length = le16_to_cpu(cr->wLength);
	int value = -EOPNOTSUPP;

	/* Only Class specific requests are supposed to reach here */
	if ((cr->bRequestType & USB_TYPE_MASK) != USB_TYPE_CLASS)
		return -EOPNOTSUPP;

	if ((cr->bRequestType & USB_RECIP_MASK) == USB_RECIP_INTERFACE)
		value = setup_rq_inf(fn, cr);
	else {
		dev_err(uac2->card->dev, "%s:%d ERR: Request unsupported, bRequestType=%d\n",
			__func__, __LINE__, cr->bRequestType);
	}

	if (value >= 0) {
		req->length = value;
		req->zero = value < w_length;
		value = usb_ep_queue(cdev->gadget->ep0, req, GFP_ATOMIC);
		if (value < 0) {
			dev_err(uac2->card->dev, "%s:%d ERR: Failed to queue request, value=%d\n",
				__func__, __LINE__, value);
			req->status = 0;
		}
	}

	return value;
}

static inline struct f_uac2_opts *to_f_uac2_opts(struct config_item *item)
{
	return container_of(to_config_group(item), struct f_uac2_opts,
			    func_inst.group);
}

static void f_uac2_attr_release(struct config_item *item)
{
	struct f_uac2_opts *opts = to_f_uac2_opts(item);

	usb_put_function_instance(&opts->func_inst);
}

static struct configfs_item_operations f_uac2_item_ops = {
	.release	= f_uac2_attr_release,
};

#define UAC2_ATTRIBUTE_VAR(name, var)						\
static ssize_t f_uac2_opts_##name##_show(struct config_item *item,	\
					 char *page)			\
{									\
	struct f_uac2_opts *opts = to_f_uac2_opts(item);		\
	int result;							\
									\
	mutex_lock(&opts->lock);					\
	result = sprintf(page, "%u\n", opts->var);			\
	mutex_unlock(&opts->lock);					\
									\
	return result;							\
}									\
									\
static ssize_t f_uac2_opts_##name##_store(struct config_item *item,	\
					  const char *page, size_t len)	\
{									\
	struct f_uac2_opts *opts = to_f_uac2_opts(item);		\
	int ret;							\
	u32 num;							\
									\
	mutex_lock(&opts->lock);					\
	if (opts->refcnt) {						\
		ret = -EBUSY;						\
		goto end;						\
	}								\
									\
	ret = kstrtou32(page, 0, &num);					\
	if (ret)							\
		goto end;						\
									\
	opts->var = num;						\
	ret = len;							\
									\
end:									\
	mutex_unlock(&opts->lock);					\
	return ret;							\
}									\
									\
CONFIGFS_ATTR(f_uac2_opts_, name)

#define UAC2_ATTRIBUTE(name)	UAC2_ATTRIBUTE_VAR(name, name)

UAC2_ATTRIBUTE(srate);
UAC2_ATTRIBUTE(p_chmask);
UAC2_ATTRIBUTE_VAR(p_srate, srate);
UAC2_ATTRIBUTE(p_ssize);
UAC2_ATTRIBUTE(c_chmask);
UAC2_ATTRIBUTE_VAR(c_srate, srate);
UAC2_ATTRIBUTE(c_ssize);

static struct configfs_attribute *f_uac2_attrs[] = {
	&f_uac2_opts_attr_srate,
	&f_uac2_opts_attr_p_chmask,
	&f_uac2_opts_attr_p_srate,
	&f_uac2_opts_attr_p_ssize,
	&f_uac2_opts_attr_c_chmask,
	&f_uac2_opts_attr_c_srate,
	&f_uac2_opts_attr_c_ssize,
	NULL,
};

static struct config_item_type f_uac2_func_type = {
	.ct_item_ops	= &f_uac2_item_ops,
	.ct_attrs	= f_uac2_attrs,
	.ct_owner	= THIS_MODULE,
};

static void afunc_free_inst(struct usb_function_instance *f)
{
	struct f_uac2_opts *opts;

	opts = container_of(f, struct f_uac2_opts, func_inst);
	kfree(opts);
}

static struct usb_function_instance *afunc_alloc_inst(void)
{
	struct f_uac2_opts *opts;

	opts = kzalloc(sizeof(*opts), GFP_KERNEL);
	if (!opts)
		return ERR_PTR(-ENOMEM);

	mutex_init(&opts->lock);
	opts->func_inst.free_func_inst = afunc_free_inst;

	config_group_init_type_name(&opts->func_inst.group, "",
				    &f_uac2_func_type);

	opts->srate = UAC2_DEF_SRATE;
	opts->p_chmask = UAC2_DEF_PCHMASK;
	opts->p_ssize = UAC2_DEF_PSSIZE;
	opts->c_chmask = UAC2_DEF_CCHMASK;
	opts->c_ssize = UAC2_DEF_CSSIZE;
	return &opts->func_inst;
}

static void afunc_free(struct usb_function *f)
{
	struct audio_dev *agdev;
	struct f_uac2_opts *opts;

	agdev = func_to_agdev(f);
	opts = container_of(f->fi, struct f_uac2_opts, func_inst);
	kfree(agdev);
	mutex_lock(&opts->lock);
	--opts->refcnt;
	mutex_unlock(&opts->lock);
}

static void afunc_unbind(struct usb_configuration *c, struct usb_function *f)
{
	struct audio_dev *agdev = func_to_agdev(f);
	struct uac2_rtd_params *prm;

	alsa_uac2_exit(agdev);

	prm = &agdev->uac2.p_prm;
	kfree(prm->rbuf);

	prm = &agdev->uac2.c_prm;
	kfree(prm->rbuf);
	usb_free_all_descriptors(f);

	agdev->gadget = NULL;
}

static void afunc_suspend(struct usb_function *f)
{
	struct audio_dev *agdev = func_to_agdev(f);
	struct snd_uac2_chip *uac2 = &agdev->uac2;

	dev_info(uac2->card->dev, "%s:%d INFO: SUSPEND request\n",
		__func__, __LINE__);

	// free_ep(&uac2->p_prm, agdev->in_ep);
	// agdev->as_in_alt = 0;

	// free_ep(&uac2->c_prm, agdev->out_ep);
	// agdev->as_out_alt = 0;
}

static void afunc_resume(struct usb_function *f)
{
	struct audio_dev *agdev = func_to_agdev(f);
	struct snd_uac2_chip *uac2 = &agdev->uac2;

	dev_info(uac2->card->dev, "%s:%d INFO: RESUME request\n",
		__func__, __LINE__);
}

static struct usb_function *afunc_alloc(struct usb_function_instance *fi)
{
	struct audio_dev *agdev;
	struct f_uac2_opts *opts;

	agdev = kzalloc(sizeof(*agdev), GFP_KERNEL);
	if (agdev == NULL)
		return ERR_PTR(-ENOMEM);

	spin_lock_init(&agdev->uac2.p_prm.lock);
	spin_lock_init(&agdev->uac2.c_prm.lock);

	opts = container_of(fi, struct f_uac2_opts, func_inst);
	mutex_lock(&opts->lock);
	++opts->refcnt;
	mutex_unlock(&opts->lock);

	agdev->func.name = "uac2_az01_func";
	agdev->func.bind = afunc_bind;
	agdev->func.unbind = afunc_unbind;
	agdev->func.set_alt = afunc_set_alt;
	agdev->func.get_alt = afunc_get_alt;
	agdev->func.disable = afunc_disable;
	agdev->func.setup = afunc_setup;
	agdev->func.free_func = afunc_free;
	agdev->func.suspend = afunc_suspend;
	agdev->func.resume = afunc_resume;

	// spin_lock_init(&agdev->uac2.p_sync_lock);

	return &agdev->func;
}

#ifdef CONFIG_USB_CONFIGFS_F_UAC2_AZ01_REPLACE
DECLARE_USB_FUNCTION_INIT(uac2, afunc_alloc_inst, afunc_alloc);
#else
DECLARE_USB_FUNCTION_INIT(uac2_az01, afunc_alloc_inst, afunc_alloc);
#endif
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Yadwinder Singh");
MODULE_AUTHOR("Jaswinder Singh");
