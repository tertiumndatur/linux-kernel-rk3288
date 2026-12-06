#include <linux/module.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/delay.h>
#include <linux/workqueue.h>

#define MAX_TOUCHES		10
#define DEFAULT_POLL_PERIOD	20

#define QUIRK_ROTATE_90		BIT(0)

/* Touchscreen commands */
#define REG_TOUCH_NUMBER	0x10
#define REG_TOUCH_INFO		0x11
#define REG_PANEL_INFO		0x20
#define REG_FIRMWARE_VERSION	0x40
#define REG_PROTOCOL_VERSION	0x42
#define REG_MCU_KERNEL_VERSION	0x61
#define REG_MODE		0xc0

#define MODE_APP		0x5a

struct touchinfo {
	u8 status;
	u8 x_high;
	u8 x_low;
	u8 y_high;
	u8 y_low;
} __packed;

struct panel_info {
	u8 x_low;
	u8 x_high;
	u8 y_low;
	u8 y_high;
	u8 xchannel_num;
	u8 ychannel_num;
	u8 max_point;
	u8 touch_key_channel_num;
	u8 touch_key_low;
	u8 touch_key_high;
} __packed;

struct firmware_version {
	u8 id;
	u8 major;
	u8 minor;
	u8 patch;
} __packed;

struct protocol_version {
	u8 major;
	u8 minor;
} __packed;

struct ili2116 {
	struct i2c_client *client;
	struct input_dev *input;
	struct work_struct work;

	struct gpio_desc *reset_gpio;

	struct mutex fw_mutex;

	struct firmware_version firmware;
	unsigned long quirks;

	int xmax;
	int ymax;
};

struct ili2116_firmware {
	const struct firmware *fw;

	const u8 *data;
	u32 start_address;
	u32 end_address;
	u32 checksum;
};

static int ili2116_read_reg(struct i2c_client *client, u8 reg, void *buf,
			    size_t len)
{
	struct i2c_msg msg[2] = {
		{
			.addr	= client->addr,
			.flags	= 0,
			.len	= 1,
			.buf	= &reg,
		},
		{
			.addr	= client->addr,
			.flags	= I2C_M_RD,
			.len	= len,
			.buf	= buf,
		}
	};

	if (i2c_transfer(client->adapter, msg, 2) != 2) {
		dev_err(&client->dev, "i2c transfer failed\n");
		return -EIO;
	}

	return 0;
}

static int ili2116_send_cmd(struct i2c_client *client, const void *buf,
			    size_t len)
{
	struct i2c_msg msg = {
		.addr	= client->addr,
		.flags	= 0,
		.len	= len,
		/* Cast away const, this is safe for write transactions. */
		.buf	= (void *) buf,
	};

	if (i2c_transfer(client->adapter, &msg, 1) != 1)
		return -EIO;

	return 0;
}

static void ili2116_report_events(struct ili2116 *priv,
				  const struct touchinfo *touches,
				  int num_touches)
{
	struct input_dev *input = priv->input;
	bool rotate90 = !!(priv->quirks & QUIRK_ROTATE_90);
	int i;
	bool touch;
	unsigned int x, y;

	for (i = 0; i < num_touches; i++) {
		input_mt_slot(input, (touches[i].status & 0x7f) - 1);

		touch = !!(touches[i].status & 0x80);
		input_mt_report_slot_state(input, MT_TOOL_FINGER, touch);
		if (touch) {
			x = touches[i].x_low | (touches[i].x_high << 8);
			y = touches[i].y_low | (touches[i].y_high << 8);

			if (rotate90) {
				unsigned int new_x = priv->ymax - y - 1;

				y = x;
				x = new_x;
			}

			input_report_abs(input, ABS_MT_POSITION_X, x);
			input_report_abs(input, ABS_MT_POSITION_Y, y);
		}
	}

	input_mt_report_pointer_emulation(input, false);
	input_sync(input);
}

