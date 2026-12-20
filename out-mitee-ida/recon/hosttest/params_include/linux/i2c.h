#ifndef _FAKE_LINUX_I2C_H
#define _FAKE_LINUX_I2C_H
#include <linux/types.h>
#define I2C_M_RD 0x0001
#define I2C_M_TEN 0x0010
#define I2C_FUNC_I2C 0x00000001
#define I2C_FUNC_10BIT_ADDR 0x00000002

struct i2c_adapter;
struct i2c_msg {
	u16 addr;
	u16 flags;
	u16 len;
	u8 *buf;
};

struct i2c_algorithm {
	int (*master_xfer)(struct i2c_adapter *adap, struct i2c_msg *msgs, int num);
	int (*master_xfer_atomic)(struct i2c_adapter *adap, struct i2c_msg *msgs, int num);
	int (*smbus_xfer)(struct i2c_adapter *adap, u16 addr, unsigned short flags,
			  char read_write, u8 command, int size, void *data);
	int (*smbus_xfer_atomic)(struct i2c_adapter *adap, u16 addr, unsigned short flags,
				 char read_write, u8 command, int size, void *data);
	u32 (*functionality)(struct i2c_adapter *adap);
};

struct i2c_adapter {
	void *owner;
	unsigned int class;
	const struct i2c_algorithm *algo;
	void *algo_data;
};

struct i2c_adapter *i2c_get_adapter(int nr);
void i2c_put_adapter(struct i2c_adapter *adap);
int i2c_transfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int num);
#endif
