#include <linux/bitops.h>
#include <linux/device.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/wait.h>
#include <linux/types.h>
#include <linux/device.h>
#include <linux/gpio.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/of_address.h>
#include <linux/of_device.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/pm_wakeirq.h>
#include <linux/irq.h>
#include <linux/interrupt.h>
#include <linux/regulator/consumer.h>
#include <linux/cdev.h>
#include <linux/version.h>


#define MINOR_NUMBER_COUNT 1

#define TT_IOC_MAGIC 'M'
#define TT_POWER_ON            _IOWR(TT_IOC_MAGIC, 0, int)
#define TT_POWER_OFF           _IOWR(TT_IOC_MAGIC, 1, int)

#define TIANTONG_DEV_MODE_MSK (S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP|S_IROTH) /*664*/

#define XIAOMI_GPIO_TIANTONG_DEVICE_ATTR(_name, _gpio_idx) \
 \
static ssize_t gpio_tiantong_get_##_name(struct device *device, \
        struct device_attribute *attr, char *buf) \
{ \
    return gpio_tiantong_get_general(device, _gpio_idx, buf); \
} \
 \
static ssize_t gpio_tiantong_set_##_name(struct device *device, \
                              struct device_attribute *attr, \
                              const char *buf, size_t count) \
{ \
    return gpio_tiantong_set_general(device, _gpio_idx, buf, count); \
} \
 \
static DEVICE_ATTR(_name, TIANTONG_DEV_MODE_MSK, gpio_tiantong_get_##_name, gpio_tiantong_set_##_name);

#define XIAOMI_TIANTONG_REGULATOR_PWR_DEVICE_ATTR(_name, _regulator_idx) \
static ssize_t reg_tiantong_pwr_read_##_name(struct device *device, \
                              struct device_attribute *attr, char *buf) \
{ \
    return reg_tiantong_read_general(device, _regulator_idx, buf); \
} \
 \
static ssize_t reg_tiantong_pwr_ctl_##_name(struct device *device, \
                              struct device_attribute *attr, \
                              const char *buf, size_t count) \
{ \
    return reg_tiantong_set_general(device, _regulator_idx, buf, count); \
} \
 \
