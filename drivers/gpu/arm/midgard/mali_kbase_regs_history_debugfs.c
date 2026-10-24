/*
 *
 * (C) COPYRIGHT 2016 ARM Limited. All rights reserved.
 *
 * This program is free software and is provided to you under the terms of the
 * GNU General Public License version 2 as published by the Free Software
 * Foundation, and any use by you of this program is subject to the terms
 * of such GNU licence.
 *
 * A copy of the licence is included with the program, and can also be obtained
 * from Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA  02110-1301, USA.
 *
 */



#include "mali_kbase.h"

#include "mali_kbase_regs_history_debugfs.h"

#if defined(CONFIG_DEBUG_FS) && !defined(CONFIG_MALI_NO_MALI)

#include <linux/debugfs.h>
#include <linux/ktime.h>
#include <linux/limits.h>
#include <linux/pm_runtime.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include "mali_midg_regmap.h"

struct regs_history_snapshot {
	struct kbase_io_access *buf;
	size_t count;
	size_t iters;
	bool enabled;
};

struct pm_debug_reg {
	const char *name;
	u16 offset;
};

#define PM_DEBUG_REG(name) { #name, name }
static const struct pm_debug_reg pm_debug_regs[] = {
	PM_DEBUG_REG(GPU_ID), PM_DEBUG_REG(GPU_STATUS),
	PM_DEBUG_REG(GPU_IRQ_RAWSTAT), PM_DEBUG_REG(GPU_IRQ_MASK),
	PM_DEBUG_REG(GPU_IRQ_STATUS),
	PM_DEBUG_REG(PWR_OVERRIDE0), PM_DEBUG_REG(PWR_OVERRIDE1),
	PM_DEBUG_REG(JM_CONFIG), PM_DEBUG_REG(SHADER_CONFIG),
	PM_DEBUG_REG(TILER_CONFIG), PM_DEBUG_REG(L2_MMU_CONFIG),
	PM_DEBUG_REG(SHADER_READY_LO), PM_DEBUG_REG(SHADER_READY_HI),
	PM_DEBUG_REG(TILER_READY_LO), PM_DEBUG_REG(TILER_READY_HI),
	PM_DEBUG_REG(L2_READY_LO), PM_DEBUG_REG(L2_READY_HI),
	PM_DEBUG_REG(SHADER_PWRTRANS_LO), PM_DEBUG_REG(SHADER_PWRTRANS_HI),
	PM_DEBUG_REG(TILER_PWRTRANS_LO), PM_DEBUG_REG(TILER_PWRTRANS_HI),
	PM_DEBUG_REG(L2_PWRTRANS_LO), PM_DEBUG_REG(L2_PWRTRANS_HI),
	PM_DEBUG_REG(SHADER_PWRACTIVE_LO), PM_DEBUG_REG(TILER_PWRACTIVE_LO),
	{ "JOB_IRQ_RAWSTAT", JOB_CONTROL_REG(JOB_IRQ_RAWSTAT) },
	{ "JOB_IRQ_MASK", JOB_CONTROL_REG(JOB_IRQ_MASK) },
	{ "JOB_IRQ_STATUS", JOB_CONTROL_REG(JOB_IRQ_STATUS) },
	{ "JS0_STATUS", JOB_SLOT_REG(0, JS_STATUS) },
	{ "JS1_STATUS", JOB_SLOT_REG(1, JS_STATUS) },
	{ "JS2_STATUS", JOB_SLOT_REG(2, JS_STATUS) },
};
#undef PM_DEBUG_REG

struct pm_debug_snapshot {
	u64 time_ns, desired_shader, desired_tiler;
	u64 available_shader, available_tiler, available_l2;
	u64 needed_shader, inuse_shader;
	u64 powering_shader, powering_tiler, powering_l2;
	unsigned long clock_hz;
	int voltage_uv, active_count, l2_users, l2_powered;
	u32 needed_tiler, inuse_tiler;
	bool powered, desired, off_wait, on_required, off_pending;
	bool runtime_active, read_regs;
	u32 values[ARRAY_SIZE(pm_debug_regs)];
};