static void ili2116_work(struct work_struct *work)
{
	struct ili2116 *priv = container_of(work, struct ili2116, work);
	struct i2c_client *client = priv->client;
	struct touchinfo touches[MAX_TOUCHES];
	u8 num_touches;
	int i, err;

	err = ili2116_read_reg(client, REG_TOUCH_NUMBER, &num_touches, 1);
	if (err) {
		dev_err(&client->dev,
			"Unable to get touch number, err = %d\n", err);
		return;
	}

	if (num_touches == 0xdb || num_touches == 0xdc) {
		u8 buf[32];

		err = ili2116_read_reg(client, REG_TOUCH_INFO,
				       buf, sizeof(buf));
		if (err) {
			dev_err(&client->dev,
				"Unable to read touch debug, err=%d\n", err);
			return;
		}

		print_hex_dump_bytes(num_touches == 0xdb ?
					"ILITEK_DEBUG (text): " :
					"ILITEK_DEBUG (bin): ",
				     DUMP_PREFIX_OFFSET,
				     &buf[1], buf[0]);
		return;
	}

	if (num_touches > MAX_TOUCHES) {
		dev_err(&client->dev,
			"Invalid touch number: %d\n", num_touches);
		return;
	}

	for (i = 0; i < num_touches; i++) {
		err = ili2116_read_reg(client, REG_TOUCH_INFO,
				       &touches[i], sizeof(touches[0]));
		if (err) {
			dev_err(&client->dev,
				"Unable to get touch info, err = %d\n", err);
			return;
		}

		print_hex_dump_debug("ILI2116 touch: ", DUMP_PREFIX_OFFSET, 16, 1, &touches[i], sizeof(touches[0]), false);
	}

	ili2116_report_events(priv, touches, num_touches);
}

static irqreturn_t ili2116_irq(int irq, void *irq_data)
{
	struct ili2116 *priv = irq_data;

	schedule_work(&priv->work);
	return IRQ_HANDLED;
}

static int ili2116_reset_and_read_panel_data(struct ili2116 *priv,
					     int *xmax, int *ymax)
{
	struct i2c_client *client = priv->client;
	struct device *dev = &client->dev;
	struct protocol_version protocol;
	struct panel_info panel;
	unsigned char mcu_version[5];
	unsigned char mode;
	int error;

	gpiod_set_value_cansleep(priv->reset_gpio, 1);
	usleep_range(50, 200);
	gpiod_set_value_cansleep(priv->reset_gpio, 0);
	msleep(100);

	error = ili2116_read_reg(client, REG_PROTOCOL_VERSION,
				 &protocol, sizeof(protocol));
	if (error) {
		dev_err(dev, "Failed to get protocol version: %d\n", error);
		return error;
	}

	dev_info(dev, "protocol version %02x.%02x\n",
		 protocol.major, protocol.minor);

	/* Get firmware version */
	error = ili2116_read_reg(client, REG_FIRMWARE_VERSION,
				 &priv->firmware, sizeof(priv->firmware));
	if (error) {
		dev_err(dev, "Failed to get firmware version, err: %d\n",
			error);
		return error;
	}

	dev_info(dev, "ILI2116 firmware version %d.%d.%d.%d\n",
		 priv->firmware.id, priv->firmware.major,
		 priv->firmware.minor, priv->firmware.patch);

	/* Check mode */
	error = ili2116_read_reg(client, REG_MODE, &mode, sizeof(mode));
	if (error) {
		dev_err(dev, "Failed to get mode, err: %d\n", error);
		return error;
	}

	if (mode != MODE_APP)
		dev_warn(dev, "Touchscreen mode looks wrong: got 0x%02x\n",
			 mode);

	/* Check MCU kernel version */
	error = ili2116_read_reg(client, REG_MCU_KERNEL_VERSION,
				 mcu_version, sizeof(mcu_version));
	if (error) {
		dev_err(dev, "Failed to get MCU version, err: %d\n", error);
		return error;
	}

	dev_info(dev, "ILI2116 MCU kernel version %d.%d.%d.%d.%d\n",
		 mcu_version[0], mcu_version[1], mcu_version[2],
		 mcu_version[3], mcu_version[4]);

	/* get panel info */
	error = ili2116_read_reg(client, REG_PANEL_INFO, &panel, sizeof(panel));
	if (error) {
		dev_err(dev, "Failed to get panel information, err: %d\n",
			error);
		return error;
	}

	*xmax = panel.x_low | (panel.x_high << 8);
	*ymax = panel.y_low | (panel.y_high << 8);

	print_hex_dump_debug("ILI2116 panel: ", DUMP_PREFIX_OFFSET, 16, 1,
			     &panel, sizeof(panel), false);
	return 0;
}

