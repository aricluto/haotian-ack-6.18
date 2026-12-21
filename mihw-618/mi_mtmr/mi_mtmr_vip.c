// SPDX-License-Identifier: GPL-2.0
/*
 * mi_mtmr: VIP page cache tracking (vippagecache) and top pid/uid table.
 */
#include "mi_mtmr.h"

struct top_uid_info top_uids[5];

static u8 mi_vippagecache_is_inited;
static u8 mi_vippagecache_sysfs_created;
static struct kobject *mi_vippagecache_kobj;

enum page_attr get_folio_attr(struct folio *folio,
			      struct address_space *mapping)
{
	struct inode *inode;
	unsigned int gid, appid;
	int i;

	if (!READ_ONCE(mi_vippagecache_enable))
		return PAGE_OTHERS;
	if (!folio || !mapping || !mapping->host)
		return PAGE_OTHERS;
	if (folio_test_swapbacked(folio))
		return PAGE_OTHERS;

	inode = mapping->host;
	gid = inode->i_gid.val;
	if (gid < 10001)
		return PAGE_FILE_SYSTEM;

	appid = gid % 10000;
	for (i = 0; i < ARRAY_SIZE(top_uids); i++) {
		unsigned int uid = READ_ONCE(top_uids[i].uid);

		if (uid >= 1 && uid % 10000 == appid)
			return inode->i_uid.val != 1000 ?
				PAGE_FILE_FG : PAGE_FILE_VIP;
	}
	return PAGE_FILE_BG;
}

void mi_shrink_folio_list_vip(struct folio *folio, bool dirty, bool writeback,
			      bool *keep)
{
	struct address_space *mapping;

	if (dirty || writeback)
		return;
	if (mi_folio_test_flag(folio, MI_FOLIO_FLAG_VIP))
		return;
	mapping = folio_mapping(folio);
	if (get_folio_attr(folio, mapping) == PAGE_FILE_VIP) {
		mi_folio_set_flag(folio, MI_FOLIO_FLAG_VIP);
		*keep = true;
	}
}

static void mi_vh_filemap_adjust_folio_flags(void *data,
					     struct address_space *mapping,
					     struct folio *folio,
					     pgoff_t index)
{
	if (get_folio_attr(folio, mapping) == PAGE_FILE_VIP)
		folio_set_active(folio);
}

static void mi_vh_mark_folio_accessed(void *data, struct folio *folio)
{
	if (get_folio_attr(folio, folio_mapping(folio)) == PAGE_FILE_VIP)
		mi_folio_test_and_clear_flag(folio, MI_FOLIO_FLAG_VIP);
}

static void mi_vh_folio_skip_activate(void *data, struct folio *folio,
				      bool *skip)
{
	if (get_folio_attr(folio, folio_mapping(folio)) == PAGE_FILE_BG)
		*skip = true;
}

static void mi_vh_page_should_be_protected(void *data, struct folio *folio,
					   unsigned long nr_scanned,
					   s8 priority, int *should_protect)
{
	if (get_folio_attr(folio, folio_mapping(folio)) == PAGE_FILE_VIP &&
	    !mi_folio_test_flag(folio, MI_FOLIO_FLAG_VIP)) {
		mi_folio_set_flag(folio, MI_FOLIO_FLAG_VIP);
		*should_protect = 3;
	}
}

static void mi_vh_folio_trylock_clear_bypass(void *data, struct folio *folio,
					     bool *bypass)
{
	if (get_folio_attr(folio, folio_mapping(folio)) >= PAGE_FILE_BG)
		*bypass = true;
}

static void mi_vh_do_group_exit(void *data, struct task_struct *tsk)
{
	const struct cred *cred;
	uid_t uid;
	int i;

	if (!tsk)
		return;

	rcu_read_lock();
	cred = __task_cred(tsk);
	uid = cred ? cred->uid.val : 0;
	rcu_read_unlock();

	if (tsk->pid != tsk->tgid)
		return;
	if (uid < 10001 || (uid >> 5) > 0x270)
		return;

	for (i = 0; i < ARRAY_SIZE(top_uids); i++) {
		if (READ_ONCE(top_uids[i].pid) == tsk->pid) {
			WRITE_ONCE(top_uids[i].uid, 0);
			WRITE_ONCE(top_uids[i].pid, 0);
			break;
		}
	}
}

bool find_top_pids(int pid)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(top_uids); i++) {
		if (READ_ONCE(top_uids[i].pid) == (unsigned int)pid)
			return true;
	}
	return false;
}

bool is_fg_main_process(void)
{
	unsigned int pid = READ_ONCE(top_uids[0].pid);

	return pid >= 1 && pid == (unsigned int)current->pid;
}

bool is_game_scene(void)
{
	return (int)READ_ONCE(top_uids[3].pid) > 0;
}

static ssize_t ks_top_pid_uid_show(struct kobject *kobj,
				   struct kobj_attribute *attr, char *buf)
{
	int pos = 0;
	int i;

	for (i = 0; i < ARRAY_SIZE(top_uids); i++) {
		pos += sysfs_emit_at(buf, pos, "%d %d\n",
				     (int)READ_ONCE(top_uids[i].pid),
				     (int)READ_ONCE(top_uids[i].uid));
	}
	return pos;
}

