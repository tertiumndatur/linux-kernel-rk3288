// SPDX-License-Identifier: GPL-2.0
/*
 * Kexec uImage loader
 *
 * Copyright (C) 2020 Samsung Electronics
 * Author: Łukasz Stelmach <l.stelmach@samsung.com>
 */

#define pr_fmt(fmt)	"kexec_file(uImage): " fmt

#include <asm/image.h>
#include <linux/crc32.h>
#include <linux/err.h>
#include <linux/kexec.h>

#define crc32_ones(crc, buf, len) \
	(crc32(crc ^ 0xffffffff, buf, len) ^ 0xffffffff)

static int uimage_probe(const char *uimage_buf, unsigned long uimage_len)
{
	const struct arm_uimage_header *h =
		(struct arm_uimage_header *) uimage_buf;
	struct arm_uimage_header uhdr;
	unsigned long zoff = sizeof(struct arm_uimage_header);
	uint32_t crc;

	if (h->magic != ARM_UIMAGE_MAGIC)
		return -EINVAL;

	if (h->type != ARM_UIMAGE_TYPE_KERNEL &&
	    h->type != ARM_UIMAGE_TYPE_KERNEL_NOLOAD){
		pr_debug("Invalid image type: %d\n", h->type);
		return -EINVAL;
	}

	if (h->arch != ARM_UIMAGE_ARCH_ARM) {
		pr_debug("Invalidy image arch: %d\n", h->arch);
		return -EINVAL;
	}

	memcpy((char *)&uhdr, h, sizeof(uhdr));
	crc = be32_to_cpu(uhdr.hdr_crc);
	uhdr.hdr_crc = 0;

	if (crc32_ones(0, (char *)&uhdr, sizeof(uhdr)) != crc) {
		pr_debug("Corrupt header, CRC do not match\n");
		return -EINVAL;
	}

	crc = be32_to_cpu(uhdr.crc);
	if (crc32_ones(0, uimage_buf + zoff, uimage_len - zoff) != crc) {
		pr_debug("Corrupt zImage, CRC do not match\n");
		return -EINVAL;
	}

	return kexec_zimage_ops.probe(uimage_buf + zoff,
				      uimage_len - zoff);
}

static void *uimage_load(struct kimage *image,
				char *uimage, unsigned long uimage_len,
				char *initrd, unsigned long initrd_len,
				char *cmdline, unsigned long cmdline_len)
{
	const struct arm_uimage_header *h =
		(struct arm_uimage_header *) uimage;
	unsigned long zimage_offset = sizeof(struct arm_uimage_header);

	pr_debug("Loading uImage");
	return kexec_zimage_ops.load(image,
				     uimage + zimage_offset,
				     uimage_len - zimage_offset,
				     initrd, initrd_len,
				     cmdline, cmdline_len);
}

const struct kexec_file_ops kexec_uimage_ops = {
	.probe = uimage_probe,
	.load = uimage_load,
};