static int ili2116_request_firmware(struct i2c_client *client,
				    uint16_t chip_id,
				    struct ili2116_firmware *fw)
{
	static const char ILIFW_MAGIC[] = { 'I', 'L', 'I', 'F' };

	struct {
		__le32 magic;
		__le16 header_size;
		__le16 device_type;
		/* The fields below are all 24-bit, zero extended to 32-bit. */
		__le32 start_address;
		__le32 end_address;
		__le32 checksum;
	} ilifw_header;

	u32 i, checksum = 0;
	u16 header_size;
	char filename[32];
	int err;

	scnprintf(filename, sizeof(filename), "ilitek/ili%04x.fw", chip_id);
	err = request_firmware(&fw->fw, filename, &client->dev);
	if (err) {
		dev_err(&client->dev, "unable to load firmware %s: %d\n",
			filename, err);
		return err;
	}

	if (fw->fw->size < sizeof(ilifw_header)) {
		dev_err(&client->dev, "invalid firmware %s: too small\n",
			filename);
		return -EINVAL;
	}

	memcpy(&ilifw_header, fw->fw->data, sizeof(ilifw_header));
	if (memcmp(&ilifw_header.magic, ILIFW_MAGIC, sizeof(ILIFW_MAGIC))) {
		dev_err(&client->dev, "invalid firmware %s: bad magic\n",
			filename);
		return -EINVAL;
	}

	header_size = le16_to_cpu(ilifw_header.header_size);
	if (header_size < sizeof(ilifw_header)) {
		dev_err(&client->dev, "invalid firmware %s: short header\n",
			filename);
		return -EINVAL;
	}

	if (le16_to_cpu(ilifw_header.device_type) != chip_id) {
		dev_err(&client->dev,
			"invalid firmware %s: wrong device (got %04x, need %04x)\n",
			filename, le16_to_cpu(ilifw_header.device_type), chip_id);
		return -EINVAL;
	}

	fw->data = fw->fw->data + header_size;
	fw->start_address = le32_to_cpu(ilifw_header.start_address);
	fw->end_address = le32_to_cpu(ilifw_header.end_address);
	fw->checksum = le32_to_cpu(ilifw_header.checksum);

	if (fw->fw->size <
	    ((fw->end_address - fw->start_address) + header_size)) {
		dev_err(&client->dev, "invalid firmware %s: too small\n",
			filename);
		return -EINVAL;
	}

	for (i = fw->start_address; i < fw->end_address; i++)
		checksum += fw->data[i];

	if (fw->checksum != (checksum & 0xffffff)) {
		dev_err(&client->dev, "invalid firmware %s: bad checksum\n",
			filename);
		return -EINVAL;
	}

	return 0;
}

static int ili2116_ice_out(struct i2c_client *client, uint32_t address,
			   uint32_t data, unsigned int size)
{
	unsigned char buf[64];
	unsigned int i;

	buf[0] = 0x25;
	buf[1] = (address >> 0) & 0xff;
	buf[2] = (address >> 8) & 0xff;
	buf[3] = (address >> 16) & 0xff;
	for (i = 0; i < size; i++)
		buf[4 + i] = (data >> (8 * i)) & 0xff;

	return ili2116_send_cmd(client, buf, 4 + i);
}