static DEVICE_ATTR(_name, TIANTONG_DEV_MODE_MSK, reg_tiantong_pwr_read_##_name, reg_tiantong_pwr_ctl_##_name);

enum {
    TIANTONG_GPIO_BOOT_MODE0 = 0,
    TIANTONG_GPIO_BOOT_MODE1,
    TIANTONG_GPIO_AP_SLEEP_BP,
    TIANTONG_GPIO_BP_SLEEP_AP,
    TIANTONG_GPIO_RST,
    TIANTONG_GPIO_SIM1_EN,
    TIANTONG_GPIO_SIM2_EN,
    TIANTONG_GPIO_SIM1_VDD_QC_EN,
    TIANTONG_GPIO_SIM1_VDD_TT_EN,
    TIANTONG_GPIO_SIM2_VDD_QC_EN,
    TIANTONG_GPIO_SIM2_VDD_TT_EN,
    TIANTONG_GPIO_PA_BOOST_EN,
    TIANTONG_GPIO_TT_1P8_EN,
    TIANTONG_GPIO_SP4T_EN,
    TIANTONG_GPIO_PMIC_EN,
    TIANTONG_GPIO_PMIC_IRQ,
    TIANTONG_GPIO_MAX,
};

static const char * const tiantong_gpio_names[] = {
    "gpio-boot-mode0",
    "gpio-boot-mode1",
    "gpio-ap-sleep-bp",
    "gpio-bp-sleep-ap",
    "gpio-rst",
    "gpio-sim1-en",
    "gpio-sim2-en",
    "gpio-sim1-vdd-qc-en",
    "gpio-sim1-vdd-tt-en",
    "gpio-sim2-vdd-qc-en",
    "gpio-sim2-vdd-tt-en",
    "gpio-pa-boost-en",
    "gpio-tt-1p8-en",
    "gpio-sp4t-en",
    "gpio-pmic-en",
    "gpio-pmic-irq",
};

enum {
    TIANTONG_REG_PWR_CTL_TT_VDD_SW_1P2 = 0,
    TIANTONG_REG_PWR_CTL_TT_VDD_1P2,
    TIANTONG_REG_PWR_CTL_TT_BBIC_3P4,
    TIANTONG_REG_PWR_CTL_TT_VDD_SIM_1P8,
    TIANTONG_REG_PWR_CTL_TT_VDDIO_SW_1P8,
    TIANTONG_REG_PWR_CTL_TT_AVDD_1P8,
    TIANTONG_REG_PWR_CTL_TT_LNA_2P8,
    TIANTONG_REG_PWR_CTL_TT_VDD_SIM_3P0,
    TIANTONG_REG_PWR_MAX,
};

static const char * const tiantong_regulator_name_array[] = {
    "ttvddsw1p2_vdd",
    "ttvdd1p2_vdd",
    "ttbbic3p4_vdd",
    "ttvddsim1p8_vdd",
    "ttvddiosw1p8_vdd",
    "ttavdd1p8_vdd",
    "ttlna2p8_vdd",
    "ttvddsim3p0_vdd",
};

struct regulator_data {
    int   enable_uv;
    int   disable_uv;
};

static struct regulator_data reg_voltage[] = {
    {1200000, 496000},
    {1200000, 496000},
    {3400000, 1504000},
    {1800000, 1504000},
    {1800000, 1504000},
    {1800000, 1504000},
    {2800000, 1504000},
    {3000000, 1504000},
};

struct gpio_data {
    int irq;
    int gpio_num;
    int gpio_status;
    bool irq_requested;
};

struct tiantong_gpio_data {
    struct device *dev;
    u32 debounce_time;
    int current_irq;

    struct mutex lock;  /* To set/get exported values in sysfs */

    struct delayed_work debounce_work;
    struct gpio_data data[TIANTONG_GPIO_MAX];
    bool removing;
    bool sysfs_created;
    bool cdev_added;
    bool region_allocated;
    bool wakeup_enabled;

    struct regulator *tt_regulator_array[TIANTONG_REG_PWR_MAX];
    bool regulator_enabled[TIANTONG_REG_PWR_MAX];

    /* char dev related data */
    const char *driver_name;
    dev_t tiantong_major;
    struct class *tiantong_class;
    struct device chardev;
    struct cdev cdev;
    struct fasync_struct *async;
};

static ssize_t gpio_tiantong_set_general(struct device *device, int gpio_type,
					 const char *buf, size_t count)
{
	struct tiantong_gpio_data *data = dev_get_drvdata(device);
	bool value;
	int ret;

	ret = kstrtobool(buf, &value);
	if (ret)
		return ret;
	mutex_lock(&data->lock);
	if (data->removing)
		ret = -ENODEV;
	else
		ret = gpio_direction_output(data->data[gpio_type].gpio_num,
					    value);
	mutex_unlock(&data->lock);
	return ret ? ret : count;
}

static ssize_t gpio_tiantong_get_general(struct device *device, int gpio_type,
					 char *buf)
{
	struct tiantong_gpio_data *data = dev_get_drvdata(device);
	int value;

	mutex_lock(&data->lock);
	if (data->removing) {
		mutex_unlock(&data->lock);
		return -ENODEV;
	}
	value = gpio_get_value(data->data[gpio_type].gpio_num);
	mutex_unlock(&data->lock);
	return sysfs_emit(buf, "%d\n", value);
}

XIAOMI_GPIO_TIANTONG_DEVICE_ATTR(boot_mode0, TIANTONG_GPIO_BOOT_MODE0)
XIAOMI_GPIO_TIANTONG_DEVICE_ATTR(boot_mode1, TIANTONG_GPIO_BOOT_MODE1)
XIAOMI_GPIO_TIANTONG_DEVICE_ATTR(ap_sleep_bp, TIANTONG_GPIO_AP_SLEEP_BP)
XIAOMI_GPIO_TIANTONG_DEVICE_ATTR(bp_sleep_ap, TIANTONG_GPIO_BP_SLEEP_AP)
XIAOMI_GPIO_TIANTONG_DEVICE_ATTR(rst, TIANTONG_GPIO_RST)
XIAOMI_GPIO_TIANTONG_DEVICE_ATTR(sim1_en, TIANTONG_GPIO_SIM1_EN)
XIAOMI_GPIO_TIANTONG_DEVICE_ATTR(sim2_en, TIANTONG_GPIO_SIM2_EN)
XIAOMI_GPIO_TIANTONG_DEVICE_ATTR(sim1_vdd_qc_en, TIANTONG_GPIO_SIM1_VDD_QC_EN)
XIAOMI_GPIO_TIANTONG_DEVICE_ATTR(sim1_vdd_tt_en, TIANTONG_GPIO_SIM1_VDD_TT_EN)
XIAOMI_GPIO_TIANTONG_DEVICE_ATTR(sim2_vdd_qc_en, TIANTONG_GPIO_SIM2_VDD_QC_EN)
XIAOMI_GPIO_TIANTONG_DEVICE_ATTR(sim2_vdd_tt_en, TIANTONG_GPIO_SIM2_VDD_TT_EN)
XIAOMI_GPIO_TIANTONG_DEVICE_ATTR(pa_boost_en, TIANTONG_GPIO_PA_BOOST_EN)
XIAOMI_GPIO_TIANTONG_DEVICE_ATTR(tt_1p8_en, TIANTONG_GPIO_TT_1P8_EN)
XIAOMI_GPIO_TIANTONG_DEVICE_ATTR(sp4t_en, TIANTONG_GPIO_SP4T_EN)
XIAOMI_GPIO_TIANTONG_DEVICE_ATTR(pmic_en, TIANTONG_GPIO_PMIC_EN)
XIAOMI_GPIO_TIANTONG_DEVICE_ATTR(pmic_irq, TIANTONG_GPIO_PMIC_IRQ)

static int tiantong_set_regulator(struct tiantong_gpio_data *data, int index,
				  bool enable)
{
	struct regulator *reg;
	int slot = index;
	int ret;

	if (index < 0 || index >= TIANTONG_REG_PWR_MAX)
		return -EINVAL;
	/* Both SIM voltage attributes operate on one consumer reference. */
	if (slot == TIANTONG_REG_PWR_CTL_TT_VDD_SIM_3P0)
		slot = TIANTONG_REG_PWR_CTL_TT_VDD_SIM_1P8;
	reg = data->tt_regulator_array[slot];
	if (IS_ERR_OR_NULL(reg))
		return -ENODEV;
	if (enable == data->regulator_enabled[slot])
		return 0;

	if (enable) {
		ret = regulator_set_voltage(reg, reg_voltage[index].enable_uv,
					    reg_voltage[index].enable_uv);
		if (ret)
			return ret;
		ret = regulator_enable(reg);
		if (!ret)
			data->regulator_enabled[slot] = true;
		return ret;
	}

	ret = regulator_disable(reg);
	if (ret)
		return ret;
	data->regulator_enabled[slot] = false;
	return regulator_set_voltage(reg, reg_voltage[index].disable_uv,
				     reg_voltage[index].disable_uv);
}

static ssize_t reg_tiantong_set_general(struct device *device, int pwr_ctl_type,
					const char *buf, size_t count)
{
	struct tiantong_gpio_data *data = dev_get_drvdata(device);
	bool enable;
	int ret;

	ret = kstrtobool(buf, &enable);
	if (ret)
		return ret;
	mutex_lock(&data->lock);
	ret = data->removing ?
		      -ENODEV :
		      tiantong_set_regulator(data, pwr_ctl_type, enable);
	mutex_unlock(&data->lock);
	return ret ? ret : count;
}

static ssize_t reg_tiantong_read_general(struct device *device,
					 int pwr_ctl_type, char *buf)
{
	struct tiantong_gpio_data *data = dev_get_drvdata(device);
	int value;

	mutex_lock(&data->lock);
	if (data->removing) {
		value = -ENODEV;
	} else if (pwr_ctl_type < 0 || pwr_ctl_type >= TIANTONG_REG_PWR_MAX ||
		   IS_ERR_OR_NULL(data->tt_regulator_array[pwr_ctl_type])) {
		value = -EINVAL;
	} else {
		value = regulator_get_voltage(
			data->tt_regulator_array[pwr_ctl_type]);
	}
	mutex_unlock(&data->lock);
	return value < 0 ? value : sysfs_emit(buf, "%d\n", value);
}

XIAOMI_TIANTONG_REGULATOR_PWR_DEVICE_ATTR(tt_vdd_sw_1p2, TIANTONG_REG_PWR_CTL_TT_VDD_SW_1P2)
XIAOMI_TIANTONG_REGULATOR_PWR_DEVICE_ATTR(tt_vdd_1p2, TIANTONG_REG_PWR_CTL_TT_VDD_1P2)
XIAOMI_TIANTONG_REGULATOR_PWR_DEVICE_ATTR(tt_bbic_3p4, TIANTONG_REG_PWR_CTL_TT_BBIC_3P4)
XIAOMI_TIANTONG_REGULATOR_PWR_DEVICE_ATTR(tt_vdd_sim_1p8, TIANTONG_REG_PWR_CTL_TT_VDD_SIM_1P8)
XIAOMI_TIANTONG_REGULATOR_PWR_DEVICE_ATTR(tt_vddio_sw_1p8, TIANTONG_REG_PWR_CTL_TT_VDDIO_SW_1P8)
XIAOMI_TIANTONG_REGULATOR_PWR_DEVICE_ATTR(tt_avdd_1p8, TIANTONG_REG_PWR_CTL_TT_AVDD_1P8)
XIAOMI_TIANTONG_REGULATOR_PWR_DEVICE_ATTR(tt_lna_2p8, TIANTONG_REG_PWR_CTL_TT_LNA_2P8)
XIAOMI_TIANTONG_REGULATOR_PWR_DEVICE_ATTR(tt_vdd_sim_3p0, TIANTONG_REG_PWR_CTL_TT_VDD_SIM_3P0)


static struct attribute *attributes[] = {
    &dev_attr_boot_mode0.attr,
    &dev_attr_boot_mode1.attr,
    &dev_attr_ap_sleep_bp.attr,
    &dev_attr_bp_sleep_ap.attr,
    &dev_attr_rst.attr,
    &dev_attr_sim1_en.attr,
    &dev_attr_sim2_en.attr,
    &dev_attr_sim1_vdd_qc_en.attr,
    &dev_attr_sim1_vdd_tt_en.attr,
    &dev_attr_sim2_vdd_qc_en.attr,
    &dev_attr_sim2_vdd_tt_en.attr,
    &dev_attr_pa_boost_en.attr,
    &dev_attr_tt_1p8_en.attr,
    &dev_attr_sp4t_en.attr,
    &dev_attr_pmic_en.attr,
    &dev_attr_pmic_irq.attr,

    &dev_attr_tt_vdd_sw_1p2.attr,
    &dev_attr_tt_vdd_1p2.attr,
    &dev_attr_tt_bbic_3p4.attr,
    &dev_attr_tt_vdd_sim_1p8.attr,
    &dev_attr_tt_vddio_sw_1p8.attr,
    &dev_attr_tt_avdd_1p8.attr,
    &dev_attr_tt_lna_2p8.attr,
    &dev_attr_tt_vdd_sim_3p0.attr,
    NULL
};

static const struct attribute_group attribute_group = {
    .attrs = attributes,
};


#define MAX_MSG_LENGTH 20
static void gpio_debounce_work(struct work_struct *work)
{
    struct tiantong_gpio_data *tiantong_data =
            container_of(work, struct tiantong_gpio_data, debounce_work.work);
    struct device *dev = tiantong_data->dev;
    char status_env[MAX_MSG_LENGTH];
    char *envp[] = { status_env, NULL };

    //only update changed gpio.
    if ( tiantong_data->data[TIANTONG_GPIO_BP_SLEEP_AP].irq == tiantong_data->current_irq ) {
        int gpio_status = gpio_get_value(tiantong_data->data[TIANTONG_GPIO_BP_SLEEP_AP].gpio_num);
        if (gpio_status == tiantong_data->data[TIANTONG_GPIO_BP_SLEEP_AP].gpio_status) {
            snprintf(status_env, MAX_MSG_LENGTH, "STATUS=%d", gpio_status);
            dev_info(dev, "Update testing mode status: %d\n", gpio_status);
            kobject_uevent_env(&dev->kobj, KOBJ_CHANGE, envp);
        }
    } else if(tiantong_data->data[TIANTONG_GPIO_PMIC_IRQ].irq == tiantong_data->current_irq) {
        int gpio_status = gpio_get_value(tiantong_data->data[TIANTONG_GPIO_PMIC_IRQ].gpio_num);
        if (gpio_status == tiantong_data->data[TIANTONG_GPIO_PMIC_IRQ].gpio_status) {
            snprintf(status_env, MAX_MSG_LENGTH, "PMIC_STATUS=%d", gpio_status);
            dev_info(dev, "Update PMIC_STATUS status: %d\n", gpio_status);
            kobject_uevent_env(&dev->kobj, KOBJ_CHANGE, envp);
        }
    } else {
        dev_err(dev, "unknow irq %d\n", tiantong_data->current_irq);
    }
}

static irqreturn_t gpio_tiantong_threaded_irq_handler(int irq, void *irq_data)
{
    struct tiantong_gpio_data *tiantong_data = irq_data;
    struct device *dev = tiantong_data->dev;

    dev_info(dev, "irq [%d] triggered\n", irq);
    if ( irq == tiantong_data->data[TIANTONG_GPIO_BP_SLEEP_AP].irq ) {
        tiantong_data->data[TIANTONG_GPIO_BP_SLEEP_AP].gpio_status =
            gpio_get_value(tiantong_data->data[TIANTONG_GPIO_BP_SLEEP_AP].gpio_num);
    } else if ( irq == tiantong_data->data[TIANTONG_GPIO_PMIC_IRQ].irq ) {
        tiantong_data->data[TIANTONG_GPIO_PMIC_IRQ].gpio_status =
            gpio_get_value(tiantong_data->data[TIANTONG_GPIO_PMIC_IRQ].gpio_num);
    } else {
        dev_err(dev, "unknow irq [%d]\n", irq);
    }

    tiantong_data->current_irq = irq;

    mod_delayed_work(system_wq, &tiantong_data->debounce_work, msecs_to_jiffies(tiantong_data->debounce_time));

    return IRQ_HANDLED;
}

static int gpio_tiantong_request_gpio(struct platform_device *pdev,
				      struct tiantong_gpio_data *data,
				      int index)
{
	struct device *dev = &pdev->dev;
	int gpio, ret;

	gpio = of_get_named_gpio(dev->of_node, tiantong_gpio_names[index], 0);
	if (gpio < 0)
		return dev_err_probe(dev, gpio, "Failed to get %s\n",
				     tiantong_gpio_names[index]);
	ret = devm_gpio_request_one(dev, gpio, GPIOF_IN, tiantong_gpio_names[index]);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to request %s\n",
				     tiantong_gpio_names[index]);
	data->data[index].gpio_num = gpio;
	if (index == TIANTONG_GPIO_BP_SLEEP_AP ||
	    index == TIANTONG_GPIO_PMIC_IRQ)
		return gpio_direction_input(gpio);
	return 0;
}

