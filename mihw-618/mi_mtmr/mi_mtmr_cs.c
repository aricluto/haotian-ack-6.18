// SPDX-License-Identifier: GPL-2.0
/*
 * mi_mtmr: CS (controlcenter/notification) page isolation mode.
 */
#include "mi_mtmr.h"

struct cs_info {
	const char *name;
	pid_t pid;
	struct list_head list;
	spinlock_t lock;
	int count;
	u32 max_pages;
	struct timer_list timer;
	void (*timer_func)(struct timer_list *);
};

static struct cs_info ci[CS_NR];
static u8 mi_mtmr_cs_is_inited;
static u8 cs_sysfs_created;
static struct kobject *cs_kobj;
static DEFINE_MUTEX(cs_app_launch_lock);

static int app_start_pid;
static int last_app_start_pid;
static unsigned long app_launch_window_start;
static int app_launch_count;
static unsigned long cs_last_time;

static void controlcenter_timer_callback(struct timer_list *t);
static void notification_timer_callback(struct timer_list *t);

void reclaim_cs_folio(enum cs_type type)
{
	struct cs_info *cs = &ci[type];
	LIST_HEAD(local);
	struct list_head *pos, *next;
	unsigned long flags;
	int n = 0;

	spin_lock_irqsave(&cs->lock, flags);
	list_for_each_safe(pos, next, &cs->list) {
		struct folio *folio = list_entry(pos, struct folio, lru);

		list_del_init(pos);
		folio_clear_lru(folio);
		if (cs->count > 0)
			cs->count--;
		n++;
		list_add_tail(pos, &local);
	}
	spin_unlock_irqrestore(&cs->lock, flags);

	list_for_each_safe(pos, next, &local) {
		struct folio *folio = list_entry(pos, struct folio, lru);

		list_del_init(pos);
		folio_add_lru(folio);
		folio_put(folio);
	}
	pr_info("mi_mtmr: cs reclaim_cs_folio: type: %d num: %d\n", type, n);
}

static void controlcenter_timer_callback(struct timer_list *t)
{
	WRITE_ONCE(ci[CS_CONTROLCENTER].pid, 0);
	pr_info("mi_mtmr: cs controlcenter_pid cleared by timer\n");
}

static void notification_timer_callback(struct timer_list *t)
{
	WRITE_ONCE(ci[CS_NOTIFICATION].pid, 0);
	pr_info("mi_mtmr: cs notification_pid cleared by timer\n");
}

static void init_cs_info(void)
{
	int i;

	for (i = 0; i < CS_NR; i++) {
		INIT_LIST_HEAD(&ci[i].list);
		spin_lock_init(&ci[i].lock);
		WRITE_ONCE(ci[i].pid, 0);
		ci[i].count = 0;
		timer_setup(&ci[i].timer, ci[i].timer_func, 0);
	}
}

static void destroy_cs_info(void)
{
	int i;

	reclaim_cs_folio(CS_CONTROLCENTER);
	reclaim_cs_folio(CS_NOTIFICATION);
	for (i = 0; i < CS_NR; i++)
		timer_delete_sync(&ci[i].timer);
}

static void mi_vh_should_fault_around(void *data, struct vm_fault *vmf,
				      bool *should_around)
{
	if (READ_ONCE(ci[CS_CONTROLCENTER].pid) != 0 &&
	    current->group_leader->pid ==
	    READ_ONCE(ci[CS_CONTROLCENTER].pid))
		*should_around = false;

	if (READ_ONCE(ci[CS_NOTIFICATION].pid) != 0 &&
	    current->group_leader->pid ==
	    READ_ONCE(ci[CS_NOTIFICATION].pid))
		*should_around = false;
}

static void mi_vh_filemap_fault_folio_locked(void *data, struct inode *inode,
					     struct folio *folio, pgoff_t index)
{
	struct cs_info *cs;
	struct lruvec *lruvec;
	unsigned long lru_flags;
	int type;

	if (folio_test_large(folio))
		return;

	if (READ_ONCE(ci[CS_CONTROLCENTER].pid) != 0 &&
	    current->pid == READ_ONCE(ci[CS_CONTROLCENTER].pid)) {
		type = CS_CONTROLCENTER;
	} else if (READ_ONCE(ci[CS_NOTIFICATION].pid) != 0 &&
		   current->pid == READ_ONCE(ci[CS_NOTIFICATION].pid)) {
		type = CS_NOTIFICATION;
	} else {
		return;
	}

	cs = &ci[type];
	if (cs->count > (int)cs->max_pages) {
		reclaim_cs_folio(type);
		pr_info("mi_mtmr: cs type %d is reach limit and reclaim type pages\n",
			type);
	}

	if (!folio_try_get(folio))
		return;

	if (folio_test_unevictable(folio))
		goto put_folio;
	if (!folio_test_clear_lru(folio))
		goto put_folio;