static int ili2116_ice_in(struct i2c_client *client, uint32_t address,
			  uint32_t *result)
{
	unsigned char out[] = {
		0x25,
		(address >> 0) & 0xff,
		(address >> 8) & 0xff,
		(address >> 16) & 0xff,
	};
	unsigned char in[4];
	struct i2c_msg msg[2] = {
		{
			.addr	= client->addr,
			.flags	= 0,
			.len	= sizeof(out),
			.buf	= out,
		},
		{
			.addr	= client->addr,
			.flags	= I2C_M_RD,
			.len	= sizeof(in),
			.buf	= in,
		}
	};

	if (i2c_transfer(client->adapter, msg, 2) != 2)
		return -EIO;

	*result = (in[0] << 0) | (in[1] << 8) | (in[2] << 16) | (in[3] << 24);
	return 0;
}

#define ILI2116_INVALID_MODEL	0
static const struct {
	uint8_t id;
	uint16_t model;
} ili2116_chip_model_mappings[] = {
	{ 0x01, 0x2115 },
	{ 0x02, 0x2115 },
	{ 0x03, 0x2115 },
	{ 0x04, 0x2115 },
	{ 0x11, 0x2115 },
	{ 0x12, 0x2115 },
	{ 0x13, 0x2115 },
	{ 0x14, 0x2115 },

	{ 0x81, 0x2116 },
	{ 0x82, 0x2116 },
	{ 0x83, 0x2116 },
	{ 0x84, 0x2116 },
	{ 0x91, 0x2116 },
	{ 0x92, 0x2116 },
	{ 0x93, 0x2116 },
	{ 0x94, 0x2116 },
};

static inline uint16_t ili2116_model_from_ice_id(struct i2c_client *client,
						 uint32_t id)
{
	size_t i;

	for (i = 0; i < ARRAY_SIZE(ili2116_chip_model_mappings); i++)
		if (ili2116_chip_model_mappings[i].id == (id & 0xff))
			return ili2116_chip_model_mappings[i].model;

	dev_err(&client->dev, "unrecognised chip model in ICE mode: 0x%x\n",
		id);
	return ILI2116_INVALID_MODEL;
}

static int ili2116_wait_mtp(struct i2c_client *client)
{
	uint32_t data;
	size_t i;
	int err;

	for (i = 0; i < 500; i++) {
		err = ili2116_ice_in(client, 0x04102c, &data);
		if (err)
			return err;

		if (!(data & BIT(8)))
			return 0;
		msleep(1);
	}

	dev_err(&client->dev, "MTP failed to clear\n");
	return -EIO;
}

static int ili2116_set_standby_key(struct i2c_client *client, uint16_t model)
{
	return ili2116_ice_out(client, 0x040010, model, 2);
}

static int ili2116_clear_standby_key(struct i2c_client *client)
{
	return ili2116_ice_out(client, 0x040010, 0, 2);
}

static int ili2116_set_program_key(struct i2c_client *client)
{
	return ili2116_ice_out(client, 0x041014, 0x7eae, 2);
}

static int ili2116_clear_program_key(struct i2c_client *client)
{
	return ili2116_ice_out(client, 0x041014, 0, 2);
}

static int ili2116_set_standby(struct i2c_client *client)
{
	int err;

	err = ili2116_ice_out(client, 0x040024, 1, 1);
	if (err)
		return err;
	err = ili2116_wait_mtp(client);
	if (err)
		return err;

	return 0;
}

static int ili2116_set_48mhz(struct i2c_client *client, uint16_t model)
{
	uint32_t data;
	int err;

	/* Set oscillator key. */
	err = ili2116_ice_out(client, 0x042000, 0x27, 1);
	if (err)
		return err;

	err = ili2116_set_standby_key(client, model);
	if (err)
		return err;

	/* Disable oscillator divider. */
	err = ili2116_ice_in(client, 0x042008, &data);
	if (err)
		return err;
	err = ili2116_ice_out(client, 0x042008, data | 0x04000000, 4);
	if (err)
		return err;

	/* Enable standby */
	err = ili2116_ice_out(client, 0x040024, 1, 1);
	if (err)
		return err;

	/* Clear oscillator key. */
	err = ili2116_ice_out(client, 0x042000, 0, 1);
	if (err)
		return err;

	err = ili2116_clear_standby_key(client);
	if (err)
		return err;

	return 0;
}