static int gpio_tiantong_request_regulators(struct platform_device *pdev,
					    struct tiantong_gpio_data *data)
{
	struct device *dev = &pdev->dev;
	struct regulator *reg;
	int index;

	for (index = 0; index < TIANTONG_REG_PWR_MAX; index++) {
		if (index == TIANTONG_REG_PWR_CTL_TT_VDD_SIM_3P0) {
			data->tt_regulator_array[index] =
				data->tt_regulator_array
					[TIANTONG_REG_PWR_CTL_TT_VDD_SIM_1P8];
			continue;
		}
		reg = devm_regulator_get(dev,
					 tiantong_regulator_name_array[index]);
		if (IS_ERR(reg))
			return dev_err_probe(
				dev, PTR_ERR(reg), "Failed to get %s\n",
				tiantong_regulator_name_array[index]);
		data->tt_regulator_array[index] = reg;
	}
	return 0;
}

static int tiantong_msc06a_gpio_fops_open(struct inode *inode, struct file *file)
{
	struct tiantong_gpio_data *data =
		container_of(inode->i_cdev, struct tiantong_gpio_data, cdev);
	int ret = 0;

	mutex_lock(&data->lock);
	if (data->removing) {
		ret = -ENODEV;
	} else {
		get_device(&data->chardev);
		file->private_data = data;
	}
	mutex_unlock(&data->lock);
	return ret;
}