	rcu_read_lock();
	lruvec = mem_cgroup_lruvec(folio_memcg_check(folio),
				   folio_pgdat(folio));
	spin_lock_irqsave(&lruvec->lru_lock, lru_flags);
	if (lru_gen_del_folio(lruvec, folio, false)) {
		/* MGLRU removed it from list and updated sizes */
	} else {
		enum lru_list lru = folio_lru_list(folio);

		trace_android_vh_del_page_from_lrulist(folio, false, lru);
		if (lru != LRU_UNEVICTABLE)
			list_del(&folio->lru);
		update_lru_size(lruvec, lru, folio_zonenum(folio),
				-folio_nr_pages(folio));
	}
	folio_clear_active(folio);
	folio_clear_referenced(folio);
	spin_unlock_irqrestore(&lruvec->lru_lock, lru_flags);
	rcu_read_unlock();

	spin_lock_irqsave(&cs->lock, lru_flags);
	list_add(&folio->lru, &cs->list);
	cs->count++;
	spin_unlock_irqrestore(&cs->lock, lru_flags);
	return;

put_folio:
	folio_put(folio);
}

static int register_vendor_hook(void)
{
	int ret;

	ret = register_trace_android_vh_should_fault_around(
		mi_vh_should_fault_around, NULL);
	if (ret) {
		pr_err("mi_mtmr: cs Failed to register %s hook: %d\n",
		       "should_fault_around", ret);
		return ret;
	}
	ret = register_trace_android_vh_filemap_fault_folio_locked(
		mi_vh_filemap_fault_folio_locked, NULL);
	if (ret) {
		pr_err("mi_mtmr: cs Failed to register %s hook: %d\n",
		       "filemap_fault_folio_locked", ret);
		unregister_trace_android_vh_should_fault_around(
			mi_vh_should_fault_around, NULL);
		return ret;
	}
	return 0;
}

static void unregister_vendor_hook(void)
{
	unregister_trace_android_vh_should_fault_around(
		mi_vh_should_fault_around, NULL);
	unregister_trace_android_vh_filemap_fault_folio_locked(
		mi_vh_filemap_fault_folio_locked, NULL);
}

static ssize_t app_start_pid_show(struct kobject *kobj,
				  struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(app_start_pid));
}

static ssize_t app_start_pid_store(struct kobject *kobj,
				   struct kobj_attribute *attr,
				   const char *buf, size_t count)
{
	int val = 0;
	unsigned long now = jiffies;
	int ret;

	ret = kstrtoint(buf, 10, &val);
	if (ret)
		return ret;

	WRITE_ONCE(app_start_pid, val);
	mutex_lock(&cs_app_launch_lock);
	if (READ_ONCE(app_start_pid) != last_app_start_pid) {
		last_app_start_pid = READ_ONCE(app_start_pid);
		if ((long)(now - app_launch_window_start) >= 15000) {
			app_launch_window_start = now;
			app_launch_count = 1;
		} else {
			app_launch_count++;
			if (app_launch_count >= 6) {
				if (cs_last_time != 0 &&
				    (long)(now - cs_last_time) > 75000) {
					reclaim_cs_folio(CS_CONTROLCENTER);
					reclaim_cs_folio(CS_NOTIFICATION);
					app_launch_count = 0;
					app_launch_window_start = now;
					pr_info("mi_mtmr: cs continuous application startup and reclaim all pages\n");
				}
			}
		}
	}
	mutex_unlock(&cs_app_launch_lock);
	return count;
}

static ssize_t controlcenter_pid_show(struct kobject *kobj,
				      struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(ci[CS_CONTROLCENTER].pid));
}

static ssize_t controlcenter_pid_store(struct kobject *kobj,
				       struct kobj_attribute *attr,
				       const char *buf, size_t count)
{
	int val = 0;
	int ret;

	ret = kstrtoint(buf, 10, &val);
	if (ret)
		return ret;
	WRITE_ONCE(ci[CS_CONTROLCENTER].pid, val);
	if (val != 0) {
		cs_last_time = jiffies;
		mod_timer(&ci[CS_CONTROLCENTER].timer, jiffies + 750);
	} else {
		timer_delete(&ci[CS_CONTROLCENTER].timer);
	}
	return count;
}

static ssize_t notification_pid_show(struct kobject *kobj,
				     struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(ci[CS_NOTIFICATION].pid));
}

static ssize_t notification_pid_store(struct kobject *kobj,
				      struct kobj_attribute *attr,
				      const char *buf, size_t count)
{
	int val = 0;
	int ret;

	ret = kstrtoint(buf, 10, &val);
	if (ret)
		return ret;
	WRITE_ONCE(ci[CS_NOTIFICATION].pid, val);
	if (val != 0) {
		cs_last_time = jiffies;
		mod_timer(&ci[CS_NOTIFICATION].timer, jiffies + 750);
	} else {
		timer_delete(&ci[CS_NOTIFICATION].timer);
	}
	return count;
}