static int ili2116_setup_ice_timing(struct i2c_client *client)
{
	int err;

	/* Program time = 400us. */
	err = ili2116_ice_out(client, 0x041004, 0x9f000960, 4);
	if (err)
		return err;

	/* Erase time = 50ms. */
	err = ili2116_ice_out(client, 0x041008, 0x24, 1);
	if (err)
		return err;

	return 0;
}

static int ili2116_set_preprogram(struct i2c_client *client, uint16_t model)
{
	int err;

	err = ili2116_set_program_key(client);
	if (err)
		return err;
	err = ili2116_set_standby_key(client, model);
	if (err)
		return err;

	err = ili2116_ice_out(client, 0x041018, 0x7f00, 4);
	if (err)
		return err;
	err = ili2116_ice_out(client, 0x04101c, 0xffffffffU, 4);
	if (err)
		return err;

	err = ili2116_ice_out(client, 0x041032, 0xb6, 1);
	if (err)
		return err;

	err = ili2116_set_standby(client);
	if (err)
		return err;
	err = ili2116_clear_program_key(client);
	if (err)
		return err;

	return 0;
}

static int ili2116_set_chip_erase(struct i2c_client *client, uint16_t model)
{
	const uint16_t lock_page = 0x7fff;
	uint32_t data;
	int count;
	int err;

	for (count = 0; count < 3; count++) {
		err = ili2116_ice_out(client, 0x041024, lock_page, 2);
		if (err)
			return err;

		err = ili2116_ice_in(client, 0x041024, &data);
		if (err)
			return err;

		if ((data | 0xff) == lock_page)
			break;
	}
	if (count == 3) {
		dev_err(&client->dev, "failed to set chip erase lock page");
		return -EIO;
	}

	err = ili2116_ice_out(client, 0x041010, 0xceae, 4);
	if (err)
		return err;

	err = ili2116_set_standby_key(client, model);
	if (err)
		return err;

	/* Enable chip erase. */
	err = ili2116_ice_out(client, 0x041030, 0x7e, 1);
	if (err)
		return err;
	err = ili2116_set_standby(client);
	if (err)
		return err;

	/* Clear lock page */
	err = ili2116_ice_out(client, 0x041024, 0xffff, 2);
	if (err)
		return err;

	return 0;
}

static int ili2116_set_sector_erase(struct i2c_client *client,
				    uint16_t model, uint16_t sector)
{
	int err;

	/* Set sector erase key. */
	err = ili2116_ice_out(client, 0x041012, 0xa512, 2);
	if (err)
		return err;

	err = ili2116_set_standby_key(client, model);
	if (err)
		return err;

	/* Set sector number. */
	err = ili2116_ice_out(client, 0x041018, sector, 4);
	if (err)
		return err;

	/* Enable sector erase. */
	err = ili2116_ice_out(client, 0x041031, 0xa5, 1);
	if (err)
		return err;
	err = ili2116_set_standby(client);
	if (err)
		return err;

	return 0;
}

static int ili2116_erase_sectors(struct i2c_client *client, uint16_t model)
{
	uint16_t sector;
	int err;

	for (sector = 0x78; sector <= 0x7e; sector++) {
		err = ili2116_set_sector_erase(client, model, sector);
		if (err)
			return err;
	}

	return 0;
}

