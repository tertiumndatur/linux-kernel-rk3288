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
#include <linux/version.h>
#include <linux/workqueue.h>

#define MAX_TOUCHES		10

#define QUIRK_ROTATE_90		BIT(0)

#define ILI2117_UPGRADE_I2C_ADDR	0x62
#define ILI2117_CHIP_TYPE		0xbf

#define ILI2117_PAGE_SIZE		128
#define ILI2117_MAIN_MEM_SIZE		(ILI2117_PAGE_SIZE * 1024)

#define ILI2117_RESOLUTION_X	2048
#define ILI2117_RESOLUTION_Y	2048

/* Touchscreen commands */
#define READ_FIRMWARE_INFO	0x03

#define ILI2117_TOUCH_PACKET_ID	0x5a

struct firmware_version {
	u8 reserved;
	u8 vendor;
	u8 major;
	u8 minor;
} __packed;

struct ili2117 {
	struct i2c_client *client;
	struct i2c_client *upgrade_client;
	struct input_dev *input;
	struct work_struct work;

	struct gpio_desc *reset_gpio;

	struct mutex fw_mutex;

	struct firmware_version firmware;

	unsigned long quirks;
	unsigned long bad_packet_count;
};

static int ili2117_read_reg(struct i2c_client *client, u8 reg, void *buf,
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

	if (i2c_transfer(client->adapter, msg, 1) != 1) {
		dev_err(&client->dev, "i2c transfer failed\n");
		return -EIO;
	}

	usleep_range(1000, 2000);

	if (i2c_transfer(client->adapter, &msg[1], 1) != 1) {
		dev_err(&client->dev, "i2c transfer failed\n");
		return -EIO;
	}

	return 0;
}

static int ili2117_send_cmd(struct i2c_client *client, const void *buf,
			    size_t len)
{
	struct i2c_msg msg = {
		.addr	= client->addr,
		.flags	= 0,
		.len	= len,
		/* Cast away const, this is safe for write transactions. */
		.buf	= (void *) buf,
	};

	if (i2c_transfer(client->adapter, &msg, 1) != 1) {
		dev_err(&client->dev, "i2c transfer failed\n");
		return -EIO;
	}

	return 0;
}

static ssize_t ili2117_read(struct i2c_client *client, void *buf, size_t len)
{
	struct i2c_msg msg = {
		.addr	= client->addr,
		.flags	= I2C_M_RD,
		.len	= len,
		.buf	= buf,
	};

	if (i2c_transfer(client->adapter, &msg, 1) != 1) {
		dev_err(&client->dev, "i2c transfer failed\n");
		return -EIO;
	}

	return len;
}

static void ili2117_reset(struct ili2117 *priv)
{
	gpiod_set_value_cansleep(priv->reset_gpio, 1);
	usleep_range(50, 200);
	gpiod_set_value_cansleep(priv->reset_gpio, 0);
	msleep(100);
}

static void ili2117_report_events(struct ili2117 *priv,
				  const u8 touchdata[43])
{
	struct input_dev *input = priv->input;
	bool rotate90 = !!(priv->quirks & QUIRK_ROTATE_90);
	int i;
	bool touch;
	unsigned int x, y;

	for (i = 0; i < MAX_TOUCHES; i++) {
		const unsigned int offset = 1 + i * 4;

		x = ((touchdata[offset] & 0xf0) << 4) | touchdata[offset + 1];
		y = ((touchdata[offset] & 0x0f) << 8) | touchdata[offset + 2];

		input_mt_slot(input, i);

		touch = x != 0xfff || y != 0xfff;
		input_mt_report_slot_state(input, MT_TOOL_FINGER, touch);
		if (touch) {
			if (rotate90) {
				unsigned int new_y = x;

				x = ILI2117_RESOLUTION_Y - y - 1;
				y = new_y;
			}

			input_report_abs(input, ABS_MT_POSITION_X, x);
			input_report_abs(input, ABS_MT_POSITION_Y, y);
		}
	}

	input_mt_report_pointer_emulation(input, false);
	input_sync(input);
}