static int tiantong_msc06a_gpio_fops_release(struct inode *inode, struct file *file)
{
	struct tiantong_gpio_data *data = file->private_data;

	fasync_helper(-1, file, 0, &data->async);
	put_device(&data->chardev);
	return 0;
}

static int tiantong_fasync(int fd, struct file *file, int mode)
{
	struct tiantong_gpio_data *data = file->private_data;
	int ret;

	mutex_lock(&data->lock);
	ret = data->removing ? -ENODEV :
			       fasync_helper(fd, file, mode, &data->async);
	mutex_unlock(&data->lock);
	return ret;
}

static int tiantong_power_on(struct tiantong_gpio_data *data)
{
	unsigned long newly_enabled = 0;
	int index, ret, undo;
	bool was_enabled;

	for (index = 0; index < TIANTONG_REG_PWR_MAX; index++) {
		if (index == TIANTONG_REG_PWR_CTL_TT_VDD_SIM_3P0)
			continue;
		was_enabled = data->regulator_enabled[index];
		ret = tiantong_set_regulator(data, index, true);
		if (ret)
			goto rollback;
		if (!was_enabled)
			newly_enabled |= BIT(index);
	}
	return 0;

rollback:
	while (--index >= 0) {
		if (!(newly_enabled & BIT(index)))
			continue;
		undo = tiantong_set_regulator(data, index, false);
		if (undo)
			dev_err(data->dev,
				"Failed to roll back supply %s: %d\n",
				tiantong_regulator_name_array[index], undo);
	}
	return ret;
}