static int ili2116_ice_program_fw(struct i2c_client *client,
				  const struct ili2116_firmware *fw)
{
	uint32_t offset;
	int err;

	err = ili2116_set_program_key(client);
	if (err)
		return err;

	for (offset = fw->start_address;
	     offset < fw->end_address;
	     offset += 16) {
		unsigned char buf[20];

		buf[0] = 0x25;
		buf[1] = (offset >> 0) & 0xff;
		buf[2] = (offset >> 8) & 0xff;
		buf[3] = (offset >> 16) & 0xff;
		memcpy(&buf[4], &fw->data[offset], 16);

		err = ili2116_send_cmd(client, buf, sizeof(buf));
		if (err)
			return err;

		err = ili2116_wait_mtp(client);
		if (err)
			return err;
	}

	err = ili2116_clear_program_key(client);
	if (err)
		return err;

	return 0;
}

static int ili2116_ice_checksum(struct i2c_client *client, uint16_t model,
				const struct ili2116_firmware *fw,
				uint32_t *checksum)
{
	const uint32_t start_addr = fw->start_address;
	const uint32_t end_addr = fw->end_address - 1;
	int err;

	err = ili2116_set_standby_key(client, model);
	if (err)
		return err;

	err = ili2116_ice_out(client, 0x041020, start_addr | (end_addr << 16), 4);
	if (err)
		return err;
	err = ili2116_ice_out(client, 0x041038, 1, 1);
	if (err)
		return err;
	err = ili2116_ice_out(client, 0x041033, 0xcd, 1);
	if (err)
		return err;

	err = ili2116_set_standby(client);
	if (err)
		return err;

	return ili2116_ice_in(client, 0x041028, checksum);
}

static int ili2116_exit_ice_mode(struct i2c_client *client)
{
	unsigned char cmd[] = { 0x1b, 0x62, 0x10, 0x18 };
	unsigned int i;
	int err;

	/* Software reset. */
	err = ili2116_ice_out(client, 0x040048, 0, 4);
	if (err)
		return err;

	/* Set CDC/core reset. */
	err = ili2116_ice_out(client, 0x040040, 0x033e00ae, 4);
	if (err)
		return err;

	for (i = 0; i < 5000; i++) {
		uint32_t data;

		msleep(1);
		err = ili2116_ice_in(client, 0x040048, &data);
		if (err)
			return err;

		if (data & BIT(16))
			break;
	}

	msleep(100);
	err = ili2116_ice_out(client, 0x040040, 0, 4);
	if (err)
		return err;

	/* Exit ICE. */
	err = ili2116_send_cmd(client, cmd, sizeof(cmd));
	if (err)
		return err;

	msleep(1000);
	return 0;
}

static int ili2116_ice_upgrade(struct i2c_client *client)
{
	struct ili2116_firmware fw = { NULL };
	uint32_t chip_id, checksum;
	uint16_t chip_model;
	int err, i;
	u8 buf;

	/* Switch to ICE mode */
	err = ili2116_ice_out(client, 0x181062, 0, 0);
	if (err)
		return err;

	/* Enable device clock */
	err = ili2116_ice_out(client, 0x040020, 0, 4);
	if (err)
		goto reset;

	/* Read chip ID */
	err = ili2116_ice_in(client, 0x04009b, &chip_id);
	if (err)
		goto reset;

	chip_model = ili2116_model_from_ice_id(client, chip_id);
	if (chip_model == ILI2116_INVALID_MODEL) {
		dev_warn(&client->dev, "unhandled chip ID: 0x%x\n", chip_id);
		err = -EINVAL;
		goto reset;
	}

	err = ili2116_request_firmware(client, chip_model, &fw);
	if (err)
		goto reset;

	err = ili2116_set_48mhz(client, chip_model);
	if (err)
		goto reset;

	err = ili2116_setup_ice_timing(client);
	if (err)
		goto reset;

	err = ili2116_set_preprogram(client, chip_model);
	if (err)
		goto reset;

	err = ili2116_set_chip_erase(client, chip_model);
	if (err)
		goto reset;

	err = ili2116_erase_sectors(client, chip_model);
	if (err)
		goto reset;

	err = ili2116_ice_program_fw(client, &fw);
	if (err)
		goto reset;

	err = ili2116_ice_checksum(client, chip_model, &fw, &checksum);
	if (err)
		goto reset;

	if (checksum != fw.checksum) {
		dev_err(&client->dev,
			"checksum mismatch, expect=%#x actual=%#x\n",
			fw.checksum, checksum);
	}

reset:
	if (err)
		dev_err(&client->dev, "firmware update failed: %d\n", err);

	release_firmware(fw.fw);

	err = ili2116_exit_ice_mode(client);
	if (err)
		dev_warn(&client->dev, "failed to exit ICE mode\n");

	for (i = 0; i < 50; i++) {
		err = ili2116_read_reg(client, 0x80, &buf, 1);
		if (err)
			dev_warn(&client->dev,
				 "failed to check device mode\n");
		else if (buf == 0x50)
			break;
	}

	if (i == 50)
		dev_warn(&client->dev,
			 "touch panel has not reset after upgrade\n");

	return err;
}