static void ili2117_work(struct work_struct *work)
{
	struct ili2117 *priv = container_of(work, struct ili2117, work);
	struct i2c_client *client = priv->client;
	u8 touchdata[43];
	int err;

	err = i2c_master_recv(client, (char *) touchdata, sizeof(touchdata));
	if (err < 0) {
		dev_err(&client->dev, "error read touch data: %d\n", err);

		if (err == -ENXIO) {
			dev_info(&client->dev, "resetting touch IC\n");
			ili2117_reset(priv);
		}
		return;
	}

	if (touchdata[0] != ILI2117_TOUCH_PACKET_ID) {
		dev_warn(&client->dev,
			 "bad packet ID (expected 0x%02x): 0x%02x\n",
			 ILI2117_TOUCH_PACKET_ID, touchdata[0]);
		if (++priv->bad_packet_count > 5) {
			dev_info(&client->dev, "resetting touch IC\n");
			ili2117_reset(priv);
			priv->bad_packet_count = 0;
		}
		return;
	}

	ili2117_report_events(priv, touchdata);
}

static irqreturn_t ili2117_irq(int irq, void *irq_data)
{
	struct ili2117 *priv = irq_data;

	schedule_work(&priv->work);
	return IRQ_HANDLED;
}

static uint32_t ili2117_read_u32le(const uint8_t *data)
{
	return data[0] | (data[1] << 8) | (data[2] << 16) | (data[3] << 24);
}

static uint32_t ili2117_fw_crc(const uint8_t *data, size_t len)
{
	const uint32_t poly = 0x0c470c06;
	uint32_t crc = 0;

	if (len & 3)
		return (uint32_t) -1;

	while (len) {
		uint32_t v = ili2117_read_u32le(data);

		crc = (crc >> 1) ^ (crc << 1) ^ (crc & poly) ^ v;

		len -= 4;
		data += 4;
	}

	return crc;
}

static int ili2117_request_firmware(struct ili2117 *priv,
				    const struct firmware **fw,
				    uint32_t *crc)
{
	const char *filename = "ilitek/ili2117.bin";
	struct device *dev = &priv->client->dev;
	uint32_t crc_main, crc_info, expect;
	int err;

	err = request_firmware(fw, filename, &priv->client->dev);
	if (err) {
		dev_err(dev, "unable to load firmware %s: %d\n",
			filename, err);
		return err;
	}

	if ((*fw)->size < (128 + 2) * 1024) {
		dev_err(dev, "invalid firmware %s: too small\n", filename);
		return -EINVAL;
	}

	crc_main = ili2117_fw_crc((*fw)->data, 128 * 1024 - 4);
	crc_info = ili2117_fw_crc((*fw)->data + 128 * 1024 + 128,
				  2 * 1024 - 128 - 4);

	expect = ili2117_read_u32le((*fw)->data + 128 * 1024 - 4);
	if (crc_main != expect) {
		dev_err(dev, "MAIN crc mismatch: got=0x%x expect=0x%x\n",
			crc_main, expect);
		return -EINVAL;
	}

	expect = ili2117_read_u32le((*fw)->data + (128 + 2) * 1024 - 4);
	if (crc_info != expect) {
		dev_err(dev, "INFO crc mismatch: got=0x%x expect=0x%x\n",
			crc_main, expect);
		return -EINVAL;
	}

	*crc = crc_main;
	return 0;
}

static int ili2117_enter_ice_mode(struct ili2117 *priv)
{
	const uint8_t enter_serial_dbg_mode[] = { 0x53, 0x45, 0x52, 0x44, 0x42 };
	const uint8_t stop_mcu[] = { 0x37 };
	const uint8_t i2c_use_bus[] = { 0x35 };
	const uint8_t i2c_reshape[] = { 0x71 };
	int err;

	err = ili2117_send_cmd(priv->upgrade_client, enter_serial_dbg_mode,
			       sizeof(enter_serial_dbg_mode));
	if (err)
		return err;

	msleep(5);
	err = ili2117_send_cmd(priv->upgrade_client, stop_mcu,
			       sizeof(stop_mcu));
	if (err)
		return err;

	msleep(5);
	err = ili2117_send_cmd(priv->upgrade_client, i2c_use_bus,
			       sizeof(i2c_use_bus));
	if (err)
		return err;

	msleep(5);
	err = ili2117_send_cmd(priv->upgrade_client, i2c_reshape,
			       sizeof(i2c_reshape));
	if (err)
		return err;

	msleep(5);
	return 0;
}

