/*
 *
 * Copyright (c) InMusic Brands Ltd.
 * Authors:
 *       John Keeping <john@metanate.com>
 *
 * This program is free software; you can redistribute  it and/or modify it
 * under  the terms of  the GNU General  Public License as published by the
 * Free Software Foundation;  either version 2 of the  License, or (at your
 * option) any later version.
 */

#ifndef _UAPI_ROCKCHIP_DRM_H
#define _UAPI_ROCKCHIP_DRM_H

#include <drm/drm.h>

struct drm_rockchip_fb_handle {
	__u32 handle;
};

/* Use the standard DRM_IOCTL_MODE_RMFB to release this handle. */
#define DRM_ROCKCHIP_GET_FB_HANDLE	0x00

#define DRM_IOCTL_ROCKCHIP_GET_FB_HANDLE	DRM_IOR(DRM_COMMAND_BASE + \
		DRM_ROCKCHIP_GET_FB_HANDLE, struct drm_rockchip_fb_handle)

#endif /* _UAPI_ROCKCHIP_DRM_H */