static ssize_t folio_info_show(struct kobject *kobj,
			       struct kobj_attribute *attr, char *buf)
{
	int pos = 0;
	int i;

	for (i = 0; i < CS_NR; i++) {
		struct cs_info *cs = &ci[i];
		struct list_head *p;
		unsigned long count = 0;
		unsigned long flags;
		int atomic_count;

		spin_lock_irqsave(&cs->lock, flags);
		list_for_each(p, &cs->list)
			count++;
		atomic_count = cs->count;
		spin_unlock_irqrestore(&cs->lock, flags);
		pos += sysfs_emit_at(buf, pos,
				     "%s: list_pages: %zu atomic_pages: %d\n",
				     cs->name, count, atomic_count);
	}
	return pos;
}

static ssize_t folio_reclaim_store(struct kobject *kobj,
				   struct kobj_attribute *attr,
				   const char *buf, size_t count)
{
	int val = 0;
	int ret;

	ret = kstrtoint(buf, 10, &val);
	if (ret)
		return ret;
	if (val != 0) {
		reclaim_cs_folio(CS_CONTROLCENTER);
		reclaim_cs_folio(CS_NOTIFICATION);
	}
	return count;
}

static struct kobj_attribute cs_app_start_pid_attr =
	__ATTR(app_start_pid, 0644, app_start_pid_show, app_start_pid_store);
static struct kobj_attribute cs_controlcenter_pid_attr =
	__ATTR(controlcenter_pid, 0644, controlcenter_pid_show,
	       controlcenter_pid_store);
static struct kobj_attribute cs_notification_pid_attr =
	__ATTR(notification_pid, 0644, notification_pid_show,
	       notification_pid_store);
static struct kobj_attribute cs_folio_info_attr =
	__ATTR(folio_info, 0444, folio_info_show, NULL);
static struct kobj_attribute cs_folio_reclaim_attr =
	__ATTR(folio_reclaim, 0200, NULL, folio_reclaim_store);

static struct attribute *cs_attrs[] = {
	&cs_app_start_pid_attr.attr,
	&cs_controlcenter_pid_attr.attr,
	&cs_notification_pid_attr.attr,
	&cs_folio_info_attr.attr,
	&cs_folio_reclaim_attr.attr,
	NULL,
};

static const struct attribute_group cs_attr_group = {
	.attrs = cs_attrs,
};

static int init_sysfs(void)
{
	struct kobject *kobj;
	int ret;

	if (!mi_mtmr_kobj)
		return -ENOMEM;
	kobj = kobject_create_and_add("cs", mi_mtmr_kobj);
	if (!kobj)
		return -ENOMEM;
	cs_kobj = kobj;
	ret = sysfs_create_group(kobj, &cs_attr_group);
	if (ret) {
		kobject_put(kobj);
		cs_kobj = NULL;
		return ret;
	}
	cs_sysfs_created = 1;
	return 0;
}

int mi_mtmr_cs_init(void)
{
	int ret;

	if (!READ_ONCE(mi_mtmr_cs_enabled))
		return 0;
	if (mi_mtmr_cs_is_inited)
		return 0;

	ret = mi_mtmr_hooks_init();
	if (ret)
		return ret;

	ci[CS_CONTROLCENTER].name = "controlcenter";
	ci[CS_CONTROLCENTER].max_pages = 4000;
	ci[CS_CONTROLCENTER].timer_func = controlcenter_timer_callback;
	ci[CS_NOTIFICATION].name = "notification";
	ci[CS_NOTIFICATION].max_pages = 3000;
	ci[CS_NOTIFICATION].timer_func = notification_timer_callback;

	init_cs_info();
	ret = register_vendor_hook();
	if (ret) {
		destroy_cs_info();
		pr_err("mi_mtmr: cs register vendor hook failed\n");
		return ret;
	}
	ret = init_sysfs();
	if (ret) {
		unregister_vendor_hook();
		destroy_cs_info();
		pr_err("mi_mtmr: cs sysfs init failed\n");
		return ret;
	}
	mi_mtmr_cs_is_inited = 1;
	pr_info("mi_mtmr: cs init success\n");
	return 0;
}

void mi_mtmr_cs_exit(void)
{
	if (!mi_mtmr_cs_is_inited)
		return;

	unregister_vendor_hook();
	if (cs_sysfs_created && cs_kobj) {
		sysfs_remove_group(cs_kobj, &cs_attr_group);
		kobject_put(cs_kobj);
		cs_kobj = NULL;
		cs_sysfs_created = 0;
	}
	reclaim_cs_folio(CS_CONTROLCENTER);
	reclaim_cs_folio(CS_NOTIFICATION);
	timer_delete_sync(&ci[CS_CONTROLCENTER].timer);
	timer_delete_sync(&ci[CS_NOTIFICATION].timer);
	mi_mtmr_cs_is_inited = 0;
	pr_info("mi_mtmr: cs exit success\n");
}
