#ifndef _UAPI__SOUND_USB_GADGET_H
#define _UAPI__SOUND_USB_GADGET_H

#define SNDRV_USB_GADGET_PLAYBACK_ENABLED	_BITUL(0)
#define SNDRV_USB_GADGET_CAPTURE_ENABLED	_BITUL(1)

#define SNDRV_USB_GADGET_IOCTL_ENABLED_LEGACY	_IOWR('H', 0x50, __u32)
#define SNDRV_USB_GADGET_IOCTL_ENABLED		SNDRV_USB_GADGET_IOCTL_ENABLED_LEGACY

struct sndrv_usb_gadget_play_rate {
	/* Read-only fields. */
	__u32 interval;
	__u32 framesize;

	/* Read/write fields. */
	__u32 pktsize;
	__u32 pktsize_residue;
};

#define SNDRV_USB_GADGET_IOCTL_G_PLAY_RATE	_IOR('H', 0x51, struct sndrv_usb_gadget_play_rate)
#define SNDRV_USB_GADGET_IOCTL_S_PLAY_RATE	_IOW('H', 0x52, struct sndrv_usb_gadget_play_rate)

#define SNDRV_USB_GADGET_IOCTL_ENABLED_SINGLE	_IOR('H', 0x55, __u32)

#endif /* _UAPI__SOUND_USB_GADGET_H */
