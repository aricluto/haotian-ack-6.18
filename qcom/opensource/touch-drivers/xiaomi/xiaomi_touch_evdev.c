#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/slab.h>
#include <linux/input.h>
#include <linux/time.h>
#include <linux/sysfs.h>
#include <linux/rtc.h>
#include <linux/version.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/string.h>
#include <linux/spinlock.h>
#include "xiaomi_touch.h"

#define LAST_TOUCH_EVENTS_MAX	(512)

#define INPUT_EVENT_TIME_LINE_BUF_SIZE  (120)
#define NO_EVENT_TIME_BUF_SIZE  (20)
#define CHANNEL_COUNT    10
#define APP_NAME_SIZE    64

#define MAX_NAME_LENGTH (32)
#define DEFAULT_INPUT_DEVICE_NAME "unknown input device"

#pragma pack(1)
typedef struct input_event_time_line {
	s8 no_event_time_count;
	s64 start_interrupt_time[NO_EVENT_TIME_BUF_SIZE];
	s64 end_interrupt_time[NO_EVENT_TIME_BUF_SIZE];
	s64 start_thp_time[NO_EVENT_TIME_BUF_SIZE];
	s64 end_thp_time[NO_EVENT_TIME_BUF_SIZE];
	s64 event_time;
	s32 event_id;
	s64 read_time;
	s64 enter_iq_time;
	s64 delivery_time;
	s8 app_count;
	s8 app_need_count;
	char app_package_name[CHANNEL_COUNT][APP_NAME_SIZE];
	s64 start_app_time[CHANNEL_COUNT];
	s64 end_app_time[CHANNEL_COUNT];
	s64 gpu_completed_time;
	s64 present_time;
} input_event_time_line_t;
#pragma pack()

enum touch_state {
	EVENT_INIT,
	EVENT_DOWN,
	EVENT_UP,
};

struct touch_event {
	u32 slot;
	char name[MAX_NAME_LENGTH];
	enum touch_state state;
	struct timespec64 touch_time;
};

struct last_touch_event {
	int head;
	struct touch_event touch_event_buf[LAST_TOUCH_EVENTS_MAX];
};

#define INPUT_EVENT_TIMELINE_SIZE (PAGE_SIZE * 45)

static DEFINE_SPINLOCK(input_event_timeline_lock);
static bool input_event_timeline_stopping = true;
static u64 old_frame_count = -1;
static s64 old_event_time;
static int input_event_time_line_index;
static input_event_time_line_t *input_event_time_line_base = NULL;
static xiaomi_touch_t *xiaomi_touch;
static struct proc_dir_entry *last_touch_events_pde = NULL;
static struct last_touch_event last_touch_events;
static int slot;
static int event_state[MAX_TOUCH_ID] = {0};
static void last_touch_events_collect(struct input_handle *handle, unsigned int type, unsigned int code, int value)
{
	int state;

	if (code == ABS_MT_SLOT)
		slot = value;
	if (code == ABS_MT_TRACKING_ID) {
		state = (value == -1 ? 0 : 1);
		if (slot >= MAX_TOUCH_ID || event_state[slot] == state)
			return;
		event_state[slot] = state;
		if (handle->dev->name != NULL) {
			strncpy(last_touch_events.touch_event_buf[last_touch_events.head].name, handle->dev->name, MAX_NAME_LENGTH);
		} else {
			strncpy(last_touch_events.touch_event_buf[last_touch_events.head].name, DEFAULT_INPUT_DEVICE_NAME, MAX_NAME_LENGTH);
		}
		last_touch_events.touch_event_buf[last_touch_events.head].name[MAX_NAME_LENGTH - 1] = '\0';
		last_touch_events.touch_event_buf[last_touch_events.head].state = !!state ? EVENT_DOWN : EVENT_UP;
		last_touch_events.touch_event_buf[last_touch_events.head].slot = slot;
		ktime_get_real_ts64(&last_touch_events.touch_event_buf[last_touch_events.head].touch_time);
		last_touch_events.head++;
		last_touch_events.head &= LAST_TOUCH_EVENTS_MAX - 1;
	}
}