static void ili2117_exit_ice_mode(struct ili2117 *priv)
{
	const uint8_t i2c_not_use_bus[] = { 0x34 };
	const uint8_t not_stop_mcu[] = { 0x36 };
	const uint8_t exit_serial_dbg_mode[] = { 0x46 };

	ili2117_send_cmd(priv->upgrade_client, i2c_not_use_bus,
			 sizeof(i2c_not_use_bus));
	msleep(5);
	ili2117_send_cmd(priv->upgrade_client, not_stop_mcu,
			 sizeof(not_stop_mcu));
	msleep(5);
	ili2117_send_cmd(priv->upgrade_client, exit_serial_dbg_mode,
			 sizeof(exit_serial_dbg_mode));
	msleep(5);

	ili2117_reset(priv);
}

static int ili2117_ice_get_byte_value(struct ili2117 *priv, uint16_t addr)
{
	const uint8_t cmd[] = { 0x10, (addr >> 8) & 0xff, addr & 0xff };
	uint8_t result;

	ili2117_send_cmd(priv->upgrade_client, cmd, sizeof(cmd));
	msleep(5);

	ili2117_read(priv->upgrade_client, &result, 1);

	return result;
}

static void ili2117_ice_set_byte_value(struct ili2117 *priv, uint16_t addr,
				       uint8_t value)
{
	const uint8_t cmd[] = { 0x10, (addr >> 8) & 0xff, addr & 0xff, value };

	ili2117_send_cmd(priv->upgrade_client, cmd, sizeof(cmd));
	msleep(5);
}

static int ili2117_ice_get_u16_value(struct ili2117 *priv, uint16_t addr)
{
	const uint8_t cmd[] = { 0x10, (addr >> 8) & 0xff, addr & 0xff };
	uint8_t result[2];

	ili2117_send_cmd(priv->upgrade_client, cmd, sizeof(cmd));
	msleep(5);

	ili2117_read(priv->upgrade_client, result, sizeof(result));

	return (result[1] << 8) | result[0];
}

static void ili2117_ice_set_u16_value(struct ili2117 *priv, uint16_t addr, uint16_t value)
{
	const uint8_t cmd[] = { 0x10, (addr >> 8) & 0xff, addr & 0xff, value & 0xff, (value >> 8) & 0xff };

	ili2117_send_cmd(priv->upgrade_client, cmd, sizeof(cmd));
	msleep(5);
}

static void ili2117_ice_mask_u16_value(struct ili2117 *priv, uint16_t addr,
				       uint16_t mask, uint16_t value)
{
	uint16_t data = ili2117_ice_get_u16_value(priv, addr);

	data = (data & ~mask) | value;
	ili2117_ice_set_u16_value(priv, addr, data);
}

static void ili2117_pause_mcu(struct ili2117 *priv)
{
	ili2117_ice_set_byte_value(priv, 0x0fe6, 0x01);
}

static void ili2117_resume_mcu(struct ili2117 *priv)
{
	ili2117_ice_set_byte_value(priv, 0x0fe6, 0x00);
}

static void ili2117_ice_eflash_init(struct ili2117 *chip)
{
	// Disable CPU read flash?!
	ili2117_ice_set_byte_value(chip, 0x1606, 0x20);
	ili2117_ice_set_byte_value(chip, 0x1608, 0x20);

	// Clear PROGRAM erase password
	ili2117_ice_set_u16_value(chip, 0x1618, 0xa55a);
}