static int ili2116_register_input_device(struct ili2116 *priv)
{
	bool swap_axes = !!(priv->quirks & QUIRK_ROTATE_90);
	struct input_dev *input;
	int err, xmax, ymax;

	input = input_allocate_device();
	if (!input)
		return -ENOMEM;

	if (swap_axes) {
		xmax = priv->ymax;
		ymax = priv->xmax;
	} else {
		xmax = priv->xmax;
		ymax = priv->ymax;
	}

	/* Setup input device */
	input->name = "ILI2116 Touchscreen";
	input->id.bustype = BUS_I2C;
	input->dev.parent = &priv->client->dev;

	__set_bit(EV_SYN, input->evbit);
	__set_bit(EV_KEY, input->evbit);
	__set_bit(EV_ABS, input->evbit);
	__set_bit(BTN_TOUCH, input->keybit);

	/* Single touch */
	input_set_abs_params(input, ABS_X, 0, xmax, 0, 0);
	input_set_abs_params(input, ABS_Y, 0, ymax, 0, 0);

	/* Multi touch */
	input_mt_init_slots(input, MAX_TOUCHES, 0);
	input_set_abs_params(input, ABS_MT_POSITION_X, 0, xmax, 0, 0);
	input_set_abs_params(input, ABS_MT_POSITION_Y, 0, ymax, 0, 0);

	priv->input = input;
	input_set_drvdata(input, priv);

	err = input_register_device(input);
	if (err)
		input_free_device(input);

	return err;
}

static int ili2116_reinitialize_input_device(struct ili2116 *priv)
{
	/*
	 * IRQ is disabled but we must ensure no working is pending before
	 * unregistering the input device.
	 */
	cancel_work_sync(&priv->work);

	input_unregister_device(priv->input);

	return ili2116_register_input_device(priv);
}

static ssize_t fw_version_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct ili2116 *priv = i2c_get_clientdata(client);

	return scnprintf(buf, PAGE_SIZE, "%d.%d.%d.%d\n",
			 priv->firmware.id,
			 priv->firmware.major,
			 priv->firmware.minor,
			 priv->firmware.patch);
}

static ssize_t update_fw_store(struct device *dev,
			       struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct ili2116 *priv = i2c_get_clientdata(client);
	int err, xmax, ymax;

	err = mutex_lock_interruptible(&priv->fw_mutex);
	if (err)
		return err;

	disable_irq(client->irq);

	err = ili2116_ice_upgrade(client);
	if (err)
		goto done;

	err = ili2116_reset_and_read_panel_data(priv, &xmax, &ymax);

	if (!err && (xmax != priv->xmax || ymax != priv->ymax)) {
		priv->xmax = xmax;
		priv->ymax = ymax;

		err = ili2116_reinitialize_input_device(priv);
	}

done:
	enable_irq(client->irq);
	mutex_unlock(&priv->fw_mutex);

	return err < 0 ? err : count;

}

static DEVICE_ATTR_RO(fw_version);
static DEVICE_ATTR_WO(update_fw);

