// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) Fuzhou Rockchip Electronics Co.Ltd
 * Author:Mark Yao <mark.yao@rock-chips.com>
 */

#include <drm/drm.h>
#include <drm/drm_fb_helper.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_prime.h>
#include <drm/drm_probe_helper.h>
#include <linux/dma-buf.h>
#include <linux/fdtable.h>
#include <linux/fcntl.h>
#include <linux/mm.h>
#include <linux/moduleparam.h>
#include <linux/of_reserved_mem.h>
#include <linux/uaccess.h>

#include "rockchip_drm_drv.h"
#include "rockchip_drm_gem.h"
#include "rockchip_drm_fb.h"
#include "rockchip_drm_fbdev.h"

#define PREFERRED_BPP		32
#define to_drm_private(x) \
		container_of(x, struct rockchip_drm_private, fbdev_helper)

static bool rockchip_fbdev_legacy_phys_ioctl = true;
module_param_named(fbdev_legacy_phys_ioctl,
		   rockchip_fbdev_legacy_phys_ioctl, bool, 0644);
MODULE_PARM_DESC(fbdev_legacy_phys_ioctl,
		 "Return fb physical base from ioctl 0x4621 instead of a dma-buf fd");

static int rockchip_fbdev_open(struct fb_info *info, int user)
{
	u64 visible_phys = (u64)info->fix.smem_start +
		(u64)info->var.yoffset * info->fix.line_length +
		(u64)info->var.xoffset * (info->var.bits_per_pixel >> 3);

	pr_info("rockchipdrmfb: open user=%d smem_start=0x%08lx smem_len=%u line_length=%u visible_phys=0x%llx var=%ux%u virt=%ux%u offs=%u,%u bpp=%u flags=0x%x\n",
		user, info->fix.smem_start, info->fix.smem_len,
		info->fix.line_length, (unsigned long long)visible_phys,
		info->var.xres, info->var.yres, info->var.xres_virtual,
		info->var.yres_virtual, info->var.xoffset,
		info->var.yoffset, info->var.bits_per_pixel, info->flags);

	return 0;
}

static int rockchip_fbdev_release(struct fb_info *info, int user)
{
	pr_info("rockchipdrmfb: release user=%d\n", user);

	return 0;
}

static int rockchip_fbdev_check_var(struct fb_var_screeninfo *var,
				    struct fb_info *info)
{
	u64 requested_size = 0;
	bool reject_noop = false;
	int ret = 0;

	if (var->pixclock)
		var->pixclock = 0;

	var->bits_per_pixel = info->var.bits_per_pixel;
	var->red = info->var.red;
	var->green = info->var.green;
	var->blue = info->var.blue;
	var->transp = info->var.transp;
	var->grayscale = info->var.grayscale;
	var->nonstd = info->var.nonstd;

	if (var->xres != info->var.xres || var->yres != info->var.yres ||
	    var->xres_virtual < var->xres ||
	    var->yres_virtual < var->yres ||
	    var->xoffset + var->xres > var->xres_virtual ||
	    var->yoffset + var->yres > var->yres_virtual) {
		ret = -EINVAL;
		goto out;
	}

	requested_size = (u64)info->fix.line_length * var->yres_virtual;
	if (requested_size > info->fix.smem_len)
		ret = -EINVAL;

    if (!ret &&
    	    var->xres == info->var.xres &&
    	    var->yres == info->var.yres &&
    	    var->xres_virtual == info->var.xres_virtual &&
    	    var->yres_virtual == info->var.yres_virtual &&
    	    var->xoffset == info->var.xoffset &&
    	    var->yoffset == info->var.yoffset) {
    		reject_noop = true;
    		ret = -EINVAL;
    	}

out:
	pr_info("rockchipdrmfb: check_var %ux%u virt=%ux%u offs=%u,%u bpp=%u line=%u req=%llu smem=%u ret=%d\n",
		var->xres, var->yres, var->xres_virtual, var->yres_virtual,
		var->xoffset, var->yoffset, var->bits_per_pixel,
		info->fix.line_length, (unsigned long long)requested_size,
		info->fix.smem_len, ret);

	return ret;
}

