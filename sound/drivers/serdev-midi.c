// SPDX-License-Identifier: GPL-2.0+

#include <linux/module.h>
#include <linux/mod_devicetable.h>
#include <linux/property.h>
#include <linux/serdev.h>
#include <linux/slab.h>
#include <linux/wait.h>
#include <sound/core.h>
#include <sound/initval.h>
#include <sound/rawmidi.h>

#define SERDEV_MIDI_BUF_SIZE	128

struct serdev_midi {
	struct serdev_device *serdev;
	struct snd_card *card;
	struct snd_rawmidi *rawmidi;

	struct snd_rawmidi_substream *in;
	struct snd_rawmidi_substream *out;

	struct mutex in_lock;
	struct mutex out_lock;

	struct work_struct write_work;

	u8 *buffer;

	bool trigger_in;
	bool trigger_out;

	bool sending;
};

static void serdev_midi_write_work(struct work_struct *work)
{
	struct serdev_midi *midi;

	midi = container_of(work, struct serdev_midi, write_work);

	mutex_lock(&midi->out_lock);
	while (READ_ONCE(midi->trigger_out) && !READ_ONCE(midi->sending))
	{
		int count, len;

		count = snd_rawmidi_transmit_peek(midi->out, midi->buffer,
						  SERDEV_MIDI_BUF_SIZE);
		if (count <= 0)
			break;

		len = serdev_device_write_buf(midi->serdev, midi->buffer,
					      count);
		if (len > 0)
			snd_rawmidi_transmit_ack(midi->out, len);

		if (len < count) {
			WRITE_ONCE(midi->sending, true);
			break;
		}
	}
	mutex_unlock(&midi->out_lock);
}

static int serdev_midi_open_out(struct snd_rawmidi_substream *sub)
{
	struct serdev_midi *midi = sub->rmidi->private_data;

	mutex_lock(&midi->out_lock);
	midi->out = sub;
	mutex_unlock(&midi->out_lock);

	return 0;
}

static int serdev_midi_close_out(struct snd_rawmidi_substream *sub)
{
	struct serdev_midi *midi = sub->rmidi->private_data;

	mutex_lock(&midi->out_lock);
	midi->out = NULL;
	mutex_unlock(&midi->out_lock);

	return 0;
}

static void serdev_midi_trigger_out(struct snd_rawmidi_substream *sub, int up)
{
	struct serdev_midi *midi = sub->rmidi->private_data;

	WRITE_ONCE(midi->trigger_out, up);
	if (up)
		queue_work(system_highpri_wq, &midi->write_work);
}

static void serdev_midi_drain_out(struct snd_rawmidi_substream *sub)
{
	struct serdev_midi *midi = sub->rmidi->private_data;

	flush_work(&midi->write_work);
}

static int serdev_midi_open_in(struct snd_rawmidi_substream *sub)
{
	struct serdev_midi *midi = sub->rmidi->private_data;

	mutex_lock(&midi->in_lock);
	midi->in = sub;
	mutex_unlock(&midi->in_lock);

	return 0;
}

static int serdev_midi_close_in(struct snd_rawmidi_substream *sub)
{
	struct serdev_midi *midi = sub->rmidi->private_data;

	mutex_lock(&midi->in_lock);
	midi->in = NULL;
	mutex_unlock(&midi->in_lock);

	return 0;
}

static void serdev_midi_trigger_in(struct snd_rawmidi_substream *sub, int up)
{
	struct serdev_midi *midi = sub->rmidi->private_data;

	WRITE_ONCE(midi->trigger_in, up);
}

static size_t serdev_midi_receive_buf(struct serdev_device *serdev,
				      const u8 *data, size_t count)
{
	struct serdev_midi *midi = serdev_device_get_drvdata(serdev);
	/* Drop any data receive while input is disabled. */
	size_t ret = count;

	mutex_lock(&midi->in_lock);
	if (READ_ONCE(midi->trigger_in)) {
		int n = snd_rawmidi_receive(midi->in, data, count);

		if (n >= 0)
			ret = n;
	}
	mutex_unlock(&midi->in_lock);

	return ret;
}

static void serdev_midi_write_wakeup(struct serdev_device *serdev)
{
	struct serdev_midi *midi = serdev_device_get_drvdata(serdev);

	WRITE_ONCE(midi->sending, false);
	if (READ_ONCE(midi->trigger_out))
		queue_work(system_highpri_wq, &midi->write_work);
}