static uint32_t ili2117_ice_get_sfaddr_3(struct ili2117 *chip)
{
	uint32_t ret;

	// Disable CPU read flash?!
	ili2117_ice_set_byte_value(chip, 0x1606, 0x20);
	ili2117_ice_set_byte_value(chip, 0x1608, 0x20);
	// Set eflash to read mode
	ili2117_ice_set_byte_value(chip, 0x1606, 0x01);
	ili2117_ice_set_byte_value(chip, 0x1610, 0x01);
	ili2117_ice_set_byte_value(chip, 0x1607, 0x20);
	// Set read address
	ili2117_ice_set_byte_value(chip, 0x1600, 0x03);
	ili2117_ice_set_byte_value(chip, 0x1601, 0x00);

	ret = ili2117_ice_get_u16_value(chip, 0x160a);
	ret |= ((uint32_t) ili2117_ice_get_u16_value(chip, 0x160c) << 16);
	return ret;
}

static void ili2117_ice_set_protect_bit(struct ili2117 *chip,
					uint32_t sfr_addr3, bool set)
{
	// Disable CPU read flash?!
	ili2117_ice_set_byte_value(chip, 0x1606, 0x20);
	ili2117_ice_set_byte_value(chip, 0x1608, 0x20);

	ili2117_ice_set_byte_value(chip, 0x1610, 0x80);
	ili2117_ice_set_byte_value(chip, 0x1607, 0x10);
	// Trigger SFR write
	ili2117_ice_set_byte_value(chip, 0x1606, 0x01);
	// Set write data
	ili2117_ice_set_byte_value(chip, 0x1602, sfr_addr3 & 0xff);
	ili2117_ice_set_byte_value(chip, 0x1602, (sfr_addr3 >> 8) & 0xff);
	ili2117_ice_set_byte_value(chip, 0x1602, (sfr_addr3 >> 16) & 0xbf);
	ili2117_ice_set_byte_value(chip, 0x1602, (sfr_addr3 >> 24) & 0xfc);
	// Set write address
	ili2117_ice_set_byte_value(chip, 0x1600, 0x03);
	ili2117_ice_set_byte_value(chip, 0x1601, 0x00);

	if (set)
		ili2117_ice_set_byte_value(chip, 0x1606, 0x02);
	else
		ili2117_ice_set_byte_value(chip, 0x1607, 0x00);
}

static int ili2117_ice_burst_write_start(struct ili2117 *priv,
					 uint16_t start_addr,
					 const u8 *data,
					 unsigned page_count)
{
	const uint8_t cmd1[] = { 0x10, 0x16, 0x02 };
	const uint8_t cmd2[] = { 0x20 };

	/* Disable CPU read flash */
	ili2117_ice_set_byte_value(priv, 0x1606, 0x20);
	ili2117_ice_set_byte_value(priv, 0x1608, 0x20);
	/* Set eflash to page write mode */
	ili2117_ice_set_u16_value(priv, 0x1606, 0x0080);
	/* Set data aligned */
	ili2117_ice_set_byte_value(priv, 0x1640, 0x01);

	/* Set double buffered */
	ili2117_ice_set_byte_value(priv, 0x1604, 0x01);
	/* Set page write count */
	ili2117_ice_set_u16_value(priv, 0x161a, page_count);
	/* Trigger eflash write mode */
	ili2117_ice_set_byte_value(priv, 0x1606, 0x81);
	/* Set initial data */
	ili2117_ice_set_byte_value(priv, 0x1602, data[0]);
	ili2117_ice_set_byte_value(priv, 0x1602, data[1]);
	ili2117_ice_set_byte_value(priv, 0x1602, data[2]);
	ili2117_ice_set_byte_value(priv, 0x1602, data[3]);
	/* Set initial address (to latch SA, CA) */
	ili2117_ice_set_u16_value(priv, 0x1600, start_addr >> 2);
	/* Set initial address (to latch PA) */
	ili2117_ice_set_u16_value(priv, 0x1600, start_addr >> 2);
	/* Enable burst mode */
	ili2117_ice_set_byte_value(priv, 0x1608, 0x21);

	ili2117_send_cmd(priv->upgrade_client, cmd1, sizeof(cmd1));
	msleep(5);
	ili2117_send_cmd(priv->upgrade_client, cmd2, sizeof(cmd2));
	msleep(5);

	return 0;
}