static int tiantong_power_off(struct tiantong_gpio_data *data)
{
	int index, ret, first_error = 0;

	for (index = 0; index < TIANTONG_REG_PWR_MAX; index++) {
		if (index == TIANTONG_REG_PWR_CTL_TT_VDD_SIM_3P0)
			continue;
		ret = tiantong_set_regulator(data, index, false);
		if (ret && !first_error)
			first_error = ret;
	}
	return first_error;
}

static long tiantong_msc06a_gpio_fops_ioctl(struct file *file,
					    unsigned int command,
					    unsigned long arg)
{
	struct tiantong_gpio_data *data = file->private_data;
	int ret;

	mutex_lock(&data->lock);
	if (data->removing) {
		ret = -ENODEV;
		goto out;
	}
	switch (command) {
	case TT_POWER_ON:
		ret = tiantong_power_on(data);
		break;
	case TT_POWER_OFF:
		ret = tiantong_power_off(data);
		break;
	default:
		ret = -EINVAL;
	}
out:
	mutex_unlock(&data->lock);
	return ret;
}

static const struct file_operations tiantong_msc06a_gpio_fops = {
    .owner = THIS_MODULE,
    .open = tiantong_msc06a_gpio_fops_open,
    .release = tiantong_msc06a_gpio_fops_release,
    .unlocked_ioctl = tiantong_msc06a_gpio_fops_ioctl,
    .fasync = tiantong_fasync,  // zhh tongzhi
};

