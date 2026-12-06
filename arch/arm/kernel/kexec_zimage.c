// SPDX-License-Identifier: GPL-2.0
/*
 * Kexec zImage loader
 *
 * Copyright (C) 2020 Samsung Electronics
 * Authors:
 *     Łukasz Stelmach <l.stelmach@samsung.com>
 *
 * Based on earlier works for kexec-tools by
 *     Russell King <rmk+kernel@armlinux.org.uk>
 *
 */

#define pr_fmt(fmt)	"kexec_file(zImage): " fmt

#include <asm/image.h>
#include <linux/err.h>
#include <linux/kexec.h>
#include <linux/memblock.h>
#include <linux/unaligned.h>

#define byte_size(t)    ((t)->hdr.size << 2)

/*
 * This function and several pieces below have been taken from
 * kexec-tools/kexec/arch/arm/kexec-zImage-arm.c
 */
static const void *find_extension_tag(const char *buf,
						       unsigned long len,
						       uint32_t tag_id)
{
	const struct arm_zimage_header *h = (const struct arm_zimage_header *)buf;
	const struct arm_zimage_tag *tag;
	uint32_t offset, size;
	uint32_t max = len - sizeof(struct tag_header);

	if (len < sizeof(*h) ||
	    h->magic != ARM_ZIMAGE_MAGIC1 ||
	    h->magic2 != ARM_ZIMAGE_MAGIC2)
		return NULL;

	for (offset = h->extension_tag_offset;
	     (tag = (void *)(buf + offset)) != NULL &&
		     offset < max &&
		     (size = le32_to_cpu(byte_size(tag))) != 0 &&
		     offset + size < len;
	     offset += size) {
		pr_debug("  offset 0x%08x tag 0x%08x size %u\n",
			  offset, le32_to_cpu(tag->hdr.tag), size);
		if (tag->hdr.tag == tag_id)
			return tag;
	}

	return NULL;
}

static int zimage_probe(const char *kernel_buf, unsigned long kernel_len)
{
	const struct arm_zimage_header *h =
		(struct arm_zimage_header *)(kernel_buf);

	if (!h || (kernel_len < sizeof(*h)))
		return -EINVAL;

	if ((h->magic != ARM_ZIMAGE_MAGIC1) ||
	    (h->magic2 != ARM_ZIMAGE_MAGIC2))
		return -EINVAL;

	return 0;
}


#if defined(DEBUG)
#define debug_offsets() ({			\
	pr_debug("Image offsets:\n");		\
	pr_debug("  kernel 0x%08lx 0x%08lx\n", kernel_offset, kernel_len); \
	pr_debug("  zimage 0x%08lx 0x%08lx\n", zimage_offset, zimage_len); \
	pr_debug("  initrd 0x%08lx 0x%08lx\n", initrd_offset, initrd_len); \
})
#else
#define debug_offsets()
#endif

static void *zimage_load(struct kimage *image,
				char *zimage, unsigned long zimage_len,
				char *initrd, unsigned long initrd_len,
				char *cmdline, unsigned long cmdline_len)
{
	struct arm_zimage_header *h;
	struct kexec_buf kbuf;
	struct kexec_segment *zimage_segment;
	const struct arm_zimage_tag *tag;
	int ret = -EINVAL;

	unsigned long zimage_mem = 0x20000; /* malloc 64kB + stack 4 kB + some bss */
	unsigned long kernel_len = zimage_len * 5; /* 5:1 compression */
	unsigned long kernel_offset = memblock_start_of_DRAM();
	unsigned long zimage_offset = kernel_offset +
		ALIGN(kernel_len, PAGE_SIZE);
	unsigned long initrd_offset = zimage_offset +
		ALIGN(zimage_len + zimage_mem, PAGE_SIZE);

	if (image->type == KEXEC_TYPE_CRASH) {
		kernel_offset += crashk_res.start;
		zimage_offset += crashk_res.start;
		initrd_offset += crashk_res.start;
	}
	debug_offsets();

	h = (struct arm_zimage_header *)zimage;

	tag = find_extension_tag(zimage, zimage_len, ZIMAGE_TAG_KRNL_SIZE);
	if (tag) {
		uint32_t *p = (void *)zimage +
			le32_to_cpu(tag->u.krnl_size.size_ptr);
		uint32_t edata_size = le32_to_cpu(get_unaligned(p));
		uint32_t bss_size = le32_to_cpu(tag->u.krnl_size.bss_size);
		uint32_t text_offset = le32_to_cpu(tag->u.krnl_size.text_offset);

		kernel_offset += ALIGN(text_offset, PAGE_SIZE);
		kernel_len = edata_size + bss_size;

		pr_debug("Decompressed kernel sizes:\n");
		pr_debug(" text+data 0x%08lx bss 0x%08lx total 0x%08lx\n",
			 (unsigned long)edata_size,
			 (unsigned long)bss_size,
			 (unsigned long)kernel_len);

		zimage_offset = kernel_offset + ALIGN(edata_size, PAGE_SIZE);
		initrd_offset = zimage_offset +
			max(ALIGN(zimage_len + 0x20000, PAGE_SIZE),
			    ALIGN((unsigned long)bss_size, PAGE_SIZE));
		debug_offsets();
	}

	tag = find_extension_tag(zimage, zimage_len,
				 ZIMAGE_TAG_ZIMAGE_MEM);
	if (tag) {
		uint32_t zimage_mem = le32_to_cpu(tag->u.zimage_mem);

		pr_debug("Decompressor requires %d bytes of memory\n", zimage_mem);

		initrd_offset = max(ALIGN(zimage_offset + zimage_len + zimage_mem, PAGE_SIZE),
				    ALIGN(kernel_offset + kernel_len, PAGE_SIZE));
		debug_offsets();
	}

	/*
	 * zImage MUST be loaded into the first 128 MiB of physical
	 * memory for proper memory detection. Should the uncompressed
	 * kernel be larger than 128 MiB, zImage relocation becomes
	 * unavoidable and it is best to rely on the relocation code.
	 */
	if (((zimage_offset - kernel_offset) + PAGE_SIZE + 0x8000) >= SZ_128M) {
		pr_debug("The kernel is too big (%ld MiB) to avoid "
			 "zImage relocation. Loading zimage at 0x%08lx\n",
			 ((zimage_offset - kernel_offset) >> 20),
			 kernel_offset);
		zimage_offset = kernel_offset;
	}

	kbuf.image = image;
	kbuf.top_down = false;

	kbuf.buf_min = zimage_offset;
	kbuf.buf_max = ULONG_MAX;
	kbuf.buffer = zimage;
	kbuf.bufsz = zimage_len;
	kbuf.buf_align = PAGE_SIZE;

	kbuf.mem = KEXEC_BUF_MEM_UNKNOWN;
	kbuf.memsz = zimage_len;

	ret = kexec_add_buffer(&kbuf);
	if (ret)
		return ERR_PTR(ret);

	pr_debug("Loaded zImage at 0x%lx bufsz=0x%lx memsz=0x%lx\n",
		 kbuf.mem, kbuf.bufsz, kbuf.memsz);

	initrd_offset += kbuf.mem - zimage_offset;
	debug_offsets();

	zimage_segment = &image->segment[image->nr_segments - 1];
	image->start = zimage_segment->mem;

	ret = load_other_segments(image,
				  zimage_segment->mem, zimage_segment->memsz,
				  initrd, initrd_len, initrd_offset,
				  cmdline);
	return ERR_PTR(ret);
}

const struct kexec_file_ops kexec_zimage_ops = {
	.probe = zimage_probe,
	.load = zimage_load,
};