static void print_version_info_in_last_touch_events(struct seq_file *m) {
	s8 touch_id = 0;
	xiaomi_touch_driver_param_t *xiaomi_touch_driver_param = NULL;

	for (touch_id = 0; touch_id < MAX_TOUCH_PANEL_COUNT; touch_id++) {
		xiaomi_touch_driver_param = get_xiaomi_touch_driver_param(touch_id);
		if (xiaomi_touch_driver_param == NULL)
			continue;
		seq_printf(m, "touch id %d:\n", touch_id);
		if (strlen(xiaomi_touch_driver_param->hardware_param.fw_version) == 0 && xiaomi_touch_driver_param->hardware_operation.ic_get_fw_version)
			xiaomi_touch_driver_param->hardware_operation.ic_get_fw_version(xiaomi_touch_driver_param->hardware_param.fw_version);
		seq_printf(m, "    fw version: %s\n", xiaomi_touch_driver_param->hardware_param.fw_version);
		seq_printf(m, "    driver version: %s\n", xiaomi_touch_driver_param->hardware_param.driver_version);
		seq_printf(m, "    hal version: %s\n", xiaomi_touch_driver_param->hal_version);
		seq_printf(m, "    xiaomi-touch version: %s\n", XIAOMI_TOUCH_VERSION);
		seq_printf(m, "    lockdown info: 0x%02X, 0x%02X, 0x%02X, 0x%02X, 0x%02X, 0x%02X, 0x%02X, 0x%02X\n\n",
				xiaomi_touch_driver_param->hardware_param.lockdown_info[0], xiaomi_touch_driver_param->hardware_param.lockdown_info[1],
				xiaomi_touch_driver_param->hardware_param.lockdown_info[2], xiaomi_touch_driver_param->hardware_param.lockdown_info[3],
				xiaomi_touch_driver_param->hardware_param.lockdown_info[4], xiaomi_touch_driver_param->hardware_param.lockdown_info[5],
				xiaomi_touch_driver_param->hardware_param.lockdown_info[6], xiaomi_touch_driver_param->hardware_param.lockdown_info[7]);
	}
}

static void *event_start(struct seq_file *m, loff_t *p)
{
	int pos = 0;

	if (*p >= LAST_TOUCH_EVENTS_MAX)
		return NULL;

	if (*p == 0) {
		print_version_info_in_last_touch_events(m);
	}

	pos = (last_touch_events.head + *p) & (LAST_TOUCH_EVENTS_MAX - 1);
	return &last_touch_events.touch_event_buf[pos];
}

static void *event_next(struct seq_file *m, void *v, loff_t *p)
{
	int pos = 0;
	if (++*p >= LAST_TOUCH_EVENTS_MAX)
		return NULL;
	pos = (last_touch_events.head + *p) & (LAST_TOUCH_EVENTS_MAX - 1);
	return &last_touch_events.touch_event_buf[pos];
}

static int32_t event_show(struct seq_file *m, void *v)
{
	struct touch_event *event_info = (struct touch_event *)v;
	struct rtc_time tm;

	if (event_info->state == EVENT_INIT)
		return 0;
	rtc_time64_to_tm(event_info->touch_time.tv_sec, &tm);
	seq_printf(m, "%d-%02d-%02d %02d:%02d:%02d.%09lu UTC Finger %s (%2d) %s\n",
		tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
		tm.tm_hour, tm.tm_min, tm.tm_sec, event_info->touch_time.tv_nsec,
		event_info->name, event_info->slot,
		event_info->state == EVENT_DOWN ? "P" : "R");
	return 0;
}

static void event_stop(struct seq_file *m, void *v) {}

const struct seq_operations last_touch_events_seq_ops = {
	.start = event_start,
	.stop = event_stop,
	.next = event_next,
	.show = event_show,
};