static int gpio_tiantong_reg_chrdev(struct tiantong_gpio_data *data)
{
	struct class *class;
	int ret;

	ret = alloc_chrdev_region(&data->tiantong_major, 0, MINOR_NUMBER_COUNT,
				  data->driver_name);
	if (ret)
		return ret;
	data->region_allocated = true;
#if (KERNEL_VERSION(6, 3, 0) <= LINUX_VERSION_CODE)
	class = class_create(data->driver_name);
#else
	class = class_create(THIS_MODULE, data->driver_name);
#endif
	if (IS_ERR(class))
		return PTR_ERR(class);
	data->tiantong_class = class;
	data->chardev.class = class;
	data->chardev.devt = data->tiantong_major;
	ret = dev_set_name(&data->chardev, "%s", data->driver_name);
	if (ret)
		return ret;
	cdev_init(&data->cdev, &tiantong_msc06a_gpio_fops);
	data->cdev.owner = THIS_MODULE;
	ret = cdev_device_add(&data->cdev, &data->chardev);
	if (!ret)
		data->cdev_added = true;
	return ret;
}

static int gpio_tiantong_reset_supplies(struct tiantong_gpio_data *data)
{
	int index, ret;

	/* Preserve the vendor warm-boot reset, with balanced consumer votes. */
	for (index = 0; index < TIANTONG_REG_PWR_MAX; index++) {
		if (index == TIANTONG_REG_PWR_CTL_TT_VDD_SIM_3P0)
			continue;
		ret = regulator_is_enabled(data->tt_regulator_array[index]);
		if (ret < 0)
			return ret;
		if (!ret)
			continue;
		ret = regulator_enable(data->tt_regulator_array[index]);
		if (ret)
			return ret;
		data->regulator_enabled[index] = true;
		ret = regulator_disable(data->tt_regulator_array[index]);
		if (ret)
			return ret;
		data->regulator_enabled[index] = false;
	}
	return 0;
}