static struct attribute *ili2116_attrs[] = {
	&dev_attr_fw_version.attr,
	&dev_attr_update_fw.attr,
	NULL
};

static const struct attribute_group ili2116_attr_group = {
	.attrs = ili2116_attrs,
};

static int ili2116_i2c_probe(struct i2c_client *client)
{
	const struct i2c_device_id *id = i2c_client_get_device_id(client);
	struct device *dev = &client->dev;
	struct device_node *np = dev->of_node;
	struct ili2116 *priv;
	int error;

	dev_dbg(dev, "Probing for ILI210X I2C Touschreen driver");

	if (!np) {
		dev_err(dev, "No of_node!\n");
		return -EINVAL;
	}

	dev_info(dev, "i2c_device_id = %px\n", id);

	if (client->irq <= 0) {
		dev_err(dev, "No IRQ!\n");
		return -EINVAL;
	}

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	mutex_init(&priv->fw_mutex);

	priv->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(priv->reset_gpio))
		return PTR_ERR(priv->reset_gpio);

	priv->client = client;
	priv->quirks = id ? id->driver_data : 0;
	INIT_WORK(&priv->work, ili2116_work);

	error = ili2116_reset_and_read_panel_data(priv,
						  &priv->xmax, &priv->ymax);
	if (error)
		return error;

	i2c_set_clientdata(client, priv);

	error = ili2116_register_input_device(priv);
	if (error) {
		dev_err(dev, "Cannot register input device, err: %d\n", error);
		return error;
	}

	error = request_irq(client->irq, ili2116_irq, IRQF_TRIGGER_FALLING,
			    client->name, priv);
	if (error) {
		dev_err(dev, "Unable to request touchscreen IRQ, err: %d\n",
			error);
		goto err_unregister_input;
	}

	error = sysfs_create_group(&client->dev.kobj, &ili2116_attr_group);
	if (error) {
		dev_err(&client->dev, "create sysfs failed: %d\n", error);
		goto err_free_irq;
	}

	device_init_wakeup(&client->dev, 1);

	return 0;

err_free_irq:
	free_irq(client->irq, priv);
err_unregister_input:
	input_unregister_device(priv->input);
	return error;
}

static void ili2116_i2c_remove(struct i2c_client *client)
{
	struct ili2116 *priv = i2c_get_clientdata(client);

	sysfs_remove_group(&client->dev.kobj, &ili2116_attr_group);
	free_irq(priv->client->irq, priv);
	cancel_work_sync(&priv->work);
	input_unregister_device(priv->input);
}

static int __maybe_unused ili2116_i2c_suspend(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);

	if (device_may_wakeup(&client->dev))
		enable_irq_wake(client->irq);

	return 0;
}

static int __maybe_unused ili2116_i2c_resume(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);

	if (device_may_wakeup(&client->dev))
		disable_irq_wake(client->irq);

	return 0;
}

static SIMPLE_DEV_PM_OPS(ili2116_i2c_pm,
			 ili2116_i2c_suspend, ili2116_i2c_resume);

static const struct i2c_device_id ili2116_id[] = {
	{ "ili2110", QUIRK_ROTATE_90 },
	{ "ili2116", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, ili2116_id);

static const struct of_device_id ili2116_of_id[] = {
	{ .compatible = "ilitek,ili2110", },
	{ .compatible = "ilitek,ili2116", },
	{ }
};
MODULE_DEVICE_TABLE(of, ili2116_of_id);

static struct i2c_driver ili2116_ts_driver = {
	.driver = {
		.name = "ili2116",
		.pm = &ili2116_i2c_pm,
		.of_match_table = of_match_ptr(ili2116_of_id),
		.probe_type = PROBE_PREFER_ASYNCHRONOUS,
	},
	.probe = ili2116_i2c_probe,
	.remove = ili2116_i2c_remove,
	.id_table = ili2116_id,
};

module_i2c_driver(ili2116_ts_driver);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("ILI2116 I2C Touchscreen Driver");
MODULE_LICENSE("GPL");