static ssize_t ks_top_pid_uid_store(struct kobject *kobj,
				    struct kobj_attribute *attr,
				    const char *buf, size_t count)
{
	char s[32] = {};
	int idx = -1, pid = 0, uid = 0;
	int ret;

	if (count == 0 || count >= sizeof(s))
		return -EINVAL;
	memcpy(s, buf, count);
	s[count] = '\0';

	ret = sscanf(s, "%d %d %d", &idx, &pid, &uid);
	if (ret != 3) {
		pr_err("mi_mtmr: top_uids: invalid format, expect: <idx> <pid> <uid>, got: %s\n",
		       s);
		return -EINVAL;
	}
	if (idx < 0 || idx >= (int)ARRAY_SIZE(top_uids)) {
		pr_err("mi_mtmr: top_uids: invalid index %d (max %d)\n",
		       idx, (int)ARRAY_SIZE(top_uids) - 1);
		return -EINVAL;
	}
	WRITE_ONCE(top_uids[idx].pid, (unsigned int)pid);
	WRITE_ONCE(top_uids[idx].uid, (unsigned int)uid);
	return count;
}

static struct kobj_attribute ks_top_pid_uid_attr =
	__ATTR(top_pid_uid, 0644, ks_top_pid_uid_show, ks_top_pid_uid_store);

static struct attribute *vippagecache_attrs[] = {
	&ks_top_pid_uid_attr.attr,
	NULL,
};

static const struct attribute_group vippagecache_attr_group = {
	.attrs = vippagecache_attrs,
};

static int vippagecache_sysfs_init(void)
{
	struct kobject *kobj;
	int ret;

	if (!mi_mtmr_kobj)
		return -EINVAL;
	kobj = kobject_create_and_add("vippagecache", mi_mtmr_kobj);
	if (!kobj)
		return -ENOMEM;
	mi_vippagecache_kobj = kobj;
	ret = sysfs_create_group(kobj, &vippagecache_attr_group);
	if (ret) {
		kobject_put(kobj);
		mi_vippagecache_kobj = NULL;
		return ret;
	}
	mi_vippagecache_sysfs_created = 1;
	pr_info("mi_mtmr: vippagecache sysfs initialized\n");
	return 0;
}

int mi_vippagecache_init(void)
{
	int ret;

	if (!READ_ONCE(mi_vippagecache_enable))
		return 0;
	if (mi_vippagecache_is_inited)
		return 0;

	ret = mi_mtmr_hooks_init();
	if (ret)
		return ret;

	ret = register_trace_android_vh_do_group_exit(mi_vh_do_group_exit, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "do_group_exit", ret);
		goto err;
	}
	ret = register_trace_android_vh_filemap_adjust_folio_flags(
		mi_vh_filemap_adjust_folio_flags, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "filemap_adjust_folio_flags", ret);
		goto err_exit;
	}
	ret = register_trace_android_vh_mark_folio_accessed(
		mi_vh_mark_folio_accessed, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "mark_folio_accessed", ret);
		goto err_adjust;
	}
	ret = register_trace_android_vh_folio_skip_activate(
		mi_vh_folio_skip_activate, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "folio_skip_activate", ret);
		goto err_mark;
	}
	ret = register_trace_android_vh_page_should_be_protected(
		mi_vh_page_should_be_protected, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "page_should_be_protected", ret);
		goto err_skip;
	}
	ret = register_trace_android_vh_folio_trylock_clear_bypass(
		mi_vh_folio_trylock_clear_bypass, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "folio_trylock_clear_bypass", ret);
		goto err_protect;
	}

	ret = vippagecache_sysfs_init();
	if (ret) {
		pr_err("mi_mtmr: vippagecache hooks init failed: %d\n", ret);
		goto err_trylock;
	}

	mi_vippagecache_is_inited = 1;
	pr_info("mi_mtmr: vippagecache hooks init success\n");
	return 0;

err_trylock:
	unregister_trace_android_vh_folio_trylock_clear_bypass(
		mi_vh_folio_trylock_clear_bypass, NULL);
err_protect:
	unregister_trace_android_vh_page_should_be_protected(
		mi_vh_page_should_be_protected, NULL);
err_skip:
	unregister_trace_android_vh_folio_skip_activate(
		mi_vh_folio_skip_activate, NULL);
err_mark:
	unregister_trace_android_vh_mark_folio_accessed(
		mi_vh_mark_folio_accessed, NULL);
err_adjust:
	unregister_trace_android_vh_filemap_adjust_folio_flags(
		mi_vh_filemap_adjust_folio_flags, NULL);
err_exit:
	unregister_trace_android_vh_do_group_exit(mi_vh_do_group_exit, NULL);
err:
	pr_err("mi_mtmr: vippagecache hooks init failed: %d\n", ret);
	return ret;
}

void mi_vippagecache_exit(void)
{
	if (!mi_vippagecache_is_inited)
		return;

	unregister_trace_android_vh_folio_trylock_clear_bypass(
		mi_vh_folio_trylock_clear_bypass, NULL);
	unregister_trace_android_vh_page_should_be_protected(
		mi_vh_page_should_be_protected, NULL);
	unregister_trace_android_vh_folio_skip_activate(
		mi_vh_folio_skip_activate, NULL);
	unregister_trace_android_vh_mark_folio_accessed(
		mi_vh_mark_folio_accessed, NULL);
	unregister_trace_android_vh_filemap_adjust_folio_flags(
		mi_vh_filemap_adjust_folio_flags, NULL);
	unregister_trace_android_vh_do_group_exit(mi_vh_do_group_exit, NULL);

	if (mi_vippagecache_sysfs_created && mi_vippagecache_kobj) {
		sysfs_remove_group(mi_vippagecache_kobj,
				   &vippagecache_attr_group);
		kobject_put(mi_vippagecache_kobj);
		mi_vippagecache_kobj = NULL;
		mi_vippagecache_sysfs_created = 0;
	}
	mi_vippagecache_is_inited = 0;
	pr_info("mi_mtmr: vippagecache hooks unregistered\n");
}