static void pm_debug_take_snapshot(struct kbase_device *kbdev,
		struct pm_debug_snapshot *s)
{
	struct kbase_pm_backend_data *b = &kbdev->pm.backend;
	unsigned long flags;
	unsigned int i;

	memset(s, 0, sizeof(*s));
	s->time_ns = ktime_get_mono_fast_ns();
	s->clock_hz = kbdev->clock ? clk_get_rate(kbdev->clock) : 0;
	s->voltage_uv = kbdev->regulator ?
		regulator_get_voltage(kbdev->regulator) : 0;
	spin_lock_irqsave(&kbdev->hwaccess_lock, flags);
	spin_lock(&b->gpu_powered_lock);
	s->powered = b->gpu_powered;
	s->desired = b->gpu_in_desired_state;
	s->off_wait = b->poweroff_wait_in_progress;
	s->on_required = b->poweron_required;
	s->off_pending = kbdev->poweroff_pending;
	s->active_count = READ_ONCE(kbdev->pm.active_count);
	s->l2_users = kbdev->l2_users_count;
	s->l2_powered = b->l2_powered;
	s->desired_shader = b->desired_shader_state;
	s->desired_tiler = b->desired_tiler_state;
	s->available_shader = kbdev->shader_available_bitmap;
	s->available_tiler = kbdev->tiler_available_bitmap;
	s->available_l2 = kbdev->l2_available_bitmap;
	s->needed_shader = kbdev->shader_needed_bitmap;
	s->inuse_shader = kbdev->shader_inuse_bitmap;
	s->needed_tiler = kbdev->tiler_needed_cnt;
	s->inuse_tiler = kbdev->tiler_inuse_cnt;
	s->powering_shader = b->powering_on_shader_state;
	s->powering_tiler = b->powering_on_tiler_state;
	s->powering_l2 = b->powering_on_l2_state;
	s->runtime_active = pm_runtime_active(kbdev->dev);
	s->read_regs = s->powered && s->runtime_active;
	/* Do not wake the GPU or add diagnostic reads to its MMIO history. */
	if (s->read_regs)
		for (i = 0; i < ARRAY_SIZE(pm_debug_regs); i++)
			s->values[i] = readl(kbdev->reg + pm_debug_regs[i].offset);
	spin_unlock(&b->gpu_powered_lock);
	spin_unlock_irqrestore(&kbdev->hwaccess_lock, flags);
}