static const struct snd_rawmidi_ops serdev_midi_out_ops = {
	.open 		= serdev_midi_open_out,
	.close		= serdev_midi_close_out,
	.trigger	= serdev_midi_trigger_out,
	.drain		= serdev_midi_drain_out,
};

static const struct snd_rawmidi_ops serdev_midi_in_ops = {
	.open 		= serdev_midi_open_in,
	.close		= serdev_midi_close_in,
	.trigger	= serdev_midi_trigger_in,
};

static const struct serdev_device_ops serdev_midi_device_ops = {
	.receive_buf	= serdev_midi_receive_buf,
	.write_wakeup	= serdev_midi_write_wakeup,
};

static int serdev_midi_probe(struct serdev_device *serdev)
{
	struct device *dev = &serdev->dev;
	struct serdev_midi *midi;
	const char *label;
	u32 baud;
	int ret;

	if (device_property_read_u32(dev, "current-speed", &baud)) {
		dev_err(dev,
			"'current-speed' is not specified in device node\n");
		return -EINVAL;
	}

	if (device_property_read_string(dev, "label", &label)) {
		dev_err(dev, "'label' is not specified in device node\n");
		return -EINVAL;
	}

	midi = devm_kzalloc(dev, sizeof(*midi), GFP_KERNEL);
	if (!midi)
		return -ENOMEM;

	midi->buffer = devm_kmalloc(dev, SERDEV_MIDI_BUF_SIZE, GFP_KERNEL);
	if (!midi->buffer)
		return -ENOMEM;

	midi->serdev = serdev;
	serdev_device_set_drvdata(serdev, midi);

	mutex_init(&midi->in_lock);
	mutex_init(&midi->out_lock);

	INIT_WORK(&midi->write_work, serdev_midi_write_work);

	ret = snd_card_new(dev, SNDRV_DEFAULT_IDX1, SNDRV_DEFAULT_STR1,
			   THIS_MODULE, 0, &midi->card);
	if (ret < 0)
		return ret;

	strscpy(midi->card->driver, "MIDI UART", sizeof(midi->card->driver));
	strscpy(midi->card->shortname, label, sizeof(midi->card->longname));
	strscpy(midi->card->longname, label, sizeof(midi->card->longname));

	ret = snd_rawmidi_new(midi->card, "MIDI UART", 0, 1, 1,
			      &midi->rawmidi);
	if (ret < 0)
		goto err_free_card;

	midi->rawmidi->private_data = midi;
	strscpy(midi->rawmidi->name, label, sizeof(midi->rawmidi->name));
	midi->rawmidi->info_flags = SNDRV_RAWMIDI_INFO_OUTPUT |
				    SNDRV_RAWMIDI_INFO_INPUT |
				    SNDRV_RAWMIDI_INFO_DUPLEX;
	snd_rawmidi_set_ops(midi->rawmidi, SNDRV_RAWMIDI_STREAM_OUTPUT,
			    &serdev_midi_out_ops);
	snd_rawmidi_set_ops(midi->rawmidi, SNDRV_RAWMIDI_STREAM_INPUT,
			    &serdev_midi_in_ops);

	ret = serdev_device_open(serdev);
	if (ret)
		goto err_free_card;

	serdev_device_set_baudrate(serdev, baud);
	serdev_device_set_flow_control(serdev, false);

	ret = serdev_device_set_parity(serdev, SERDEV_PARITY_NONE);
	if (ret) {
		dev_err(dev, "Failed to set parity\n");
		return ret;
	}

	serdev_device_set_client_ops(serdev, &serdev_midi_device_ops);
	ret = snd_card_register(midi->card);
	if (ret < 0)
		goto err_close_serdev;

	return 0;

err_close_serdev:
	serdev_device_close(serdev);
err_free_card:
	snd_card_free(midi->card);
	return ret;
}

static void serdev_midi_remove(struct serdev_device *serdev)
{
	struct serdev_midi *midi = serdev_device_get_drvdata(serdev);

	snd_card_free(midi->card);
	cancel_work_sync(&midi->write_work);
	serdev_device_close(midi->serdev);
}

static const struct of_device_id serdev_midi_dt_ids[] = {
	{ .compatible = "serial-midi", },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, serdev_midi_dt_ids);

static struct serdev_device_driver serdev_midi_drv = {
	.probe			= serdev_midi_probe,
	.remove			= serdev_midi_remove,
	.driver = {
		.name		= "serdev-midi",
		.of_match_table	= serdev_midi_dt_ids,
	},
};
module_serdev_device_driver(serdev_midi_drv);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("Serial bus MIDI driver");