static void ili2117_ice_burst_write(struct ili2117 *priv, const u8 *data,
				    unsigned length)
{
	uint8_t cmd[3 + ILI2117_PAGE_SIZE];

	BUG_ON(length > ILI2117_PAGE_SIZE);

	cmd[0] = 0x10;
	cmd[1] = 0x16;
	cmd[2] = 0x02;

	memcpy(&cmd[3], data, length);

	ili2117_send_cmd(priv->upgrade_client, cmd, 3 + length);
	msleep(5);
}

static void ili2117_ice_burst_write_end(struct ili2117 *priv)
{
	uint8_t cmd1 = 0x21;
	uint8_t cmd2 = 0x7e;

	ili2117_send_cmd(priv->upgrade_client, &cmd1, 1);
	msleep(5);
	ili2117_send_cmd(priv->upgrade_client, &cmd2, 1);
	msleep(5);

	/* Clear burst mode */
	ili2117_ice_set_byte_value(priv, 0x1608, 0x20);
}

static int ili2117_get_chip_type(struct ili2117 *priv)
{
	int chip_type, err;

	err = ili2117_enter_ice_mode(priv);
	if (err)
		return err;

	ili2117_pause_mcu(priv);

	/* Set password. */
	ili2117_ice_set_byte_value(priv, 0x1616, 0xaa);
	ili2117_ice_set_byte_value(priv, 0x1617, 0x55);
	ili2117_ice_set_byte_value(priv, 0x1618, 0xa5);
	ili2117_ice_set_byte_value(priv, 0x1619, 0x5a);

	/* Set read mode. */
	ili2117_ice_set_byte_value(priv, 0x1608, 0x20);
	ili2117_ice_set_byte_value(priv, 0x1606, 0x20);
	ili2117_ice_set_byte_value(priv, 0x1607, 0x00);

	/* Set info block. */
	ili2117_ice_set_byte_value(priv, 0x1607, 0x08);

	/* Set info double buffered */
	ili2117_ice_set_byte_value(priv, 0x1604, 0x01);

	/* Set eflash to read mode */
	ili2117_ice_set_byte_value(priv, 0x1606, 0x01);
	ili2117_ice_set_byte_value(priv, 0x1610, 0x01);
	ili2117_ice_set_byte_value(priv, 0x1611, 0x00);

	/* Set read address */
	ili2117_ice_set_byte_value(priv, 0x1600, 0x05);
	ili2117_ice_set_byte_value(priv, 0x1601, 0x00);

	ili2117_resume_mcu(priv);

	chip_type = ili2117_ice_get_u16_value(priv, 0x1ecc);

	ili2117_exit_ice_mode(priv);

	return chip_type;
}

static int ili2117_erase_main_emem(struct ili2117 *priv)
{
	uint32_t sfr_addr3;
	int count = 0;
	int err;

	err = ili2117_enter_ice_mode(priv);
	if (err)
		return err;

	ili2117_ice_mask_u16_value(priv, 0x1e9e, BIT(15), BIT(15));

	ili2117_ice_eflash_init(priv);
	ili2117_pause_mcu(priv);

	/* Set PROGRAM erase password */
	ili2117_ice_set_u16_value(priv, 0x1618, 0x5aa5);

	sfr_addr3 = ili2117_ice_get_sfaddr_3(priv);
	ili2117_ice_set_protect_bit(priv, sfr_addr3, false);

	/* Set main block */
	ili2117_ice_set_byte_value(priv, 0x1607, 0x00);
	/* Set eflash to erase mode */
	ili2117_ice_set_byte_value(priv, 0x1606, 0xc0);
	/* Set main page erase */
	ili2117_ice_set_byte_value(priv, 0x1607, 0x03);
	/* Trigger eflash erase */
	ili2117_ice_set_byte_value(priv, 0x1606, 0xc1);

	for (;;) {
		int val = ili2117_ice_get_byte_value(priv, 0x160e);

		if (val & BIT(3))
			break;

		if (count++ > 10) {
			dev_err(&priv->client->dev,
				"Failed to erase main block: timeout\n");
			break;
		}

		msleep(10);
	}

	ili2117_ice_set_protect_bit(priv, sfr_addr3, true);
	ili2117_ice_set_byte_value(priv, 0x1606, 0x00);
	ili2117_ice_set_byte_value(priv, 0x1607, 0x00);
	/* Clear PROGRAM erase password */
	ili2117_ice_set_u16_value(priv, 0x1618, 0xa55a);
	ili2117_exit_ice_mode(priv);

	if (count > 10)
		return -EIO;

	return 0;
}

