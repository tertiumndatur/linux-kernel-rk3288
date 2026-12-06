#include <linux/slab.h>
#include <linux/time.h>
#include <linux/math64.h>
#include <linux/export.h>
#include <linux/spinlock.h>
#include <sound/core.h>
#include <sound/control.h>
#include <sound/tlv.h>
#include <sound/info.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/timer.h>
#include <sound/pcm_sync_stream.h>


struct snd_pcm_sync_stream_callbacks_storage {
	struct snd_pcm_sync_stream_callbacks	callbacks;
	void * target_handle;
	bool registered;
	spinlock_t lock;
};

static struct snd_pcm_sync_stream_callbacks_storage callbacks_storage = {
	.registered = false,
	.lock = __SPIN_LOCK_UNLOCKED(callbacks_storage.lock),
};


int snd_pcm_register_sync_stream_callbacks(void *target_handle, struct snd_pcm_sync_stream_callbacks *callbacks)
{
	int ret;
	unsigned long flags;

	spin_lock_irqsave(&callbacks_storage.lock, flags);

	printk("handle=%p\n", target_handle);

	if (callbacks_storage.registered) {
		printk("callbacks already registered");
		ret = -1;
	} else {
		callbacks_storage.target_handle = target_handle;
		callbacks_storage.callbacks = *callbacks;
		callbacks_storage.registered = true;
		ret = 0;
	}

	spin_unlock_irqrestore(&callbacks_storage.lock, flags);

	return ret;
}
EXPORT_SYMBOL(snd_pcm_register_sync_stream_callbacks);


int snd_pcm_unregister_sync_stream_callbacks(void *target_handle)
{
	int ret;
	unsigned long flags;

	spin_lock_irqsave(&callbacks_storage.lock, flags);

	printk("handle=%p\n", target_handle);

	if (!callbacks_storage.registered) {
		printk("callbacks not registered");
		ret = -1;
	} else if (callbacks_storage.target_handle != target_handle) {
		printk("target handle missmatch, got=%p, expected=%p",
			target_handle, callbacks_storage.target_handle);
		ret = -2;
	} else {
		callbacks_storage.registered = false;
	}

	spin_unlock_irqrestore(&callbacks_storage.lock, flags);

	return ret;
}
EXPORT_SYMBOL(snd_pcm_unregister_sync_stream_callbacks);


int snd_pcm_on_sync_stream_started()
{
	int ret;
	unsigned long flags;

	spin_lock_irqsave(&callbacks_storage.lock, flags);

	printk("\n");

	if (callbacks_storage.registered) {
		if (callbacks_storage.callbacks.on_sync_stream_started != NULL) {
			callbacks_storage.callbacks.on_sync_stream_started(callbacks_storage.target_handle);
		}
		ret = 0;
	} else {
		ret = -1;
	}

	spin_unlock_irqrestore(&callbacks_storage.lock, flags);

	return ret;
}


int snd_pcm_on_sync_stream_stopped()
{
	int ret;
	unsigned long flags;

	spin_lock_irqsave(&callbacks_storage.lock, flags);

	printk("\n");

	if (callbacks_storage.registered) {
		if (callbacks_storage.callbacks.on_sync_stream_stopped != NULL) {
			callbacks_storage.callbacks.on_sync_stream_stopped(callbacks_storage.target_handle);
		}
		ret = 0;
	} else {
		ret = -1;
	}

	spin_unlock_irqrestore(&callbacks_storage.lock, flags);

	return ret;
}


int snd_pcm_on_sync_stream_period_elapsed(struct snd_pcm_sync_stream_syncdata *syncdata)
{
	int ret;
	unsigned long flags;

	spin_lock_irqsave(&callbacks_storage.lock, flags);

	// printk("fdelta=%lu, jdelta=%lu, tsdelta=%lld us\n",
	// 		syncdata->frames, syncdata->jiffies, ktime_to_us(syncdata->tstamp));

	if (callbacks_storage.registered) {
		if (callbacks_storage.callbacks.on_sync_stream_period_elapsed != NULL) {
			callbacks_storage.callbacks.on_sync_stream_period_elapsed(callbacks_storage.target_handle, syncdata);
		}
		ret = 0;
	} else {
		ret = -1;
	}

	spin_unlock_irqrestore(&callbacks_storage.lock, flags);

	return ret;
}
