/* SPDX-License-Identifier: GPL-2.0 */

#ifndef __ASM_IMAGE_H
#define __ASM_IMAGE_H

#ifdef CONFIG_CPU_ENDIAN_BE8
#define ZIMAGE_MAGIC(x) ((((x) >> 24) & 0x000000ff) | \
			 (((x) >>  8) & 0x0000ff00) |  \
			 (((x) <<  8) & 0x00ff0000) |  \
			 (((x) << 24) & 0xff000000))
#define UIMAGE_MAGIC(x) (x)
#else
#define ZIMAGE_MAGIC(x) (x)
#define UIMAGE_MAGIC(x) ((((x) >> 24) & 0x000000ff) | \
			 (((x) >>  8) & 0x0000ff00) |  \
			 (((x) <<  8) & 0x00ff0000) |  \
			 (((x) << 24) & 0xff000000))
#endif

#define ARM_ZIMAGE_MAGIC1 ZIMAGE_MAGIC(0x016f2818)
#define ARM_ZIMAGE_MAGIC2 (0x45454545)
#define ARM_ZIMAGE_MAGIC3 ZIMAGE_MAGIC(0x5a534c4b)
#define ARM_ZIMAGE_MAGIC4 ZIMAGE_MAGIC(0x5a534344)

#define ARM_UIMAGE_MAGIC UIMAGE_MAGIC(0x27051956)
#define ARM_UIMAGE_NAME_LEN		32
#define ARM_UIMAGE_TYPE_KERNEL		2
#define ARM_UIMAGE_TYPE_KERNEL_NOLOAD	14
#define ARM_UIMAGE_ARCH_ARM		2

#ifndef __ASSEMBLY__

#include <linux/types.h>
#include <asm/setup.h>

/* ARM zImage header format */
struct arm_zimage_header {
	__le32 code[9];
	__le32 magic;
	__le32 start;
	__le32 end;
	__le32 endian;
	__le32 magic2;
	__le32 extension_tag_offset;
};

struct arm_uimage_header {
	__be32 magic;
	__be32 hdr_crc;
	__be32 time;
	__be32 size;
	__be32 load;
	__be32 entry;
	__be32 crc;
	__u8   os;
	__u8   arch;
	__u8   type;
	__u8   comp;
	__u8   name[ARM_UIMAGE_NAME_LEN];
};

struct arm_zimage_tag {
	struct tag_header hdr;
	union {
#define ZIMAGE_TAG_KRNL_SIZE ARM_ZIMAGE_MAGIC3
		struct zimage_krnl_size {
			__le32 size_ptr;
			__le32 bss_size;
			__le32 text_offset;
			__le32 malloc_size;
		} krnl_size;
#define ZIMAGE_TAG_ZIMAGE_MEM ARM_ZIMAGE_MAGIC4
		__le32 zimage_mem;
	} u;
};

#endif /* __ASSEMBLY__ */

#endif /* __ASM_IMAGE_H */