static int ili2117_program_main_emem(struct ili2117 *priv,
				     const struct firmware *fw)
{
	const unsigned page_count = ILI2117_MAIN_MEM_SIZE / ILI2117_PAGE_SIZE;
	const u8 *data = fw->data;
	uint32_t sfr_addr3;
	unsigned page, retries;

	ili2117_enter_ice_mode(priv);
	ili2117_ice_mask_u16_value(priv, 0x1e9e, BIT(15), BIT(15));

	ili2117_ice_eflash_init(priv);
	ili2117_pause_mcu(priv);
	/* Set PROGRAM erase password */
	ili2117_ice_set_u16_value(priv, 0x1618, 0x5aa5);

	sfr_addr3 = ili2117_ice_get_sfaddr_3(priv);
	ili2117_ice_set_protect_bit(priv, sfr_addr3, false);

	for (page = 0; page < page_count; page++) {
		uint16_t length = ILI2117_PAGE_SIZE;

		if (page == 0) {
			length -= 4;

			ili2117_ice_burst_write_start(priv, 0, data,
						      page_count);
			data += 4;
		}

		ili2117_ice_burst_write(priv, data, length);
		data += length;
		msleep(2);
	}

	ili2117_ice_burst_write_end(priv);

	/* Set write done */
	ili2117_ice_mask_u16_value(priv, 0x1606, BIT(2), BIT(2));
	/* Check RBB?! */
	for (retries = 0; retries < 100; retries++) {
		int val = ili2117_ice_get_byte_value(priv, 0x160e);

		if (val & BIT(3))
			break;

		msleep(10);
	}

	ili2117_ice_set_protect_bit(priv, sfr_addr3, true);
	/* Clear PROGRAM erase password */
	ili2117_ice_set_u16_value(priv, 0x1618, 0xa55a);
	ili2117_exit_ice_mode(priv);

	if (retries >= 100) {
		dev_err(&priv->client->dev, "Timed out writing main emem\n");
		return -EIO;
	}

	return 0;
}

static uint32_t ili2117_hardware_fw_crc(struct ili2117 *priv)
{
	unsigned retries;
	uint32_t crc;
	int err;

	err = ili2117_enter_ice_mode(priv);
	if (err)
		return err;

	ili2117_ice_eflash_init(priv);

	/* Disable CPU read flash */
	ili2117_ice_set_byte_value(priv, 0x1608, 0x20);
	ili2117_ice_set_byte_value(priv, 0x1606, 0x20);
	/* Set read flag */
	ili2117_ice_set_u16_value(priv, 0x1610, 0x0001);
	/* Mode reset main block */
	ili2117_ice_set_u16_value(priv, 0x1606, 0x0000);
	/* CRC reset */
	ili2117_ice_set_u16_value(priv, 0x1620, 0x0002);
	ili2117_ice_set_u16_value(priv, 0x1620, 0x0000);
	/* Set CRC eflash block start address: 0x0000 - 0x7ffe */
	ili2117_ice_set_u16_value(priv, 0x1600, 0x0000);
	ili2117_ice_set_u16_value(priv, 0x1622, ILI2117_MAIN_MEM_SIZE / 4 - 2);

	/* Trigger CRC check */
	ili2117_ice_set_u16_value(priv, 0x1620, 0x0001);

	for (retries = 0; retries < 30; retries++) {
		int val = ili2117_ice_get_u16_value(priv, 0x1620);

		if (val & BIT(15))
			break;

		msleep(10);
	}

	crc = ili2117_ice_get_u16_value(priv, 0x1626) << 16;
	crc |= ili2117_ice_get_u16_value(priv, 0x1624);

	ili2117_exit_ice_mode(priv);

	if (retries >= 30) {
		dev_err(&priv->client->dev,
			"Failed to calculate hardware CRC: timeout\n");
		return -EIO;
	}

	return crc;
}

