// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) Fuzhou Rockchip Electronics Co.Ltd
 * Author:Mark Yao <mark.yao@rock-chips.com>
 */

#include <drm/drm.h>
#include <drm/drm_fb_helper.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_probe_helper.h>
#include <linux/mm.h>
#include <linux/of_reserved_mem.h>
#include <uapi/linux/fb.h>

#include "rockchip_drm_drv.h"
#include "rockchip_drm_gem.h"
#include "rockchip_drm_fb.h"
#include "rockchip_drm_fbdev.h"

#define PREFERRED_BPP		32
#define to_drm_private(x) \
		container_of(x, struct rockchip_drm_private, fbdev_helper)

static int rockchip_fbdev_open(struct fb_info *info, int user)
{
	pr_info("rockchipdrmfb: open user=%d smem_start=0x%08lx smem_len=%u line_length=%u virt=%ux%u flags=0x%x\n",
		user, info->fix.smem_start, info->fix.smem_len,
		info->fix.line_length, info->var.xres_virtual,
		info->var.yres_virtual, info->flags);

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
	u64 requested_size;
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

out:
	pr_info("rockchipdrmfb: check_var %ux%u virt=%ux%u offs=%u,%u bpp=%u ret=%d\n",
		var->xres, var->yres, var->xres_virtual, var->yres_virtual,
		var->xoffset, var->yoffset, var->bits_per_pixel, ret);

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
	int ret;

	ret = drm_fb_helper_pan_display(var, info);
	pr_info("rockchipdrmfb: pan_display offs=%u,%u virt=%ux%u ret=%d\n",
		var->xoffset, var->yoffset, var->xres_virtual,
		var->yres_virtual, ret);

	return ret;
}

/* _IOR('F', 0x21, u64): Mali custom ioctl to query physical address of
 * the framebuffer. Mali r14p0 fbdev backend uses this to confirm that
 * smem_start is accessible and to retrieve the GPU-visible physical address.
 * Value: _IOR('F', 0x21, __u64) = 0x80084621
 */
#define ROCKCHIP_FBIOGET_PHYS	_IOR('F', 0x21, __u64)

static int rockchip_fbdev_ioctl(struct fb_info *info, unsigned int cmd,
				unsigned long arg)
{
	int ret;

	if (cmd == ROCKCHIP_FBIOGET_PHYS) {
		__u64 phys = (__u64)info->fix.smem_start;

		pr_info("rockchipdrmfb: FBIOGET_PHYS smem_start=0x%llx\n", phys);
		if (copy_to_user((__u64 __user *)arg, &phys, sizeof(phys)))
			return -EFAULT;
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
	struct rockchip_gem_object *rk_obj = to_rockchip_obj(private->fbdev_bo);

	pr_info("rockchipdrmfb: mmap smem_start=0x%08lx len=%u pgoff=%lu vm_start=0x%lx vm_end=0x%lx\n",
		info->fix.smem_start, info->fix.smem_len,
		vma->vm_pgoff, vma->vm_start, vma->vm_end);

	if (rk_obj->pages) {
		/*
		 * Reserved memory object: use vm_map_pages() so the
		 * resulting VMA is backed by real struct page entries
		 * WITHOUT VM_IO|VM_PFNMAP.
		 *
		 * vm_iomap_memory() / remap_pfn_range() would set
		 * VM_IO|VM_PFNMAP, causing Mali kbase's MEM_IMPORT
		 * sanity-check via get_user_pages() to return 0 pages
		 * (EFAULT on pfn VMA) → kbase_mem_from_user_buffer()
		 * returns NULL → MALI_ERROR_FUNCTION_FAILED → Mali
		 * cleanup closes an uninitialised (−1) fd → EBADF abort.
		 *
		 * vm_map_pages() inserts page-table entries for struct
		 * page * entries that get_user_pages() can follow.
		 */
		vma->vm_page_prot = pgprot_writecombine(
				vm_get_page_prot(vma->vm_flags));
		return vm_map_pages(vma, rk_obj->pages, rk_obj->num_pages);
	}

	/* Fallback for DMA-coherent (non-reserved) framebuffer */
	vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);
	if (info->fix.smem_start)
		return vm_iomap_memory(vma, info->fix.smem_start,
				       info->fix.smem_len);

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

	/* Clear the entire framebuffer (including all virtual buffer pages)
	 * to avoid showing uninitialized reserved memory as colored stripes.
	 */
	if (rk_obj->kvaddr) {
		memset(rk_obj->kvaddr, 0, rk_obj->base.size);
		DRM_DEV_INFO(dev->dev,
			     "fbdev memset kvaddr=%p size=%zu (framebuffer cleared)\n",
			     rk_obj->kvaddr, rk_obj->base.size);
	} else {
		DRM_DEV_INFO(dev->dev,
			     "fbdev kvaddr is NULL: framebuffer NOT cleared, stripes may appear\n");
	}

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