static int gpio_tiantong_request_irq(struct tiantong_gpio_data *data, int index,
				     unsigned long trigger, const char *name)
{
	struct gpio_data *gpio = &data->data[index];
	int ret;

	ret = gpio_to_irq(gpio->gpio_num);
	if (ret < 0)
		return ret;
	gpio->irq = ret;
	gpio->gpio_status = gpio_get_value(gpio->gpio_num);
	ret = request_threaded_irq(gpio->irq, NULL,
				   gpio_tiantong_threaded_irq_handler,
				   IRQF_ONESHOT | trigger, name, data);
	if (ret)
		return ret;
	gpio->irq_requested = true;
	return 0;
}

static void gpio_tiantong_cleanup(void *arg)
{
	struct tiantong_gpio_data *data = arg;
	int index, ret;

	mutex_lock(&data->lock);
	data->removing = true;
	mutex_unlock(&data->lock);
	if (data->sysfs_created)
		sysfs_remove_group(&data->dev->kobj, &attribute_group);
	if (data->cdev_added)
		cdev_device_del(&data->cdev, &data->chardev);
	if (data->tiantong_class)
		class_destroy(data->tiantong_class);
	if (data->region_allocated)
		unregister_chrdev_region(data->tiantong_major,
					 MINOR_NUMBER_COUNT);
	dev_pm_clear_wake_irq(data->dev);
	/* free_irq synchronizes handlers before we cancel their deferred work. */
	for (index = 0; index < TIANTONG_GPIO_MAX; index++)
		if (data->data[index].irq_requested)
			free_irq(data->data[index].irq, data);
	cancel_delayed_work_sync(&data->debounce_work);
	if (data->wakeup_enabled)
		device_init_wakeup(data->dev, false);
	mutex_lock(&data->lock);
	ret = tiantong_power_off(data);
	mutex_unlock(&data->lock);
	if (ret)
		dev_warn(data->dev,
			 "Failed to release Tiantong power votes: %d\n", ret);
}

static void gpio_tiantong_release(struct device *dev)
{
	struct tiantong_gpio_data *data =
		container_of(dev, struct tiantong_gpio_data, chardev);

	mutex_destroy(&data->lock);
	kfree(data);
}

static void gpio_tiantong_put_device(void *arg)
{
	struct tiantong_gpio_data *data = arg;

	put_device(&data->chardev);
}