static int pm_state_show(struct seq_file *sfile, void *data)
{
	struct kbase_device *kbdev = sfile->private;
	struct pm_debug_snapshot s;
	unsigned int i;

	pm_debug_take_snapshot(kbdev, &s);
	seq_printf(sfile, "time_ns=%llu clock_hz=%lu voltage_uv=%d\n",
			s.time_ns, s.clock_hz, s.voltage_uv);
	seq_printf(sfile,
		"powered=%u runtime_active=%u mmio=%u desired=%u off_wait=%u on_required=%u off_pending=%u\n",
		s.powered, s.runtime_active, s.read_regs, s.desired, s.off_wait,
		s.on_required, s.off_pending);
	seq_printf(sfile, "active=%d l2_users=%d l2_powered=%d\n",
			s.active_count, s.l2_users, s.l2_powered);
	seq_printf(sfile, "desired shader=%llx tiler=%llx\n",
			s.desired_shader, s.desired_tiler);
	seq_printf(sfile, "available shader=%llx tiler=%llx l2=%llx\n",
			s.available_shader, s.available_tiler, s.available_l2);
	seq_printf(sfile, "needed shader=%llx tiler=%u inuse shader=%llx tiler=%u\n",
			s.needed_shader, s.needed_tiler, s.inuse_shader, s.inuse_tiler);
	seq_printf(sfile, "powering shader=%llx tiler=%llx l2=%llx\n",
			s.powering_shader, s.powering_tiler, s.powering_l2);
	seq_printf(sfile, "features=%*pb issues=%*pb\n",
			BASE_HW_FEATURE_END, kbdev->hw_features_mask,
			BASE_HW_ISSUE_END, kbdev->hw_issues_mask);
	if (s.read_regs)
		for (i = 0; i < ARRAY_SIZE(pm_debug_regs); i++)
			seq_printf(sfile, "%s[%04x]=%08x\n",
				pm_debug_regs[i].name, pm_debug_regs[i].offset,
				s.values[i]);
	else
		seq_puts(sfile, "MMIO skipped: GPU is not powered/runtime-active\n");
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(pm_state);

void kbase_pm_debug_stall(struct kbase_device *kbdev)
{
	struct kbase_io_history *h = &kbdev->io_history;
	struct pm_debug_snapshot s;
	unsigned long flags;
	unsigned int i;
	size_t count;

	spin_lock_irqsave(&h->lock, flags);
	if (h->pm_stall_reported) {
		spin_unlock_irqrestore(&h->lock, flags);
		return;
	}
	h->pm_stall_reported = true;
	WRITE_ONCE(h->enabled, false);
	count = h->count;
	spin_unlock_irqrestore(&h->lock, flags);
	pm_debug_take_snapshot(kbdev, &s);
	dev_warn(kbdev->dev,
		"PM stalled >5s; MMIO recording stopped at %zu accesses; no GPU reset\n",
		count);
	dev_warn(kbdev->dev,
		"PM powered=%u desired=%u off_wait=%u on_required=%u active=%d l2_users=%d clock_hz=%lu voltage_uv=%d\n",
		s.powered, s.desired, s.off_wait, s.on_required,
		s.active_count, s.l2_users, s.clock_hz, s.voltage_uv);
	dev_warn(kbdev->dev,
		"PM desired shader=%llx tiler=%llx needed shader=%llx tiler=%u\n",
		s.desired_shader, s.desired_tiler, s.needed_shader, s.needed_tiler);
	if (s.read_regs)
		for (i = 0; i < ARRAY_SIZE(pm_debug_regs); i++)
			dev_warn(kbdev->dev, "PM %s[%04x]=%08x\n",
				pm_debug_regs[i].name, pm_debug_regs[i].offset,
				s.values[i]);
	else
		dev_warn(kbdev->dev, "PM MMIO skipped: GPU not powered/runtime-active\n");
	dump_stack();
}


static int regs_history_size_get(void *data, u64 *val)
{
	struct kbase_io_history *const h = data;

	*val = h->size;

	return 0;
}

static int regs_history_size_set(void *data, u64 val)
{
	struct kbase_io_history *const h = data;

	if (!val || val > U16_MAX)
		return -EINVAL;
	return kbase_io_history_resize(h, (u16)val);
}


DEFINE_SIMPLE_ATTRIBUTE(regs_history_size_fops,
		regs_history_size_get,
		regs_history_size_set,
		"%llu\n");


/**
 * regs_history_show - show callback for the register access history file.
 *
 * @sfile: The debugfs entry
 * @data: Data associated with the entry
 *
 * This function is called to dump all recent accesses to the GPU registers.
 *
 * @return 0 if successfully prints data in debugfs entry file, failure
 * otherwise
 */
static int regs_history_show(struct seq_file *sfile, void *data)
{
	const struct regs_history_snapshot *snapshot = sfile->private;
	size_t i;

	seq_printf(sfile, "Last %zu register accesses of %zu total:\n",
			snapshot->iters, snapshot->count);
	seq_printf(sfile, "Recording: %s; timestamps are recording time\n",
			snapshot->enabled ? "enabled" : "disabled");
	for (i = 0; i < snapshot->iters; ++i) {
		const struct kbase_io_access *io = &snapshot->buf[i];
		char const access = (io->addr & 1) ? 'w' : 'r';

		seq_printf(sfile,
			"%6zu: %c: reg 0x%04x val %08x time_ns=%llu cpu=%u pid=%d caller=%pS\n",
			snapshot->count - snapshot->iters + i, access,
			(u32)(io->addr & ~(uintptr_t)1), io->value,
			io->timestamp_ns, io->cpu, io->pid, (void *)io->caller);
	}

	return 0;
}

static void regs_history_copy_locked(struct kbase_io_history *h,
		struct regs_history_snapshot *snapshot)
{
	size_t start, first;

	lockdep_assert_held(&h->lock);
	snapshot->count = h->count;
	snapshot->iters = min_t(size_t, h->count, h->size);
	snapshot->enabled = READ_ONCE(h->enabled);
	start = (h->count - snapshot->iters) % h->size;
	first = min_t(size_t, snapshot->iters, h->size - start);
	memcpy(snapshot->buf, &h->buf[start], first * sizeof(*h->buf));
	memcpy(snapshot->buf + first, h->buf,
			(snapshot->iters - first) * sizeof(*h->buf));
}

/**
 * regs_history_open - open operation for regs_history debugfs file
 *
 * @in: &struct inode pointer
 * @file: &struct file pointer
 *
 * @return file descriptor
 */
static int regs_history_open(struct inode *in, struct file *file)
{
	struct kbase_io_history *h = in->i_private;
	struct regs_history_snapshot *snapshot;
	unsigned long flags;
	u16 size;
	int attempt, err = -EAGAIN;

	snapshot = kzalloc(sizeof(*snapshot), GFP_KERNEL);
	if (!snapshot)
		return -ENOMEM;
	for (attempt = 0; attempt < 3; attempt++) {
		size = READ_ONCE(h->size);
		if (!size) {
			err = -ENODATA;
			break;
		}
		snapshot->buf = kvmalloc_array(size, sizeof(*h->buf), GFP_KERNEL);
		if (!snapshot->buf) {
			err = -ENOMEM;
			break;
		}
		spin_lock_irqsave(&h->lock, flags);
		if (h->size <= size) {
			regs_history_copy_locked(h, snapshot);
			spin_unlock_irqrestore(&h->lock, flags);
			err = single_open(file, &regs_history_show, snapshot);
			if (!err)
				return 0;
			break;
		}
		spin_unlock_irqrestore(&h->lock, flags);
		kvfree(snapshot->buf);
		snapshot->buf = NULL;
	}
	kvfree(snapshot->buf);
	kfree(snapshot);
	return err;
}

static int regs_history_release(struct inode *in, struct file *file)
{
	struct seq_file *sfile = file->private_data;
	struct regs_history_snapshot *snapshot = sfile->private;

	kvfree(snapshot->buf);
	kfree(snapshot);
	return single_release(in, file);
}

static const struct file_operations regs_history_fops = {
	.open = &regs_history_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = regs_history_release,
};


void kbasep_regs_history_debugfs_init(struct kbase_device *kbdev)
{
	debugfs_create_file("pm_state", 0400, kbdev->mali_debugfs_directory,
			kbdev, &pm_state_fops);
	debugfs_create_bool("regs_history_enabled", S_IRUGO | S_IWUSR,
			kbdev->mali_debugfs_directory,
			&kbdev->io_history.enabled);
	debugfs_create_file("regs_history_size", S_IRUGO | S_IWUSR,
			kbdev->mali_debugfs_directory,
			&kbdev->io_history, &regs_history_size_fops);
	debugfs_create_file("regs_history", S_IRUGO,
			kbdev->mali_debugfs_directory, &kbdev->io_history,
			&regs_history_fops);
}


#endif /* CONFIG_DEBUG_FS */