static int ili2117_check_main_emem_crc(struct ili2117 *priv, uint32_t crc)
{
	uint32_t actual = ili2117_hardware_fw_crc(priv);

	if (actual != crc) {
		dev_err(&priv->client->dev,
			"Programming failed: CRC mismatch!\n");
		return -EIO;
	}

	return 0;
}

static int ili2117_upgrade(struct ili2117 *priv)
{
	const struct firmware *fw;
	uint32_t crc;
	int chip_type;
	int err;

	chip_type = ili2117_get_chip_type(priv);
	if (chip_type != ILI2117_CHIP_TYPE)
		return -EINVAL;

	err = ili2117_request_firmware(priv, &fw, &crc);
	if (err)
		return err;

	err = ili2117_erase_main_emem(priv);
	if (err)
		goto out;

	err = ili2117_program_main_emem(priv, fw);
	if (err)
		goto out;

	err = ili2117_check_main_emem_crc(priv, crc);

out:
	release_firmware(fw);
	return err;
}

static int ili2117_reset_and_read_panel_data(struct ili2117 *priv)
{
	struct i2c_client *client = priv->client;
	struct device *dev = &client->dev;
	int error;

	ili2117_reset(priv);

	/* Get firmware version */
	error = ili2117_read_reg(client, READ_FIRMWARE_INFO,
				 &priv->firmware, sizeof(priv->firmware));
	if (error) {
		dev_err(dev, "Failed to get firmware version, err: %d\n",
			error);
		return error;
	}

	dev_info(dev, "ILI2117 vendor 0x%02x firmware version %d.%d\n",
		 priv->firmware.vendor, priv->firmware.major,
		 priv->firmware.minor);

	return 0;
}

static int ili2117_register_input_device(struct ili2117 *priv)
{
	bool swap_axes = !!(priv->quirks & QUIRK_ROTATE_90);
	struct input_dev *input;
	int err, xmax, ymax;

	input = input_allocate_device();
	if (!input)
		return -ENOMEM;

	/* Setup input device */
	input->name = "ILI2117 Touchscreen";
	input->id.bustype = BUS_I2C;
	input->dev.parent = &priv->client->dev;

	__set_bit(EV_SYN, input->evbit);
	__set_bit(EV_KEY, input->evbit);
	__set_bit(EV_ABS, input->evbit);
	__set_bit(BTN_TOUCH, input->keybit);

	if (swap_axes) {
		xmax = ILI2117_RESOLUTION_Y;
		ymax = ILI2117_RESOLUTION_X;
	} else {
		xmax = ILI2117_RESOLUTION_X;
		ymax = ILI2117_RESOLUTION_Y;
	}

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

static ssize_t fw_version_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct ili2117 *priv = i2c_get_clientdata(client);

	return scnprintf(buf, PAGE_SIZE, "%d.%d\n",
			 priv->firmware.major,
			 priv->firmware.minor);
}

static ssize_t update_fw_store(struct device *dev,
			       struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct ili2117 *priv = i2c_get_clientdata(client);
	int err;

	if (!priv->upgrade_client)
		return -EINVAL;

	err = mutex_lock_interruptible(&priv->fw_mutex);
	if (err)
		return err;

	disable_irq(client->irq);
	flush_work(&priv->work);

	err = ili2117_upgrade(priv);
	if (err)
		goto done;

	err = ili2117_reset_and_read_panel_data(priv);

done:
	enable_irq(client->irq);
	mutex_unlock(&priv->fw_mutex);

	return err < 0 ? err : count;
}

static DEVICE_ATTR_RO(fw_version);
static DEVICE_ATTR_WO(update_fw);

static struct attribute *ili2117_attrs[] = {
	&dev_attr_fw_version.attr,
	&dev_attr_update_fw.attr,
	NULL
};

static const struct attribute_group ili2117_attr_group = {
	.attrs = ili2117_attrs,
};