static int gpio_tiantong_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct tiantong_gpio_data *data;
	int index, ret;

	data = kzalloc(sizeof(*data), GFP_KERNEL);
	if (!data)
		return -ENOMEM;
	mutex_init(&data->lock);
	data->dev = dev;
	data->driver_name = "msc06a_chip";
	INIT_DELAYED_WORK(&data->debounce_work, gpio_debounce_work);
	if (of_property_read_u32(dev->of_node, "debounce-time",
				 &data->debounce_time))
		data->debounce_time = 5;
	/* The cdev parent and open files keep this object alive after unbind. */
	device_initialize(&data->chardev);
	data->chardev.parent = dev;
	data->chardev.release = gpio_tiantong_release;
	ret = devm_add_action_or_reset(dev, gpio_tiantong_put_device, data);
	if (ret)
		return ret;
	platform_set_drvdata(pdev, data);
	for (index = 0; index < TIANTONG_GPIO_MAX; index++) {
		ret = gpio_tiantong_request_gpio(pdev, data, index);
		if (ret)
			return ret;
	}
	ret = gpio_tiantong_request_regulators(pdev, data);
	if (ret)
		return ret;
	/* Run before devm releases supplies/GPIOs, and before the last device put. */
	ret = devm_add_action_or_reset(dev, gpio_tiantong_cleanup, data);
	if (ret)
		return ret;
	ret = gpio_tiantong_reset_supplies(data);
	if (ret)
		return ret;
	ret = device_init_wakeup(dev, true);
	if (ret)
		return ret;
	data->wakeup_enabled = true;
	ret = gpio_tiantong_request_irq(data, TIANTONG_GPIO_BP_SLEEP_AP,
					IRQF_TRIGGER_FALLING, "gpio_tiantong");
	if (ret)
		return ret;
	ret = gpio_tiantong_request_irq(data, TIANTONG_GPIO_PMIC_IRQ,
					IRQF_TRIGGER_RISING,
					"gpio_tiantong_pmic");
	if (ret)
		return ret;
	ret = dev_pm_set_wake_irq(dev,
				  data->data[TIANTONG_GPIO_BP_SLEEP_AP].irq);
	if (ret)
		return ret;
	ret = sysfs_create_group(&dev->kobj, &attribute_group);
	if (ret)
		return ret;
	data->sysfs_created = true;
	return gpio_tiantong_reg_chrdev(data);
}

static void gpio_tiantong_remove(struct platform_device *pdev)
{
	devm_release_action(&pdev->dev, gpio_tiantong_cleanup,
			    platform_get_drvdata(pdev));
	return;
}

static const struct of_device_id gpio_tiantong_msc06a_of_match[] = {
    { .compatible = "mdm,gpio-tiantong-msc06a", },
    {},
};
MODULE_DEVICE_TABLE(of, gpio_tiantong_msc06a_of_match);

#ifdef CONFIG_PM
static int gpio_tiantong_suspend(struct device *dev)
{
    int gpio, rc;
    struct tiantong_gpio_data *tiantong_data;

    tiantong_data = dev_get_drvdata(dev);
    gpio = tiantong_data->data[TIANTONG_GPIO_AP_SLEEP_BP].gpio_num;

    rc = gpio_direction_output(gpio, 1);
    dev_info(dev, "tiantong_suspend, %d.\n", rc);

    return 0;
}

static int gpio_tiantong_resume(struct device *dev)
{
    int gpio, rc;
    struct tiantong_gpio_data *tiantong_data;

    tiantong_data = dev_get_drvdata(dev);
    gpio = tiantong_data->data[TIANTONG_GPIO_AP_SLEEP_BP].gpio_num;

    rc = gpio_direction_output(gpio, 0);
    dev_info(dev, "tiantong_resume, %d.\n", rc);

    return 0;
}

static const struct dev_pm_ops gpio_tiantong_pm_ops = {
    .suspend = gpio_tiantong_suspend,
    .resume = gpio_tiantong_resume,
    .freeze = gpio_tiantong_suspend,
    .restore = gpio_tiantong_resume,
};
#endif

static struct platform_driver gpio_tiantong_msc06a_driver = {
    .driver = {
        .name = "gpio-tiantong-msc06a",
        .owner = THIS_MODULE,
        .of_match_table = of_match_ptr(gpio_tiantong_msc06a_of_match),
#ifdef CONFIG_PM
        .pm = &gpio_tiantong_pm_ops,
#endif
    },
    .probe = gpio_tiantong_probe,
    .remove = gpio_tiantong_remove,
};

module_platform_driver(gpio_tiantong_msc06a_driver);
/* The seven DT supplies are provided by the modular MSC06A regulator. */
MODULE_SOFTDEP("pre: wl2868c-msc06a-regulator");
MODULE_DESCRIPTION("Driver for tiantong GPIO control");
MODULE_LICENSE("GPL");