static int rockchip_fbdev_set_par(struct fb_info *info)
{
	int ret;

	ret = drm_fb_helper_set_par(info);
	pr_info("rockchipdrmfb: set_par ret=%d\n", ret);

	return ret;
}

static int rockchip_fbdev_pan_display(struct fb_var_screeninfo *var,
				      struct fb_info *info)
{
	u64 visible_phys = (u64)info->fix.smem_start +
		(u64)var->yoffset * info->fix.line_length +
		(u64)var->xoffset * (var->bits_per_pixel >> 3);
	u32 page = var->yres ? var->yoffset / var->yres : 0;
	int ret;

	ret = drm_fb_helper_pan_display(var, info);
	pr_info("rockchipdrmfb: pan_display offs=%u,%u page=%u visible_phys=0x%llx virt=%ux%u line=%u ret=%d\n",
		var->xoffset, var->yoffset, page,
		(unsigned long long)visible_phys,
		var->xres_virtual, var->yres_virtual,
		info->fix.line_length, ret);

	return ret;
}

static int rockchip_fbdev_ioctl(struct fb_info *info, unsigned int cmd,
				unsigned long arg)
{
	struct drm_fb_helper *helper = info->par;
	struct rockchip_drm_private *private = to_drm_private(helper);
	struct fb_dmabuf_export dmaexp;
	struct dma_buf *dmabuf;
	void __user *argp = (void __user *)arg;
	int ret;

	if (cmd == FBIOGET_DMABUF) {
		if (READ_ONCE(rockchip_fbdev_legacy_phys_ioctl)) {
			__u64 phys;

			if (info->var.xoffset || info->var.yoffset) {
				struct fb_var_screeninfo var = info->var;
				u32 old_xoffset = info->var.xoffset;
				u32 old_yoffset = info->var.yoffset;
				int pan_ret;

				var.xoffset = 0;
				var.yoffset = 0;
				pan_ret = drm_fb_helper_pan_display(&var, info);
				pr_info("rockchipdrmfb: FBIOGET_PHYS reset pan offs=0,0 ret=%d old_offs=%u,%u\n",
					pan_ret, old_xoffset, old_yoffset);
			}

			phys = (__u64)info->fix.smem_start;
			pr_info("rockchipdrmfb: FBIOGET_PHYS smem_start=0x%llx smem_len=%u line=%u page0=0x%llx page1=0x%llx page2=0x%llx current_offs=%u,%u\n",
				(unsigned long long)phys, info->fix.smem_len,
				info->fix.line_length,
				(unsigned long long)phys,
				(unsigned long long)(phys +
					(u64)info->fix.line_length * info->var.yres),
				(unsigned long long)(phys +
					(u64)info->fix.line_length * info->var.yres * 2),
				info->var.xoffset, info->var.yoffset);

			if (copy_to_user((__u64 __user *)arg, &phys, sizeof(phys)))
				return -EFAULT;

			return 0;
		}

		if (!private->fbdev_bo)
			return -ENODEV;

		if (copy_from_user(&dmaexp, argp, sizeof(dmaexp)))
			return -EFAULT;

		dmabuf = drm_gem_prime_export(private->fbdev_bo, O_RDWR);
		if (IS_ERR(dmabuf))
			return PTR_ERR(dmabuf);

		ret = dma_buf_fd(dmabuf, dmaexp.flags);
		if (ret < 0) {
			dma_buf_put(dmabuf);
			return ret;
		}

		dmaexp.fd = ret;
		pr_info("rockchipdrmfb: FBIOGET_DMABUF dmabuf_fd=%u fd_flags=0x%x bo_size=%zu dmabuf_size=%zu smem_start=0x%lx smem_len=%u line=%u current_offs=%u,%u\n",
			dmaexp.fd, dmaexp.flags, private->fbdev_bo->size,
			dmabuf->size, info->fix.smem_start, info->fix.smem_len,
			info->fix.line_length,
			info->var.xoffset, info->var.yoffset);

		if (copy_to_user(argp, &dmaexp, sizeof(dmaexp))) {
			close_fd(ret);
			return -EFAULT;
		}

		return 0;
	}

	ret = drm_fb_helper_ioctl(info, cmd, arg);
	pr_info("rockchipdrmfb: driver ioctl cmd=0x%x ret=%d\n", cmd, ret);

	return ret;
}

