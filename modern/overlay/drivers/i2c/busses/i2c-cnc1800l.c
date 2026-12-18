// SPDX-License-Identifier: GPL-2.0-only
/* Cavium CNC1800L I2C, using the command protocol of i2c-cnc18xx.c and
 * the cs_i2c character driver. This IP is NOT DesignWare I2C.
 * Native I2C clients and the legacy character ABI share one hardware owner
 * and the adapter bus lock. All waits are bounded, including FIFO waits.
 */
#include <linux/clk.h>
#include <linux/i2c.h>
#include <linux/i2c-cnc1800l.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>

#define IC_ENABLE	0x00
#define IC_SCLH		0x04
#define IC_SCLL		0x08
#define IC_DATA		0x0c
#define IC_RAW_INTR	0x14
#define IC_INTR_MASK	0x18
#define IC_INTR_CLEAR	0x1c
#define IC_STATUS	0x20
#define IC_FIFO_CLEAR	0x34
#define IC_RESET	0x38
/* SDK RAW_INTR: timeout/arbitration/NACK and FIFO overflow/underflow.
 * Bits 2/4 are FIFO threshold notifications, not errors.
 */
#define IC_ERRORS	0xeb
#define IC_TX_READY	BIT(1)
#define IC_TX_EMPTY	BIT(2)
#define IC_RX_READY	BIT(3)
#define IC_BUS_BUSY	BIT(5)
#define CMD_START	0x100
#define CMD_WRITE	0x200
#define CMD_WRITE_STOP	0x300
#define CMD_READ		0x400
#define CMD_READ_STOP	0x600
#define CMD_STOP		0x700

struct cnc_i2c {
	void __iomem *base;
	struct i2c_adapter adap;
	u32 clock_mhz;
	bool fast;
};

/* Built-in, non-hotpluggable SoC instances, indexed by the DT I2C alias. */
static struct cnc_i2c *cnc_buses[2];

static int cnc_i2c_error(struct cnc_i2c *bus)
{
	u16 status = readw(bus->base + IC_RAW_INTR) & IC_ERRORS;

	if (status & BIT(6))
		return -EAGAIN;
	if (status & BIT(7))
		return -ETIMEDOUT;
	if (status & BIT(5))
		return -ENXIO;
	return status ? -EIO : 0;
}

static int cnc_i2c_wait(struct cnc_i2c *bus, u16 mask, bool set)
{
	u16 status;
	int ret = readw_poll_timeout(bus->base + IC_STATUS, status,
		(cnc_i2c_error(bus) || !!(status & mask) == set), 5, 100000);

	return ret ?: cnc_i2c_error(bus);
}

static void cnc_i2c_recover(struct cnc_i2c *bus)
{
	writew(1, bus->base + IC_RESET);
	writew(0, bus->base + IC_RESET);
	writew(3, bus->base + IC_FIFO_CLEAR);
	writew(IC_ERRORS, bus->base + IC_INTR_CLEAR);
	writew(0, bus->base + IC_INTR_MASK);
	writew(1, bus->base + IC_ENABLE);
	/* Reset/FIFO clear discard queued commands. Match the SDK recovery:
	 * reset, enable, then STOP, so the STOP survives to release the bus.
	 */
	writew(CMD_STOP, bus->base + IC_DATA);
}

static int cnc_i2c_configure(struct cnc_i2c *bus, bool fast)
{
	u32 high, total;
	int ret;

	writew(0, bus->base + IC_ENABLE);
	ret = cnc_i2c_wait(bus, BIT(0), true);
	if (ret)
		return ret;
	/* Preserve the original SDK's integer timing formulas (MHz floor). */
	high = (10 * bus->clock_mhz) / (fast ? 24 : 4);
	total = fast ? (bus->clock_mhz * 10) / 8 : bus->clock_mhz * 5;
	writew(high, bus->base + IC_SCLH);
	writew(total - high, bus->base + IC_SCLL);
	writew(0, bus->base + IC_INTR_MASK);
	writew(1, bus->base + IC_ENABLE);
	return 0;
}

static int cnc_i2c_command(struct cnc_i2c *bus, u16 command)
{
	int ret = cnc_i2c_wait(bus, IC_TX_READY, true);

	if (!ret)
		writew(command, bus->base + IC_DATA);
	return ret;
}

static int cnc_i2c_transfer(struct cnc_i2c *bus, struct i2c_msg *msgs,
			    int num, bool fast)
{
	int i, j, ret;

	if (num < 1)
		return -EINVAL;
	for (i = 0; i < num; i++) {
		if (msgs[i].addr > 0x7f || !msgs[i].len ||
		    (msgs[i].flags & ~(I2C_M_RD | I2C_M_DMA_SAFE)))
			return -EOPNOTSUPP;
	}
	ret = cnc_i2c_wait(bus, IC_BUS_BUSY, false);
	if (ret)
		goto recover;
	ret = cnc_i2c_configure(bus, fast);
	if (ret)
		goto recover;
	for (i = 0; i < num; i++) {
		struct i2c_msg *msg = &msgs[i];

		ret = cnc_i2c_command(bus, CMD_START | (msg->addr << 1) |
					 !!(msg->flags & I2C_M_RD));
		if (ret)
			goto recover;
		for (j = 0; j < msg->len; j++) {
			bool stop = i == num - 1 && j == msg->len - 1;
			u16 cmd;

			if (msg->flags & I2C_M_RD)
				cmd = stop ? CMD_READ_STOP : CMD_READ;
			else
				cmd = (stop ? CMD_WRITE_STOP : CMD_WRITE) | msg->buf[j];
			ret = cnc_i2c_command(bus, cmd);
			if (ret)
				goto recover;
			if (msg->flags & I2C_M_RD) {
				ret = cnc_i2c_wait(bus, IC_RX_READY, true);
				if (ret)
					goto recover;
				msg->buf[j] = readw(bus->base + IC_DATA);
			}
		}
		ret = cnc_i2c_wait(bus, IC_TX_EMPTY, true);
		if (ret)
			goto recover;
	}
	ret = cnc_i2c_wait(bus, IC_BUS_BUSY, false);
	if (!ret)
		return num;
recover:
	cnc_i2c_recover(bus);
	return ret;
}