void add_input_event_timeline_before_event_time(int type, u64 frame_count,
						s64 start_time, s64 end_time)
{
	input_event_time_line_t *timeline;
	unsigned long flags;
	u64 delta;
	int index, i;

	spin_lock_irqsave(&input_event_timeline_lock, flags);
	if (!input_event_time_line_base)
		goto unlock;
	timeline = &input_event_time_line_base[input_event_time_line_index];
	index = READ_ONCE(timeline->no_event_time_count);
	if (type == 0) {
		/* The counters also reside in the writable userspace mapping. */
		index = clamp_t(int, index, 0, NO_EVENT_TIME_BUF_SIZE);
		if (index == NO_EVENT_TIME_BUF_SIZE) {
			for (i = 1; i < NO_EVENT_TIME_BUF_SIZE; i++) {
				timeline->start_interrupt_time[i - 1] =
					timeline->start_interrupt_time[i];
				timeline->end_interrupt_time[i - 1] =
					timeline->end_interrupt_time[i];
				timeline->start_thp_time[i - 1] = timeline->start_thp_time[i];
				timeline->end_thp_time[i - 1] = timeline->end_thp_time[i];
			}
			index--;
		}
		old_frame_count = frame_count;
		timeline->start_interrupt_time[index] = start_time;
		timeline->end_interrupt_time[index] = end_time;
		timeline->start_thp_time[index] = 0;
		timeline->end_thp_time[index] = 0;
		WRITE_ONCE(timeline->no_event_time_count, index + 1);
	} else {
		if (index <= 0 || index > NO_EVENT_TIME_BUF_SIZE ||
		    frame_count > old_frame_count)
			goto unlock;
		delta = old_frame_count - frame_count;
		if (delta >= (u64)index)
			goto unlock;
		index -= delta + 1;
		timeline->start_thp_time[index] = start_time;
		timeline->end_thp_time[index] = end_time;
	}
unlock:
	spin_unlock_irqrestore(&input_event_timeline_lock, flags);
}
EXPORT_SYMBOL_GPL(add_input_event_timeline_before_event_time);

static void add_input_event_event_time(struct input_handle *handle)
{
	s64 event_time = handle->dev->timestamp[INPUT_CLK_MONO];
	input_event_time_line_t *timeline;
	unsigned long flags;

	spin_lock_irqsave(&input_event_timeline_lock, flags);
	if (!input_event_time_line_base || !event_time || old_event_time == event_time)
		goto unlock;

	old_event_time = event_time;
	timeline = &input_event_time_line_base[input_event_time_line_index];
	timeline->event_time = event_time / 1000 * 1000;
	timeline->event_id = -1;
	timeline->app_count = 0;
	timeline->app_need_count = 1;
	timeline->gpu_completed_time = 0;
	timeline->present_time = 0;
	input_event_time_line_index++;
	if (input_event_time_line_index >= INPUT_EVENT_TIME_LINE_BUF_SIZE)
		input_event_time_line_index = 0;
	input_event_time_line_base[input_event_time_line_index].no_event_time_count = 0;
unlock:
	spin_unlock_irqrestore(&input_event_timeline_lock, flags);
}

static void xiaomitouch_input_event(struct input_handle *handle,
		unsigned int type, unsigned int code, int value)
{
	if (type == EV_KEY && (code == KEY_POWER || code == KEY_VOLUMEDOWN || code ==  KEY_VOLUMEUP))
		LOG_INFO("keycode:%d,value:%d", code, value);
	if (type == EV_ABS) {
		last_touch_events_collect(handle, type, code, value);
		add_input_event_event_time(handle);
	}
}

static int xiaomitouch_input_connect(struct input_handler *handler,
		struct input_dev *dev, const struct input_device_id *id)
{
	struct input_handle *handle;
	int error;

	handle = kzalloc(sizeof(struct input_handle), GFP_KERNEL);
	if (!handle)
		return -ENOMEM;

	handle->dev = dev;
	handle->handler = handler;
	handle->name = "xiaomitouch";

	error = input_register_handle(handle);
	if (error)
		goto err2;

	error = input_open_device(handle);
	if (error)
		goto err1;

	return 0;
err1:
	input_unregister_handle(handle);
err2:
	kfree(handle);
	handle = NULL;
	return error;
}

static void xiaomitouch_input_disconnect(struct input_handle *handle)
{
	input_close_device(handle);
	input_unregister_handle(handle);
	kfree(handle);
	handle = NULL;
}

static const struct input_device_id xiaomitouch_ids[] = {
	/* multi-touch touchscreen */
	{
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT |
			INPUT_DEVICE_ID_MATCH_ABSBIT,
		.evbit = { BIT_MASK(EV_ABS) },
		.absbit = { [BIT_WORD(ABS_MT_POSITION_X)] =
			BIT_MASK(ABS_MT_POSITION_X) |
			BIT_MASK(ABS_MT_POSITION_Y)
		},
	},
	/* touchpad */
	{
		.flags = INPUT_DEVICE_ID_MATCH_KEYBIT |
			INPUT_DEVICE_ID_MATCH_ABSBIT,
		.keybit = { [BIT_WORD(BTN_TOUCH)] = BIT_MASK(BTN_TOUCH) },
		.absbit = { [BIT_WORD(ABS_X)] =
			BIT_MASK(ABS_X) | BIT_MASK(ABS_Y)
		},
	},
	/* Keypad */
	{
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT,
		.evbit = { BIT_MASK(EV_KEY) },
	},
	{ },
};