static int ili2117_i2c_probe(struct i2c_client *client)
{
	const struct i2c_device_id *id = i2c_client_get_device_id(client);
	struct device *dev = &client->dev;
	struct device_node *np = dev->of_node;
	struct ili2117 *priv;
	int error;

	dev_dbg(dev, "Probing for ILI210X I2C Touschreen driver");

	if (!np) {
		dev_err(dev, "No of_node!\n");
		return -EINVAL;
	}

	if (client->irq <= 0) {
		dev_err(dev, "No IRQ!\n");
		return -EINVAL;
	}

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(priv->reset_gpio))
		return PTR_ERR(priv->reset_gpio);

	priv->client = client;
	priv->quirks = id ? id->driver_data : 0;
	INIT_WORK(&priv->work, ili2117_work);
	mutex_init(&priv->fw_mutex);

	priv->upgrade_client = i2c_new_ancillary_device(client, "upgrade",
							ILI2117_UPGRADE_I2C_ADDR);
	if (IS_ERR(priv->upgrade_client))
		priv->upgrade_client = NULL;

	error = ili2117_reset_and_read_panel_data(priv);
	if (error) {
		if (priv->upgrade_client &&
		    i2c_probe_func_quick_read(client->adapter,
					      priv->upgrade_client->addr)) {
			dev_warn(dev,
				 "Application address failed, assuming stuck in ICE mode\n");
		} else
			goto err_unregister_upgrade;
	}

	i2c_set_clientdata(client, priv);

	error = ili2117_register_input_device(priv);
	if (error) {
		dev_err(dev, "Cannot register input device, err: %d\n", error);
		goto err_unregister_upgrade;
	}

	error = request_irq(client->irq, ili2117_irq, IRQF_TRIGGER_FALLING,
			    client->name, priv);
	if (error) {
		dev_err(dev, "Unable to request touchscreen IRQ, err: %d\n",
			error);
		goto err_unregister_input;
	}

	error = sysfs_create_group(&client->dev.kobj, &ili2117_attr_group);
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
err_unregister_upgrade:
	i2c_unregister_device(priv->upgrade_client);
	return error;
}

static void ili2117_i2c_remove(struct i2c_client *client)
{
	struct ili2117 *priv = i2c_get_clientdata(client);

	sysfs_remove_group(&client->dev.kobj, &ili2117_attr_group);
	free_irq(priv->client->irq, priv);
	cancel_work_sync(&priv->work);
	input_unregister_device(priv->input);
	i2c_unregister_device(priv->upgrade_client);
}

static int __maybe_unused ili2117_i2c_suspend(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);

	if (device_may_wakeup(&client->dev))
		enable_irq_wake(client->irq);

	return 0;
}

static int __maybe_unused ili2117_i2c_resume(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);

	if (device_may_wakeup(&client->dev))
		disable_irq_wake(client->irq);

	return 0;
}

static SIMPLE_DEV_PM_OPS(ili2117_i2c_pm,
			 ili2117_i2c_suspend, ili2117_i2c_resume);

static const struct i2c_device_id ili2117_id[] = {
	{ "ili2117", 0 },
	{ "ili2118", QUIRK_ROTATE_90 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, ili2117_id);

static const struct of_device_id ili2117_of_id[] = {
	{ .compatible = "ilitek,ili2117", },
	{ .compatible = "ilitek,ili2118", },
	{ }
};
MODULE_DEVICE_TABLE(of, ili2117_of_id);

static struct i2c_driver ili2117_ts_driver = {
	.driver = {
		.name = "ili2117",
		.pm = &ili2117_i2c_pm,
		.of_match_table = of_match_ptr(ili2117_of_id),
		.probe_type = PROBE_PREFER_ASYNCHRONOUS,
	},
	.probe = ili2117_i2c_probe,
	.remove = ili2117_i2c_remove,
	.id_table = ili2117_id,
};

module_i2c_driver(ili2117_ts_driver);

MODULE_AUTHOR("John Keeping <john@metanate.com>");
MODULE_DESCRIPTION("ILI2117 I2C Touchscreen Driver");
MODULE_LICENSE("GPL");