static int rockchip_fbdev_mmap(struct fb_info *info,
			       struct vm_area_struct *vma)
{
	struct drm_fb_helper *helper = info->par;
	struct rockchip_drm_private *private = to_drm_private(helper);

	if (info->fix.smem_start) {
		pr_info("rockchipdrmfb: mmap smem_start=0x%08lx len=%u pgoff=%lu vm_start=0x%lx vm_end=0x%lx vm_pages=%lu\n",
			info->fix.smem_start, info->fix.smem_len,
			vma->vm_pgoff, vma->vm_start, vma->vm_end,
			(vma->vm_end - vma->vm_start) >> PAGE_SHIFT);
		vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);
		return vm_iomap_memory(vma, info->fix.smem_start,
				       info->fix.smem_len);
	}

	return rockchip_gem_mmap_buf(private->fbdev_bo, vma);
}

static const struct fb_ops rockchip_drm_fbdev_ops = {
	.owner		= THIS_MODULE,
	.fb_open	= rockchip_fbdev_open,
	.fb_release	= rockchip_fbdev_release,
	.fb_check_var	= rockchip_fbdev_check_var,
	.fb_set_par	= rockchip_fbdev_set_par,
	.fb_setcmap	= drm_fb_helper_setcmap,
	.fb_blank	= drm_fb_helper_blank,
	.fb_pan_display	= rockchip_fbdev_pan_display,
	.fb_debug_enter = drm_fb_helper_debug_enter,
	.fb_debug_leave = drm_fb_helper_debug_leave,
	.fb_ioctl	= rockchip_fbdev_ioctl,
	.fb_mmap	= rockchip_fbdev_mmap,
	.fb_fillrect	= drm_fb_helper_cfb_fillrect,
	.fb_copyarea	= drm_fb_helper_cfb_copyarea,
	.fb_imageblit	= drm_fb_helper_cfb_imageblit,
};

static struct reserved_mem *rockchip_fbdev_get_reserved_mem(struct drm_device *dev)
{
	struct device_node *np;
	struct reserved_mem *rmem;

	np = of_parse_phandle(dev->dev->of_node, "memory-region", 0);
	if (!np)
		return NULL;

	rmem = of_reserved_mem_lookup(np);
	of_node_put(np);

	return rmem;
}

static int rockchip_drm_fbdev_create(struct drm_fb_helper *helper,
				     struct drm_fb_helper_surface_size *sizes)
{
	struct rockchip_drm_private *private = to_drm_private(helper);
	struct drm_mode_fb_cmd2 mode_cmd = { 0 };
	struct drm_device *dev = helper->dev;
	struct rockchip_gem_object *rk_obj;
	struct reserved_mem *rmem;
	struct drm_framebuffer *fb;
	unsigned int bytes_per_pixel;
	unsigned long offset;
	phys_addr_t fb_phys = 0;
	struct fb_info *fbi;
	size_t size;
	int ret;

	bytes_per_pixel = DIV_ROUND_UP(sizes->surface_bpp, 8);

	mode_cmd.width = sizes->surface_width;
	mode_cmd.height = sizes->surface_height;
	mode_cmd.pitches[0] = sizes->surface_width * bytes_per_pixel;
	mode_cmd.pixel_format = drm_mode_legacy_fb_format(sizes->surface_bpp,
		sizes->surface_depth);

	size = mode_cmd.pitches[0] * mode_cmd.height;

	rmem = rockchip_fbdev_get_reserved_mem(dev);
	if (rmem && rmem->size >= size) {
		rk_obj = rockchip_gem_create_reserved_object(dev, rmem->base,
							     rmem->size, true);
		if (!IS_ERR(rk_obj)) {
			fb_phys = rmem->base;
			DRM_DEV_INFO(dev->dev, "framebugger sg_size=%zu size=%zu\n",
				     (size_t)rmem->size, size);
		}
	} else {
		rk_obj = ERR_PTR(-ENOMEM);
	}