static struct input_handler xiaomitouch_input_handler = {
	.event		= xiaomitouch_input_event,
	.connect	= xiaomitouch_input_connect,
	.disconnect	= xiaomitouch_input_disconnect,
	.name		= "xiaomi-touch",
	.id_table	= xiaomitouch_ids,
};

bool init_input_event_timeline(void)
{
	unsigned long flags;
	void *addr;
	bool ready = false;

	BUILD_BUG_ON(sizeof(input_event_time_line_t) * INPUT_EVENT_TIME_LINE_BUF_SIZE >
		     INPUT_EVENT_TIMELINE_SIZE);
	mutex_lock(&xiaomi_touch_mmap_mutex);
	if (!xiaomi_touch || input_event_timeline_stopping)
		goto unlock;
	if (xiaomi_touch->input_event_time_line_mmap_base) {
		ready = true;
		goto unlock;
	}
	addr = xiaomi_touch_mmap_alloc(INPUT_EVENT_TIMELINE_SIZE);
	if (!addr)
		goto unlock;

	spin_lock_irqsave(&input_event_timeline_lock, flags);
	xiaomi_touch->input_event_time_line_mmap_base = addr;
	xiaomi_touch->input_event_time_line_phy_base = virt_to_phys(addr);
	input_event_time_line_index = 0;
	old_frame_count = -1;
	old_event_time = 0;
	input_event_time_line_base = addr;
	spin_unlock_irqrestore(&input_event_timeline_lock, flags);
	ready = true;
unlock:
	mutex_unlock(&xiaomi_touch_mmap_mutex);
	return ready;
}

static void xiaomi_touch_release_timeline_locked(void)
{
	unsigned long flags;
	void *addr;

	lockdep_assert_held(&xiaomi_touch_mmap_mutex);
	/* IRQ callbacks never acquire the process-context backing mutex. */
	spin_lock_irqsave(&input_event_timeline_lock, flags);
	addr = xiaomi_touch->input_event_time_line_mmap_base;
	input_event_time_line_base = NULL;
	xiaomi_touch->input_event_time_line_mmap_base = NULL;
	xiaomi_touch->input_event_time_line_phy_base = 0;
	input_event_time_line_index = 0;
	spin_unlock_irqrestore(&input_event_timeline_lock, flags);
	xiaomi_touch_mmap_free(addr);
}

void release_input_event_timeline(void)
{
	mutex_lock(&xiaomi_touch_mmap_mutex);
	if (xiaomi_touch)
		xiaomi_touch_release_timeline_locked();
	mutex_unlock(&xiaomi_touch_mmap_mutex);
}

static void xiaomi_touch_stop_timeline(void)
{
	mutex_lock(&xiaomi_touch_mmap_mutex);
	input_event_timeline_stopping = true;
	if (xiaomi_touch)
		xiaomi_touch_release_timeline_locked();
	mutex_unlock(&xiaomi_touch_mmap_mutex);
}

int xiaomi_touch_evdev_init(xiaomi_touch_t *_xiaomi_touch)
{
	int ret;

	LOG_ALWAYS("enter");
	mutex_lock(&xiaomi_touch_mmap_mutex);
	xiaomi_touch = _xiaomi_touch;
	input_event_timeline_stopping = false;
	mutex_unlock(&xiaomi_touch_mmap_mutex);
	ret = input_register_handler(&xiaomitouch_input_handler);
	if (ret) {
		xiaomi_touch_stop_timeline();
		return ret;
	}
	/* create last_touch_events */
	if (!last_touch_events_pde) {
		last_touch_events_pde = proc_create_seq("last_touch_events", 0644, NULL, &last_touch_events_seq_ops);
		if (!last_touch_events_pde) {
			LOG_ERROR("last_touch_events_proc create has error, exit!");
			input_unregister_handler(&xiaomitouch_input_handler);
			xiaomi_touch_stop_timeline();
			return -ENOMEM;
		}
		memset(&last_touch_events, 0, sizeof(struct last_touch_event));
	}
	return ret;
}

void xiaomi_touch_evdev_remove(void)
{
	LOG_ERROR("enter");
	xiaomi_touch_stop_timeline();
	input_unregister_handler(&xiaomitouch_input_handler);
	if (last_touch_events_pde) {
		proc_remove(last_touch_events_pde);
		last_touch_events_pde = NULL;
	}
}