static int cnc_i2c_xfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int num)
{
	struct cnc_i2c *bus = i2c_get_adapdata(adap);

	return cnc_i2c_transfer(bus, msgs, num, bus->fast);
}

int cnc1800l_i2c_legacy_xfer(unsigned int id, u8 chip, bool fast,
			   u32 offset, unsigned int alen, u8 *buf,
			   unsigned int len, bool read)
{
	struct cnc_i2c *bus;
	struct i2c_msg msgs[2];
	u8 addr[4], *writebuf = NULL;
	int num = 0, ret, i;

	if (id >= ARRAY_SIZE(cnc_buses) || !cnc_buses[id])
		return -ENODEV;
	if (chip > 0x7f || alen > 4 || len > U16_MAX - alen)
		return -EINVAL;
	if (!len)
		return 0;
	bus = cnc_buses[id];
	for (i = 0; i < alen; i++)
		addr[i] = offset >> (8 * (alen - i - 1));
	if (read) {
		if (alen)
			msgs[num++] = (struct i2c_msg){ .addr = chip, .len = alen,
							 .buf = addr };
		msgs[num++] = (struct i2c_msg){ .addr = chip, .flags = I2C_M_RD,
					       .len = len, .buf = buf };
	} else {
		writebuf = kmalloc(alen + len, GFP_KERNEL);
		if (!writebuf)
			return -ENOMEM;
		memcpy(writebuf, addr, alen);
		memcpy(writebuf + alen, buf, len);
		msgs[num++] = (struct i2c_msg){ .addr = chip, .len = alen + len,
					       .buf = writebuf };
	}
	i2c_lock_bus(&bus->adap, I2C_LOCK_SEGMENT);
	ret = cnc_i2c_transfer(bus, msgs, num, fast);
	i2c_unlock_bus(&bus->adap, I2C_LOCK_SEGMENT);
	kfree(writebuf);
	return ret < 0 ? ret : 0;
}
EXPORT_SYMBOL_GPL(cnc1800l_i2c_legacy_xfer);

static u32 cnc_i2c_func(struct i2c_adapter *adap)
{
	return I2C_FUNC_I2C | (I2C_FUNC_SMBUS_EMUL & ~I2C_FUNC_SMBUS_QUICK);
}

static const struct i2c_algorithm cnc_i2c_algo = {
	.xfer = cnc_i2c_xfer,
	.functionality = cnc_i2c_func,
};

static int cnc_i2c_probe(struct platform_device *pdev)
{
	struct cnc_i2c *bus;
	struct regmap *mux;
	struct clk *clock;
	u32 frequency = 100000;
	int id, ret;

	id = of_alias_get_id(pdev->dev.of_node, "i2c");
	if (id < 0 || id >= ARRAY_SIZE(cnc_buses) || cnc_buses[id])
		return -EINVAL;
	bus = devm_kzalloc(&pdev->dev, sizeof(*bus), GFP_KERNEL);
	if (!bus)
		return -ENOMEM;
	bus->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(bus->base))
		return PTR_ERR(bus->base);
	clock = devm_clk_get_enabled(&pdev->dev, NULL);
	if (IS_ERR(clock))
		return PTR_ERR(clock);
	bus->clock_mhz = clk_get_rate(clock) / 1000000;
	if (!bus->clock_mhz)
		return -EINVAL;
	of_property_read_u32(pdev->dev.of_node, "clock-frequency", &frequency);
	if (frequency != 100000 && frequency != 400000)
		return -EINVAL;
	bus->fast = frequency == 400000;
	mux = syscon_regmap_lookup_by_phandle(pdev->dev.of_node,
					     "celestial,pinmux-syscon");
	if (IS_ERR(mux))
		return PTR_ERR(mux);
	ret = regmap_update_bits(mux, 4, id ? 6 : 1, id ? 2 : 1);
	if (ret)
		return ret;
	cnc_i2c_recover(bus);
	ret = cnc_i2c_configure(bus, bus->fast);
	if (ret)
		return ret;
	bus->adap.owner = THIS_MODULE;
	bus->adap.nr = id;
	bus->adap.algo = &cnc_i2c_algo;
	bus->adap.dev.parent = &pdev->dev;
	bus->adap.dev.of_node = pdev->dev.of_node;
	bus->adap.timeout = HZ;
	strscpy(bus->adap.name, "CNC1800L I2C", sizeof(bus->adap.name));
	i2c_set_adapdata(&bus->adap, bus);
	ret = i2c_add_numbered_adapter(&bus->adap);
	if (ret)
		return ret;
	cnc_buses[id] = bus;
	return 0;
}

static const struct of_device_id cnc_i2c_match[] = {
	{ .compatible = "celestial,cnc1800l-i2c" },
	{ }
};
static struct platform_driver cnc_i2c_driver = {
	.probe = cnc_i2c_probe,
	.driver = {
		.name = "cnc1800l-i2c",
		.of_match_table = cnc_i2c_match,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(cnc_i2c_driver);
MODULE_LICENSE("GPL");