	if (IS_ERR(rk_obj))
		rk_obj = rockchip_gem_create_object(dev, size, true);
	if (IS_ERR(rk_obj))
		return -ENOMEM;

	private->fbdev_bo = &rk_obj->base;

	fbi = drm_fb_helper_alloc_fbi(helper);
	if (IS_ERR(fbi)) {
		DRM_DEV_ERROR(dev->dev, "Failed to create framebuffer info.\n");
		ret = PTR_ERR(fbi);
		goto out;
	}

	helper->fb = rockchip_drm_framebuffer_init(dev, &mode_cmd,
						   private->fbdev_bo);
	if (IS_ERR(helper->fb)) {
		DRM_DEV_ERROR(dev->dev,
			      "Failed to allocate DRM framebuffer.\n");
		ret = PTR_ERR(helper->fb);
		goto out;
	}

	fbi->fbops = &rockchip_drm_fbdev_ops;

	fb = helper->fb;
	drm_fb_helper_fill_info(fbi, helper, sizes);

	offset = fbi->var.xoffset * bytes_per_pixel;
	offset += fbi->var.yoffset * fb->pitches[0];

	dev->mode_config.fb_base = fb_phys;
	fbi->screen_base = rk_obj->kvaddr + offset;
	fbi->screen_size = rk_obj->base.size;
	fbi->fix.smem_start = fb_phys;
	fbi->fix.smem_len = rk_obj->base.size;
	if (fb_phys)
		fbi->flags &= ~FBINFO_HIDE_SMEM_START;

	DRM_DEV_INFO(dev->dev,
		     "fbdev smem_start=0x%08lx smem_len=%u line_length=%u yres_virtual=%u flags=0x%x\n",
		     fbi->fix.smem_start, fbi->fix.smem_len,
		     fbi->fix.line_length, fbi->var.yres_virtual,
		     fbi->flags);

	DRM_DEBUG_KMS("FB [%dx%d]-%d kvaddr=%p offset=%ld size=%zu\n",
		      fb->width, fb->height, fb->format->depth,
		      rk_obj->kvaddr,
		      offset, size);

	return 0;

out:
	rockchip_gem_free_object(&rk_obj->base);
	return ret;
}

static const struct drm_fb_helper_funcs rockchip_drm_fb_helper_funcs = {
	.fb_probe = rockchip_drm_fbdev_create,
};

int rockchip_drm_fbdev_init(struct drm_device *dev)
{
	struct rockchip_drm_private *private = dev->dev_private;
	struct drm_fb_helper *helper;
	int ret;

	if (!dev->mode_config.num_crtc || !dev->mode_config.num_connector)
		return -EINVAL;

	helper = &private->fbdev_helper;

	drm_fb_helper_prepare(dev, helper, &rockchip_drm_fb_helper_funcs);

	ret = drm_fb_helper_init(dev, helper);
	if (ret < 0) {
		DRM_DEV_ERROR(dev->dev,
			      "Failed to initialize drm fb helper - %d.\n",
			      ret);
		return ret;
	}

	ret = drm_fb_helper_initial_config(helper, PREFERRED_BPP);
	if (ret < 0) {
		DRM_DEV_ERROR(dev->dev,
			      "Failed to set initial hw config - %d.\n",
			      ret);
		goto err_drm_fb_helper_fini;
	}

	if (helper->fbdev && helper->fbdev->fix.smem_start)
		helper->fbdev->flags &= ~FBINFO_HIDE_SMEM_START;

	if (helper->fbdev)
		DRM_DEV_INFO(dev->dev, "fbdev registered flags=0x%x\n",
			     helper->fbdev->flags);

	return 0;

err_drm_fb_helper_fini:
	drm_fb_helper_fini(helper);
	return ret;
}

void rockchip_drm_fbdev_fini(struct drm_device *dev)
{
	struct rockchip_drm_private *private = dev->dev_private;
	struct drm_fb_helper *helper;

	helper = &private->fbdev_helper;

	drm_fb_helper_unregister_fbi(helper);

	if (helper->fb)
		drm_framebuffer_put(helper->fb);

	drm_fb_helper_fini(helper);
}
