// SPDX-License-Identifier: GPL-2.0
#if defined(CONFIG_SYNC_FILE) && !defined(CONFIG_SYNC)

#include <linux/anon_inodes.h>
#include <linux/dma-fence.h>
#include <linux/fdtable.h>
#include <linux/file.h>
#include <linux/sync_file.h>

#include <mali_kbase.h>
#include <mali_kbase_sync_file.h>

static DEFINE_SPINLOCK(kbase_sync_file_lock);

static const char *kbase_sync_file_driver_name(struct dma_fence *fence)
{
	return "mali";
}

static const char *kbase_sync_file_timeline_name(struct dma_fence *fence)
{
	return "mali.timeline";
}

static const struct dma_fence_ops kbase_sync_file_ops = {
	.get_driver_name = kbase_sync_file_driver_name,
	.get_timeline_name = kbase_sync_file_timeline_name,
};

static const struct file_operations kbase_stream_fops = {
	.owner = THIS_MODULE,
};

int kbase_stream_create(const char *name, int *out_fd)
{
	int fd;

	/* The vendor stream fd is an ABI placeholder, not a sync timeline. */
	fd = anon_inode_getfd(name, &kbase_stream_fops, NULL, O_CLOEXEC);
	if (fd < 0)
		return fd;
	*out_fd = fd;
	return 0;
}

int kbase_fence_validate(int fd)
{
	struct dma_fence *fence = sync_file_get_fence(fd);

	if (!fence)
		return -EINVAL;
	dma_fence_put(fence);
	return 0;
}

static int kbase_sync_file_create(struct kbase_jd_atom *katom)
{
	struct dma_fence *fence;
	struct sync_file *sync_file;
	int fd;

	fence = kzalloc(sizeof(*fence), GFP_KERNEL);
	if (!fence)
		return -ENOMEM;

	dma_fence_init(fence, &kbase_sync_file_ops, &kbase_sync_file_lock,
		       katom->explicit_fence_context,
		       ++katom->explicit_fence_seqno);
	sync_file = sync_file_create(fence);
	if (!sync_file) {
		dma_fence_put(fence);
		return -ENOMEM;
	}

	fd = get_unused_fd_flags(O_CLOEXEC);
	if (fd < 0) {
		fput(sync_file->file);
		dma_fence_put(fence);
		return fd;
	}

	/* Keep the atom's reference even if userspace closes the new fd. */
	katom->explicit_fence_out = fence;
	fd_install(fd, sync_file->file);
	return fd;
}

int kbase_sync_file_prepare(struct kbase_jd_atom *katom)
{
	struct base_fence fence;
	void __user *address = (void __user *)(uintptr_t)katom->jc;
	int fd;

	lockdep_assert_held(&katom->kctx->jctx.lock);
	if (copy_from_user(&fence, address, sizeof(fence)))
		return -EINVAL;

	if ((katom->core_req & BASE_JD_REQ_SOFT_JOB_TYPE) ==
	    BASE_JD_REQ_SOFT_FENCE_WAIT) {
		katom->explicit_fence_in = sync_file_get_fence(fence.basep.fd);
		return katom->explicit_fence_in ? 0 : -EINVAL;
	}

	/* Vendor 10.6 accepts stream_fd but creates an independent atom fence. */
	fd = kbase_sync_file_create(katom);
	if (fd < 0)
		return fd;
	fence.basep.fd = fd;
	if (copy_to_user(address, &fence, sizeof(fence))) {
		dma_fence_put(katom->explicit_fence_out);
		katom->explicit_fence_out = NULL;
		close_fd(fd);
		return -EINVAL;
	}
	return 0;
}

static enum base_jd_event_code
kbase_sync_file_trigger(struct kbase_jd_atom *katom)
{
	struct dma_fence *fence = katom->explicit_fence_out;
	int error = katom->event_code == BASE_JD_EVENT_DONE ? 0 : -EFAULT;
	unsigned long flags;

	if (!fence)
		return BASE_JD_EVENT_JOB_CANCELLED;

	spin_lock_irqsave(fence->lock, flags);
	if (!dma_fence_is_signaled_locked(fence)) {
		if (error)
			dma_fence_set_error(fence, error);
		dma_fence_signal_locked(fence);
	}
	spin_unlock_irqrestore(fence->lock, flags);

	dma_fence_put(fence);
	katom->explicit_fence_out = NULL;
	return error ? BASE_JD_EVENT_JOB_CANCELLED : BASE_JD_EVENT_DONE;
}

static void kbase_sync_file_wait_worker(struct work_struct *work)
{
	struct kbase_jd_atom *katom = container_of(work, struct kbase_jd_atom, work);
	struct kbase_context *kctx = katom->kctx;

	mutex_lock(&kctx->jctx.lock);
	kbasep_remove_waiting_soft_job(katom);
	kbase_finish_soft_job(katom);
	if (jd_done_nolock(katom, NULL))
		kbase_js_sched_all(kctx->kbdev);
	mutex_unlock(&kctx->jctx.lock);
}

static void kbase_sync_file_wait_callback(struct dma_fence *fence,
					struct dma_fence_cb *callback)
{
	struct kbase_jd_atom *katom = container_of(callback, struct kbase_jd_atom,
						 explicit_fence_cb);

	/* dma_fence invokes callbacks with its spinlock held. */
	if (dma_fence_get_status_locked(fence) < 0)
		katom->event_code = BASE_JD_EVENT_JOB_CANCELLED;
	queue_work(katom->kctx->jctx.job_done_wq, &katom->work);
}

int kbase_sync_file_process(struct kbase_jd_atom *katom)
{
	int ret;

	lockdep_assert_held(&katom->kctx->jctx.lock);
	if ((katom->core_req & BASE_JD_REQ_SOFT_JOB_TYPE) ==
	    BASE_JD_REQ_SOFT_FENCE_TRIGGER) {
		katom->event_code = kbase_sync_file_trigger(katom);
		return 0;
	}

	INIT_WORK(&katom->work, kbase_sync_file_wait_worker);
	ret = dma_fence_add_callback(katom->explicit_fence_in,
				     &katom->explicit_fence_cb,
				     kbase_sync_file_wait_callback);
	if (ret) {
		/* The vendor treats an already-signaled fence as complete,
		 * including one that was signaled with an error.
		 */
		if (ret != -ENOENT)
			katom->event_code = BASE_JD_EVENT_JOB_CANCELLED;
		return 0;
	}

	/* The completion worker takes jctx.lock before removing this entry. */
	kbasep_add_waiting_soft_job(katom);
	return 1;
}

void kbase_sync_file_cancel_wait(struct kbase_jd_atom *katom)
{
	lockdep_assert_held(&katom->kctx->jctx.lock);
	if (!dma_fence_remove_callback(katom->explicit_fence_in,
				       &katom->explicit_fence_cb))
		return;

	katom->event_code = BASE_JD_EVENT_JOB_CANCELLED;
	kbasep_remove_waiting_soft_job(katom);
	kbase_finish_soft_job(katom);
	if (jd_done_nolock(katom, NULL))
		kbase_js_sched_all(katom->kctx->kbdev);
}

void kbase_sync_file_finish(struct kbase_jd_atom *katom)
{
	if (katom->explicit_fence_out)
		kbase_sync_file_trigger(katom);
	dma_fence_put(katom->explicit_fence_in);
	katom->explicit_fence_in = NULL;
}

#endif
