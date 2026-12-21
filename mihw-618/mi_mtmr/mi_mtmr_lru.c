// SPDX-License-Identifier: GPL-2.0
/*
 * mi_mtmr: readahead / noncompress / nomap custom LRU subsystems.
 */
#include "mi_mtmr.h"

/* ---------------- readahead LRU ---------------- */

static struct mi_readahead_lru *mi_readahead_lrus[10];
static DEFINE_SPINLOCK(mi_readahead_lru_lock);
static unsigned int global_lru_index = 1;
static unsigned int global_steal_index = 1;
static unsigned int delay_speculative_age;
static unsigned long game_scene_expire_ts;
static struct kobject *mi_readahead_kobj;
static u8 mi_readahead_lru_is_inited;
static u8 mi_readahead_sysfs_created;

bool mi_readahead_list_empty(void)
{
	struct mi_readahead_lru *q = READ_ONCE(mi_readahead_lrus[0]);

	return !q || list_empty(&q->head);
}

static void mi_readahead_lru_free_unused(unsigned int from, unsigned int to)
{
	unsigned int i;

	for (i = from; i < to && i < ARRAY_SIZE(mi_readahead_lrus); i++) {
		kfree(mi_readahead_lrus[i]);
		mi_readahead_lrus[i] = NULL;
	}
}

static int mi_readahead_lru_resize(unsigned int new_count)
{
	unsigned int old_count = READ_ONCE(mi_readahead_lru_count);
	int first_alloc = -1;
	unsigned int i;
	unsigned long flags;

	if (new_count > ARRAY_SIZE(mi_readahead_lrus))
		return -EINVAL;

	for (i = 0; i < new_count; i++) {
		struct mi_readahead_lru *q;

		if (mi_readahead_lrus[i])
			continue;
		q = kzalloc(sizeof(*q), GFP_KERNEL);
		if (!q) {
			if (first_alloc >= 0)
				mi_readahead_lru_free_unused(first_alloc, i);
			return -ENOMEM;
		}
		INIT_LIST_HEAD(&q->head);
		q->age_ts = 0;
		mi_readahead_lrus[i] = q;
		if (first_alloc < 0)
			first_alloc = i;
	}

	spin_lock_irqsave(&mi_readahead_lru_lock, flags);
	if (old_count > new_count) {
		unsigned int end = min(old_count,
				       (unsigned int)ARRAY_SIZE(mi_readahead_lrus));

		for (i = new_count; i < end; i++) {
			struct mi_readahead_lru *q = mi_readahead_lrus[i];

			if (!q)
				continue;
			if (!list_empty(&q->head) && mi_readahead_lrus[0])
				list_splice_init(&q->head,
						 &mi_readahead_lrus[0]->head);
			q->age_ts = 0;
		}
		if (new_count == 0) {
			global_lru_index = 0;
			global_steal_index = 0;
		} else {
			if (global_lru_index >= new_count)
				global_lru_index = new_count - 1;
			if (global_steal_index >= new_count)
				global_steal_index = new_count - 1;
		}
	}
	WRITE_ONCE(mi_readahead_lru_count, new_count);
	spin_unlock_irqrestore(&mi_readahead_lru_lock, flags);

	if (old_count > new_count)
		mi_readahead_lru_free_unused(new_count, old_count);

	if (old_count != new_count)
		pr_info("mi_mtmr: readahead_lru_count changed: %u -> %u\n",
			old_count, new_count);
	return 0;
}

int mi_readahead_lru_add_folio(struct folio *folio)
{
	struct mi_readahead_lru *q, *target;
	unsigned long now, flags, nr_pages, total;
	unsigned int count, idx, next;

	if (!READ_ONCE(mi_readahead_lrus[0]))
		return -EFAULT;

	nr_pages = folio_nr_pages(folio);
	spin_lock_irqsave(&mi_readahead_lru_lock, flags);
	now = jiffies_to_msecs(jiffies);
	count = READ_ONCE(mi_readahead_lru_count);

	if (count >= 2) {
		idx = READ_ONCE(global_lru_index);
		if (idx < 1 || idx >= count) {
			idx = 1;
			WRITE_ONCE(global_lru_index, 1);
		}
		q = mi_readahead_lrus[idx];
		if (q && !list_empty(&q->head) && q->age_ts > now) {
			target = q;
			goto add;
		}
		next = (idx + 1 < count) ? idx + 1 : 1;
		WRITE_ONCE(global_lru_index, next);
		if (next == READ_ONCE(global_steal_index)) {
			unsigned int ns = (next + 1 < count) ? next + 1 : 1;

			WRITE_ONCE(global_steal_index, ns);
		}
		q = mi_readahead_lrus[next];
		if (!q) {
			spin_unlock_irqrestore(&mi_readahead_lru_lock, flags);
			return -EFAULT;
		}
		if (!list_empty(&q->head) && q->age_ts &&
		    q->age_ts <= now && mi_readahead_lrus[0])
			list_splice_init(&q->head, &mi_readahead_lrus[0]->head);
		q->age_ts = now + READ_ONCE(mi_readahead_lru_age_ms);
		target = q;
	} else {
		target = mi_readahead_lrus[0];
		if (!target) {
			spin_unlock_irqrestore(&mi_readahead_lru_lock, flags);
			return -EFAULT;
		}
	}

add:
	list_add(&folio->lru, &target->head);
	spin_unlock_irqrestore(&mi_readahead_lru_lock, flags);

	mi_stat_add(MI_STAT_READAHEAD, (long)nr_pages);
	total = mi_stat_total(MI_STAT_READAHEAD);
	if (total > (unsigned long)atomic_long_read(&nr_readahead_max))
		atomic_long_set(&nr_readahead_max, total);

	if (READ_ONCE(mi_mtmr_trace_enable)) {
		char s[128] = {};

		snprintf(s, sizeof(s), "C|%d|mtmr_ra(MB)|%lu",
			 READ_ONCE(mi_mtmr_kswapd_pid), total >> 8);
		tracing_mark_write(s);
	}
	return 0;
}

int mi_readahead_lru_del_folio(struct folio *folio)
{
	unsigned long flags;
	long nr_pages = (long)folio_nr_pages(folio);

	spin_lock_irqsave(&mi_readahead_lru_lock, flags);
	list_del(&folio->lru);
	spin_unlock_irqrestore(&mi_readahead_lru_lock, flags);
	mi_stat_add(MI_STAT_READAHEAD, -nr_pages);
	return 0;
}

static void mi_vh_readahead_add_folio(void *data, struct folio *folio,
				      struct address_space *mapping)
{
	unsigned long now;

	if (!READ_ONCE(mi_readahead_lru_enable))
		return;
	if (mi_folio_test_flag(folio, MI_FOLIO_FLAG_RA))
		return;
	if (folio_order(folio) != 0)
		return;
	if (folio_test_unevictable(folio))
		return;
	if (mi_stat_total(MI_STAT_READAHEAD) > mi_mtmr_max_target)
		return;

	if (!is_game_scene()) {
		WRITE_ONCE(game_scene_expire_ts, 0);
		goto set_flag;
	}

	now = jiffies_to_msecs(jiffies);
	if (!READ_ONCE(game_scene_expire_ts)) {
		unsigned long expire = 10UL * READ_ONCE(mi_readahead_lru_count) *
				       READ_ONCE(mi_readahead_lru_age_ms) + now;

		WRITE_ONCE(game_scene_expire_ts, expire);
	}
	if (READ_ONCE(game_scene_expire_ts) <= now)
		return;

set_flag:
	mi_folio_set_flag(folio, MI_FOLIO_FLAG_RA);
}

unsigned long shrink_readahead(unsigned long nr_to_scan)
{
	struct mi_readahead_lru *old;
	LIST_HEAD(keep_list);
	LIST_HEAD(reclaim_list);
	struct list_head *pos, *next;
	unsigned long flags, scanned = 0, reclaim_cnt = 0, result = 0;
	unsigned int steal_idx;
	bool have_queue = false;

	if (!nr_to_scan || !READ_ONCE(mi_readahead_lrus[0]))
		return 0;

	old = READ_ONCE(mi_readahead_lrus[0]);
	spin_lock_irqsave(&mi_readahead_lru_lock, flags);
	if (list_empty(&old->head)) {
		unsigned int count = READ_ONCE(mi_readahead_lru_count);
		unsigned int tries;

		steal_idx = READ_ONCE(global_steal_index);
		if (!steal_idx)
			steal_idx = 1;
		if (steal_idx >= count) {
			if (count < 2) {
				spin_unlock_irqrestore(&mi_readahead_lru_lock, flags);
				return 0;
			}
			steal_idx = 1;
		}
		tries = count;
		while (tries--) {
			struct mi_readahead_lru *q = mi_readahead_lrus[steal_idx];

			if (q && !list_empty(&q->head)) {
				have_queue = true;
				break;
			}
			steal_idx = (steal_idx + 1 < count) ? steal_idx + 1 : 1;
		}
		if (!have_queue) {
			spin_unlock_irqrestore(&mi_readahead_lru_lock, flags);
			pr_err("mi_mtmr: Cannot steal from empty queue\n");
			return 0;
		}

		if (mi_abs_long((long)mi_stat_global(MI_STAT_READAHEAD)) <=
		    (long)mi_mtmr_min_target) {
			if (READ_ONCE(delay_speculative_age)) {
				WRITE_ONCE(delay_speculative_age,
					   READ_ONCE(delay_speculative_age) + 1);
				if (READ_ONCE(delay_speculative_age) >= 1000)
					WRITE_ONCE(delay_speculative_age, 0);
				spin_unlock_irqrestore(&mi_readahead_lru_lock, flags);
				return 0;
			}

			{
				unsigned long now = jiffies_to_msecs(jiffies);
				struct mi_readahead_lru *q = mi_readahead_lrus[steal_idx];
				unsigned long est;

				if (!q) {
					spin_unlock_irqrestore(&mi_readahead_lru_lock,
							       flags);
					return 0;
				}
				est = q->age_ts +
				      (unsigned long)READ_ONCE(mi_readahead_lru_age_ms) *
				      READ_ONCE(mi_readahead_lru_count);
				if (est > now) {
					WRITE_ONCE(delay_speculative_age,
						   READ_ONCE(delay_speculative_age) + 1);
					spin_unlock_irqrestore(&mi_readahead_lru_lock,
							       flags);
					return 0;
				}
			}
		}

		{
			struct mi_readahead_lru *q = mi_readahead_lrus[steal_idx];

			if (q) {
				if (!list_empty(&q->head) && mi_readahead_lrus[0])
					list_splice_init(&q->head,
							 &mi_readahead_lrus[0]->head);
				q->age_ts = 0;
			}
			if (steal_idx + 1 < READ_ONCE(mi_readahead_lru_count))
				WRITE_ONCE(global_steal_index, steal_idx + 1);
			else
				WRITE_ONCE(global_steal_index, 1);
		}
	}

	old = mi_readahead_lrus[0];
	if (!old || list_empty(&old->head)) {
		spin_unlock_irqrestore(&mi_readahead_lru_lock, flags);
		return 0;
	}

	list_for_each_safe(pos, next, &old->head) {
		struct folio *folio = list_entry(pos, struct folio, lru);
		unsigned long nr_pages;

		if (!folio_try_get(folio)) {
			if (next == &old->head)
				break;
			continue;
		}
		if (!folio_test_clear_lru(folio)) {
			folio_put(folio);
			break;
		}
		if (!mi_folio_test_and_clear_flag(folio, MI_FOLIO_FLAG_RA)) {
			folio_set_lru(folio);
			folio_put(folio);
			if (next == &old->head)
				break;
			continue;
		}

		list_del(pos);
		nr_pages = folio_nr_pages(folio);
		atomic_long_add(nr_pages, &nr_readahead_sysfs_scanned);
		mi_stat_add(MI_STAT_READAHEAD, -(long)nr_pages);
		scanned++;

		if (folio_mapcount(folio) != 0) {
			list_add(&folio->lru, &keep_list);
		} else {
			list_add(&folio->lru, &reclaim_list);
			reclaim_cnt++;
		}

		if (scanned >= nr_to_scan || next == &old->head)
			break;
	}
	spin_unlock_irqrestore(&mi_readahead_lru_lock, flags);

	if (reclaim_cnt) {
		result = reclaim_pages(&reclaim_list);
		atomic_long_add(result, &nr_reclaim_from_sysfs);
	}

	list_for_each_safe(pos, next, &keep_list) {
		struct folio *folio = list_entry(pos, struct folio, lru);

		list_del_init(pos);
		folio_add_lru(folio);
		folio_put(folio);
	}

	if (READ_ONCE(mi_mtmr_trace_enable)) {
		char s[128] = {};
		unsigned long total = mi_abs_long((long)mi_stat_global(MI_STAT_READAHEAD));

		snprintf(s, sizeof(s), "C|%d|mtmr_ra(MB)|%lu",
			 READ_ONCE(mi_mtmr_kswapd_pid), total >> 8);
		tracing_mark_write(s);
	}
	return result;
}

/* ---------------- noncompress LRU ---------------- */

static LIST_HEAD(noncompress_lru);
static DEFINE_SPINLOCK(noncompress_lru_lock);
static u8 mi_noncompress_lru_is_inited;
static struct kobject *mi_mtmr_noncompress_kobj;
static u8 mi_noncompress_sysfs_created;

void mi_noncompress_lru_add_folio(struct folio *folio)
{
	unsigned long flags, total;

	spin_lock_irqsave(&noncompress_lru_lock, flags);
	list_add_tail(&folio->lru, &noncompress_lru);
	spin_unlock_irqrestore(&noncompress_lru_lock, flags);

	mi_stat_add(MI_STAT_NONCOMPRESS, 1);
	total = mi_stat_total(MI_STAT_NONCOMPRESS);
	if (total > (unsigned long)atomic_long_read(&nr_noncompress_max))
		atomic_long_set(&nr_noncompress_max, total);
}

void mi_noncompress_lru_del_folio(struct folio *folio)
{
	unsigned long flags;

	spin_lock_irqsave(&noncompress_lru_lock, flags);
	list_del(&folio->lru);
	spin_unlock_irqrestore(&noncompress_lru_lock, flags);
	mi_stat_add(MI_STAT_NONCOMPRESS, -1);
}

void mi_noncompress_add_folio(struct folio *folio)
{
	struct folio *head;
	unsigned long flags, total;

	if (!folio)
		return;
	head = page_folio(&folio->page);
	if (folio_order(head) != 0)
		return;
	if (folio_test_unevictable(head))
		return;
	if (mi_folio_test_flag(head, MI_FOLIO_FLAG_NC))
		return;
	if (!folio_isolate_lru(head))
		return;
	spin_lock_irqsave(&noncompress_lru_lock, flags);
	folio_set_lru(head);
	mi_folio_set_flag(head, MI_FOLIO_FLAG_NC);
	list_add_tail(&head->lru, &noncompress_lru);
	spin_unlock_irqrestore(&noncompress_lru_lock, flags);
	mi_stat_add(MI_STAT_NONCOMPRESS, 1);
	total = mi_stat_total(MI_STAT_NONCOMPRESS);
	if (total > (unsigned long)atomic_long_read(&nr_noncompress_max))
		atomic_long_set(&nr_noncompress_max, total);
	folio_put(head);
}
EXPORT_SYMBOL_GPL(mi_noncompress_add_folio);

static void mi_vh_do_swap_page(void *data, struct folio *folio, pte_t *pte,
			       struct vm_fault *vmf, swp_entry_t entry)
{
	pteval_t val;

	if (!folio || !pte || !mi_folio_test_flag(folio, MI_FOLIO_FLAG_NC))
		return;
	val = pte_val(*pte);
	if (val & PTE_WRITE) {
		if ((val & (PTE_WRITE | PTE_RDONLY)) == PTE_WRITE)
			val |= PTE_DIRTY;
		val &= ~(PTE_WRITE | PTE_RDONLY);
		val |= PTE_RDONLY;
		*pte = __pte(val);
	}
}

static void mi_vh_do_wp_page(void *data, struct folio *folio)
{
	unsigned long flags;

	if (!folio || !mi_folio_test_flag(folio, MI_FOLIO_FLAG_NC))
		return;
	if (!folio_try_get(folio))
		return;
	if (!folio_test_clear_lru(folio)) {
		folio_put(folio);
		return;
	}
	spin_lock_irqsave(&noncompress_lru_lock, flags);
	if (!mi_folio_test_and_clear_flag(folio, MI_FOLIO_FLAG_NC)) {
		folio_set_lru(folio);
		spin_unlock_irqrestore(&noncompress_lru_lock, flags);
		folio_put(folio);
		return;
	}
	list_del(&folio->lru);
	spin_unlock_irqrestore(&noncompress_lru_lock, flags);

	mi_stat_add(MI_STAT_NONCOMPRESS, -1);
	folio_add_lru(folio);
	folio_put(folio);
	atomic_long_inc(&nr_noncompress_wp);
}

/* ---------------- nomap LRU ---------------- */

static LIST_HEAD(nomap_list);
static DEFINE_SPINLOCK(nomap_lock);
static u8 mi_nomap_lru_is_inited;
static struct kobject *mi_mtmr_nomap_kobj;
static u8 mi_nomap_sysfs_created;

static void nomap_list_add(struct folio *folio)
{
	unsigned long flags, total;

	spin_lock_irqsave(&nomap_lock, flags);
	list_add_tail(&folio->lru, &nomap_list);
	spin_unlock_irqrestore(&nomap_lock, flags);

	mi_stat_add(MI_STAT_NOMAP, 1);
	total = mi_stat_total(MI_STAT_NOMAP);
	if (total > (unsigned long)atomic_long_read(&nr_nomap_max))
		atomic_long_set(&nr_nomap_max, total);

	if (READ_ONCE(mi_mtmr_trace_enable)) {
		char s[128] = {};

		snprintf(s, sizeof(s), "C|%d|mtmr_nomap(MB)|%lu",
			 READ_ONCE(mi_mtmr_kswapd_pid), total >> 8);
		tracing_mark_write(s);
	}
	if (total > 2 * mi_mtmr_min_target)
		mi_mtmr_kswapd_wakeup_now(MI_MTMR_WAKEUP_THRESHOLD);
}

void mi_nomap_lru_add_folio(struct folio *folio)
{
	nomap_list_add(folio);
}

void mi_nomap_lru_del_folio(struct folio *folio)
{
	unsigned long flags;

	spin_lock_irqsave(&nomap_lock, flags);
	list_del(&folio->lru);
	spin_unlock_irqrestore(&nomap_lock, flags);
	mi_stat_add(MI_STAT_NOMAP, -1);
}

static void mi_vh_folio_remove_rmap(void *data, struct folio *folio,
				    struct page *page, int nr_pages, int level)
{
	unsigned long flags, total;

	if (folio_mapcount(folio) != 0)
		return;
	if (folio_test_swapbacked(folio))
		return;
	if (folio_order(folio) != 0)
		return;
	if (folio_test_unevictable(folio))
		return;
	if (!mi_memcg_ctrl_allows(folio))
		return;
	if (folio_test_workingset(folio) || folio_test_active(folio))
		return;
	if (mi_folio_test_flag(folio, MI_FOLIO_FLAG_NOMAP))
		return;
	if (!folio_isolate_lru(folio))
		return;

	spin_lock_irqsave(&nomap_lock, flags);
	folio_set_lru(folio);
	mi_folio_set_flag(folio, MI_FOLIO_FLAG_NOMAP);
	list_add_tail(&folio->lru, &nomap_list);
	spin_unlock_irqrestore(&nomap_lock, flags);

	mi_stat_add(MI_STAT_NOMAP, 1);
	total = mi_stat_total(MI_STAT_NOMAP);
	if (total > (unsigned long)atomic_long_read(&nr_nomap_max))
		atomic_long_set(&nr_nomap_max, total);
	if (READ_ONCE(mi_mtmr_trace_enable)) {
		char s[128] = {};

		snprintf(s, sizeof(s), "C|%d|mtmr_nomap(MB)|%lu",
			 READ_ONCE(mi_mtmr_kswapd_pid), total >> 8);
		tracing_mark_write(s);
	}
	if (total > 2 * mi_mtmr_min_target)
		mi_mtmr_kswapd_wakeup_now(MI_MTMR_WAKEUP_THRESHOLD);
	folio_put(folio);
}

static void mi_vh_folio_add_file_rmap(void *data, struct folio *folio,
				      struct page *page, int nr_pages, int level)
{
	unsigned long flags;

	if (!mi_folio_test_flag(folio, MI_FOLIO_FLAG_NOMAP))
		return;
	if (!folio_try_get(folio))
		return;
	if (!folio_test_clear_lru(folio)) {
		folio_put(folio);
		return;
	}
	spin_lock_irqsave(&nomap_lock, flags);
	if (!mi_folio_test_and_clear_flag(folio, MI_FOLIO_FLAG_NOMAP)) {
		folio_set_lru(folio);
		spin_unlock_irqrestore(&nomap_lock, flags);
		folio_put(folio);
		return;
	}
	list_del(&folio->lru);
	spin_unlock_irqrestore(&nomap_lock, flags);

	mi_stat_add(MI_STAT_NOMAP, -1);
	folio_add_lru(folio);
	folio_put(folio);
}

unsigned long shrink_nomap(unsigned long nr_to_scan)
{
	LIST_HEAD(keep_list);
	LIST_HEAD(reclaim_list);
	struct list_head *pos, *next;
	unsigned long flags, scanned = 0, reclaim_cnt = 0, result = 0;
	unsigned long inlist;

	if (!nr_to_scan)
		return 0;

	inlist = mi_stat_total(MI_STAT_NOMAP);
	spin_lock_irqsave(&nomap_lock, flags);
	if (!list_empty(&nomap_list)) {
		list_for_each_safe(pos, next, &nomap_list) {
			struct folio *folio = list_entry(pos, struct folio, lru);

			if (!folio_try_get(folio)) {
				if (next == &nomap_list)
					break;
				continue;
			}
			if (!folio_test_clear_lru(folio)) {
				folio_put(folio);
				break;
			}
			if (!mi_folio_test_and_clear_flag(folio, MI_FOLIO_FLAG_NOMAP)) {
				folio_set_lru(folio);
				folio_put(folio);
				if (next == &nomap_list)
					break;
				continue;
			}
			list_del(pos);
			scanned++;
			if (folio_mapcount(folio) != 0) {
				list_add(&folio->lru, &keep_list);
			} else {
				list_add(&folio->lru, &reclaim_list);
				reclaim_cnt++;
			}
			if (scanned >= nr_to_scan || next == &nomap_list)
				break;
		}
	}
	mi_stat_add(MI_STAT_NOMAP, -(long)scanned);
	spin_unlock_irqrestore(&nomap_lock, flags);

	if (reclaim_cnt) {
		result = reclaim_pages(&reclaim_list);
		atomic_long_inc(&nomap_shrink_call_count);
		atomic_long_add(inlist, &nomap_shrink_inlist_sum);
		atomic_long_add(nr_to_scan, &nomap_shrink_nr_to_scan_sum);
		atomic_long_add(result, &nomap_shrink_reclaimed_sum);
		atomic_long_add(reclaim_cnt - result, &nomap_shrink_failed_sum);
	} else {
		pr_info("mi_mtmr: shrink_nomap: no pages isolated, nr_inlist=%ld\n",
			(long)mi_stat_total(MI_STAT_NOMAP));
		result = 0;
	}

	list_for_each_safe(pos, next, &keep_list) {
		struct folio *folio = list_entry(pos, struct folio, lru);

		list_del_init(pos);
		folio_add_lru(folio);
		folio_put(folio);
	}

	if (READ_ONCE(mi_mtmr_trace_enable)) {
		char s[128] = {};
		unsigned long total = mi_abs_long((long)mi_stat_global(MI_STAT_NOMAP));

		snprintf(s, sizeof(s), "C|%d|mtmr_nomap(MB)|%lu",
			 READ_ONCE(mi_mtmr_kswapd_pid), total >> 8);
		tracing_mark_write(s);
	}
	return result;
}
EXPORT_SYMBOL_GPL(shrink_nomap);

/* ---------------- sysfs ---------------- */

static ssize_t ra_count_show(struct kobject *kobj, struct kobj_attribute *attr,
			     char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(mi_readahead_lru_count));
}

static ssize_t ra_count_store(struct kobject *kobj, struct kobj_attribute *attr,
			      const char *buf, size_t count)
{
	unsigned int v = 0;
	int ret;

	ret = kstrtouint(buf, 0, &v);
	if (ret)
		return ret;
	if (v < 1 || v > 10)
		return -EINVAL;
	ret = mi_readahead_lru_resize(v);
	if (ret)
		return ret;
	return count;
}

static ssize_t ra_age_ms_show(struct kobject *kobj, struct kobj_attribute *attr,
			      char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(mi_readahead_lru_age_ms));
}

static ssize_t ra_age_ms_store(struct kobject *kobj, struct kobj_attribute *attr,
			       const char *buf, size_t count)
{
	unsigned int v = 0;
	int ret;

	ret = kstrtouint(buf, 0, &v);
	if (ret)
		return ret;
	if (v < 100 || v > 60000)
		return -EINVAL;
	WRITE_ONCE(mi_readahead_lru_age_ms, v);
	pr_info("mi_mtmr: readahead_lru_age_ms changed: %u -> %u\n", v, v);
	return count;
}

static ssize_t ra_stats_show(struct kobject *kobj, struct kobj_attribute *attr,
			     char *buf)
{
	unsigned long flags;
	int pos;
	unsigned int count, i;

	spin_lock_irqsave(&mi_readahead_lru_lock, flags);
	pos = sysfs_emit_at(buf, 0, "Configured: %u (max=%u)\n",
			    READ_ONCE(mi_readahead_lru_count), 10);
	count = READ_ONCE(mi_readahead_lru_count);
	if (count && mi_readahead_lrus[0]) {
		pos += sysfs_emit_at(buf, pos, "Queue %d [OLD]: age_ts=%lu\n",
				     0, READ_ONCE(mi_readahead_lrus[0]->age_ts));
	}
	for (i = 1; i < count && i < ARRAY_SIZE(mi_readahead_lrus); i++) {
		struct mi_readahead_lru *q = mi_readahead_lrus[i];

		if (!q)
			continue;
		pos += sysfs_emit_at(buf, pos, "Queue %d: age_ts=%lu %s\n",
				     i, READ_ONCE(q->age_ts),
				     q->age_ts == 0 ? "(idle)" : "");
	}
	spin_unlock_irqrestore(&mi_readahead_lru_lock, flags);

	pos += sysfs_emit_at(buf, pos, "\nTotal: %lu pages\n",
			     mi_stat_total(MI_STAT_READAHEAD));
	pos += sysfs_emit_at(buf, pos, "\nShrink:\n");
	pos += sysfs_emit_at(buf, pos, "  reclaim_sysfs: %lu\n",
			     (unsigned long)atomic_long_read(&nr_reclaim_from_sysfs));
	pos += sysfs_emit_at(buf, pos, "  scan_sysfs: %lu\n",
			     (unsigned long)atomic_long_read(&nr_readahead_sysfs_scanned));
	pos += sysfs_emit_at(buf, pos, "  reclaim_when_kswapd: %lu\n",
			     (unsigned long)atomic_long_read(&nr_readahead_kswapd_reclaimed));
	return pos;
}

static ssize_t ra_pages_show(struct kobject *kobj, struct kobj_attribute *attr,
			     char *buf)
{
	return sysfs_emit(buf, "%lu\n", mi_stat_total(MI_STAT_READAHEAD));
}

static ssize_t ra_reclaim_show(struct kobject *kobj, struct kobj_attribute *attr,
			       char *buf)
{
	return sysfs_emit(buf, "%lu\n",
			  (unsigned long)atomic_long_read(&nr_readahead_reclaimed));
}

static ssize_t ra_reclaim_store(struct kobject *kobj, struct kobj_attribute *attr,
				const char *buf, size_t count)
{
	unsigned int nr = 0;
	unsigned long total = 0;
	unsigned int chunks = 0;
	int ret;

	ret = kstrtouint(buf, 0, &nr);
	if (ret)
		return ret;
	while (nr) {
		unsigned long n = min_t(unsigned int, nr, 512);
		unsigned long r;

		if (mi_mtmr_is_in_cooldown())
			break;
		r = shrink_readahead(n);
		if (!r)
			break;
		chunks++;
		total += r;
		nr -= n;
	}
	atomic_long_set(&nr_readahead_reclaimed, total);

	{
		char s[128] = {};

		snprintf(s, sizeof(s), "I|%d|MTMR 01: %lu/%u %lu\n",
			 __task_pid_nr_ns(current, PIDTYPE_TGID, NULL),
			 total, chunks << 9, mi_stat_total(MI_STAT_READAHEAD));
		tracing_mark_write(s);
	}
	return count;
}

static ssize_t nc_ratio_show(struct kobject *kobj, struct kobj_attribute *attr,
			     char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(noncompress_ratio));
}

static ssize_t nc_ratio_store(struct kobject *kobj, struct kobj_attribute *attr,
			      const char *buf, size_t count)
{
	unsigned int v = 0;
	int ret;

	ret = kstrtouint(buf, 0, &v);
	if (ret)
		return ret;
	if (v < 1 || v > 100)
		return -EINVAL;
	WRITE_ONCE(noncompress_ratio, v);
	pr_info("mi_mtmr: noncompress ratio set to %u\n", v);
	return count;
}

static ssize_t nc_pages_show(struct kobject *kobj, struct kobj_attribute *attr,
			     char *buf)
{
	return sysfs_emit(buf, "%lu\n", mi_stat_total(MI_STAT_NONCOMPRESS));
}

static ssize_t nc_stats_show(struct kobject *kobj, struct kobj_attribute *attr,
			     char *buf)
{
	int pos;

	pos = sysfs_emit_at(buf, 0, "Total: %lu pages\n",
			    mi_stat_total(MI_STAT_NONCOMPRESS));
	pos += sysfs_emit_at(buf, pos, "Write-protected: %lu\n",
			     (unsigned long)atomic_long_read(&nr_noncompress_wp));
	return pos;
}

static ssize_t nomap_cnt_show(struct kobject *kobj, struct kobj_attribute *attr,
			      char *buf)
{
	return sysfs_emit(buf, "%lu\n", mi_stat_total(MI_STAT_NOMAP));
}

static ssize_t nomap_reclaim_show(struct kobject *kobj,
				  struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%lu\n",
			  (unsigned long)atomic_long_read(&nr_nomap_reclaimed));
}

static ssize_t nomap_reclaim_store(struct kobject *kobj,
				   struct kobj_attribute *attr,
				   const char *buf, size_t count)
{
	unsigned int nr = 0;
	unsigned long total = 0;
	unsigned int chunks = 0;
	int ret;

	ret = kstrtouint(buf, 0, &nr);
	if (ret)
		return ret;
	while (nr) {
		unsigned long n = min_t(unsigned int, nr, 512);
		unsigned long r = shrink_nomap(n);

		if (!r)
			break;
		chunks++;
		total += r;
		nr -= n;
	}
	atomic_long_set(&nr_nomap_reclaimed, total);
	{
		char s[128] = {};

		snprintf(s, sizeof(s), "I|%d|MTMR 02: %lu/%u %lu\n",
			 __task_pid_nr_ns(current, PIDTYPE_TGID, NULL),
			 total, chunks << 9, mi_stat_total(MI_STAT_NOMAP));
		tracing_mark_write(s);
	}
	return count;
}

static ssize_t nomap_stats_show(struct kobject *kobj,
				struct kobj_attribute *attr, char *buf)
{
	unsigned long calls = (unsigned long)atomic_long_read(&nomap_shrink_call_count);
	unsigned long inlist = (unsigned long)atomic_long_read(&nomap_shrink_inlist_sum);
	unsigned long nr_scan = (unsigned long)atomic_long_read(&nomap_shrink_nr_to_scan_sum);
	unsigned long reclaimed = (unsigned long)atomic_long_read(&nomap_shrink_reclaimed_sum);
	unsigned long failed = (unsigned long)atomic_long_read(&nomap_shrink_failed_sum);
	int pos;

	pos = sysfs_emit_at(buf, 0, "nomap shrink statistics:\n");
	pos += sysfs_emit_at(buf, pos, "  call_count:         %lu\n", calls);
	if (calls) {
		pos += sysfs_emit_at(buf, pos, "  avg_nr_inlist:      %lu\n", inlist / calls);
		pos += sysfs_emit_at(buf, pos, "  avg_nr_to_scan:     %lu\n", nr_scan / calls);
		pos += sysfs_emit_at(buf, pos, "  avg_reclaimed:      %lu\n", reclaimed / calls);
		pos += sysfs_emit_at(buf, pos, "  avg_failed:         %lu\n", failed / calls);
	}
	pos += sysfs_emit_at(buf, pos, "  total_inlist_sum:   %lu\n", inlist);
	pos += sysfs_emit_at(buf, pos, "  total_nr_to_scan:   %lu\n", nr_scan);
	pos += sysfs_emit_at(buf, pos, "  total_reclaimed:    %lu\n", reclaimed);
	pos += sysfs_emit_at(buf, pos, "  total_failed:       %lu\n", failed);
	return pos;
}

static struct kobj_attribute ra_count_attr =
	__ATTR(count, 0644, ra_count_show, ra_count_store);
static struct kobj_attribute ra_age_ms_attr =
	__ATTR(age_ms, 0644, ra_age_ms_show, ra_age_ms_store);
static struct kobj_attribute ra_stats_attr =
	__ATTR(stats, 0444, ra_stats_show, NULL);
static struct kobj_attribute ra_pages_attr =
	__ATTR(pages, 0444, ra_pages_show, NULL);
static struct kobj_attribute ra_reclaim_attr =
	__ATTR(reclaim, 0644, ra_reclaim_show, ra_reclaim_store);

static struct attribute *readahead_attrs[] = {
	&ra_count_attr.attr,
	&ra_age_ms_attr.attr,
	&ra_stats_attr.attr,
	&ra_pages_attr.attr,
	&ra_reclaim_attr.attr,
	NULL,
};

static const struct attribute_group readahead_attr_group = {
	.attrs = readahead_attrs,
};

static struct kobj_attribute nc_ratio_attr =
	__ATTR(ratio, 0644, nc_ratio_show, nc_ratio_store);
static struct kobj_attribute nc_pages_attr =
	__ATTR(pages, 0444, nc_pages_show, NULL);
static struct kobj_attribute nc_stats_attr =
	__ATTR(stats, 0444, nc_stats_show, NULL);

static struct attribute *noncompress_attrs[] = {
	&nc_ratio_attr.attr,
	&nc_pages_attr.attr,
	&nc_stats_attr.attr,
	NULL,
};

static const struct attribute_group noncompress_attr_group = {
	.attrs = noncompress_attrs,
};

static struct kobj_attribute nomap_cnt_attr =
	__ATTR(cnt, 0644, nomap_cnt_show, NULL);
static struct kobj_attribute nomap_reclaim_attr =
	__ATTR(reclaim, 0644, nomap_reclaim_show, nomap_reclaim_store);
static struct kobj_attribute nomap_stats_attr =
	__ATTR(stat, 0644, nomap_stats_show, NULL);

static struct attribute *nomap_attrs[] = {
	&nomap_cnt_attr.attr,
	&nomap_reclaim_attr.attr,
	&nomap_stats_attr.attr,
	NULL,
};

static const struct attribute_group nomap_attr_group = {
	.attrs = nomap_attrs,
};

static int mi_readahead_sysfs_init(void)
{
	struct kobject *kobj;
	int ret;

	if (!mi_mtmr_kobj)
		return -EINVAL;
	kobj = kobject_create_and_add("readahead", mi_mtmr_kobj);
	if (!kobj)
		return -ENOMEM;
	mi_readahead_kobj = kobj;
	ret = sysfs_create_group(kobj, &readahead_attr_group);
	if (ret) {
		kobject_put(kobj);
		mi_readahead_kobj = NULL;
		return ret;
	}
	mi_readahead_sysfs_created = 1;
	pr_info("mi_mtmr: readahead sysfs initialized\n");
	return 0;
}

static int mi_noncompress_sysfs_init(void)
{
	struct kobject *kobj;
	int ret;

	if (!mi_mtmr_kobj)
		return -EINVAL;
	kobj = kobject_create_and_add("noncompress", mi_mtmr_kobj);
	if (!kobj)
		return -ENOMEM;
	mi_mtmr_noncompress_kobj = kobj;
	ret = sysfs_create_group(kobj, &noncompress_attr_group);
	if (ret) {
		kobject_put(kobj);
		mi_mtmr_noncompress_kobj = NULL;
		return ret;
	}
	mi_noncompress_sysfs_created = 1;
	pr_info("mi_mtmr: noncompress sysfs initialized\n");
	return 0;
}

static int mi_nomap_sysfs_init(void)
{
	struct kobject *kobj;
	int ret;

	if (!mi_mtmr_kobj)
		return -EINVAL;
	kobj = kobject_create_and_add("nomap", mi_mtmr_kobj);
	if (!kobj)
		return -ENOMEM;
	mi_mtmr_nomap_kobj = kobj;
	ret = sysfs_create_group(kobj, &nomap_attr_group);
	if (ret) {
		kobject_put(kobj);
		mi_mtmr_nomap_kobj = NULL;
		return ret;
	}
	mi_nomap_sysfs_created = 1;
	pr_info("mi_mtmr: nomap sysfs initialized\n");
	return 0;
}

/* ---------------- init / exit ---------------- */

int mi_readahead_lru_init(void)
{
	int ret;

	if (!READ_ONCE(mi_readahead_lru_enable))
		return 0;
	if (mi_readahead_lru_is_inited)
		return 0;

	ret = mi_mtmr_hooks_init();
	if (ret)
		return ret;

	pr_info("mi_mtmr: Initializing readahead LRU array (%u entries)...\n",
		READ_ONCE(mi_readahead_lru_count));
	ret = mi_readahead_lru_resize(READ_ONCE(mi_readahead_lru_count));
	if (ret)
		return ret;

	ret = register_trace_android_vh_readahead_add_folio(mi_vh_readahead_add_folio, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "readahead_add_folio", ret);
		mi_readahead_lru_resize(0);
		return ret;
	}
	ret = mi_readahead_sysfs_init();
	if (ret) {
		pr_err("mi_mtmr: Failed to create readahead sysfs: %d\n", ret);
		unregister_trace_android_vh_readahead_add_folio(mi_vh_readahead_add_folio, NULL);
		mi_readahead_lru_resize(0);
		return ret;
	}

	mi_mtmr_reclaim_init();
	mi_readahead_lru_is_inited = 1;
	pr_info("mi_mtmr: Readahead hooks registered successfully\n");
	return 0;
}

void mi_readahead_lru_exit(void)
{
	LIST_HEAD(tmp);
	struct list_head *pos, *next;
	unsigned long flags, pages = 0;
	unsigned int i;

	if (!mi_readahead_lru_is_inited)
		return;

	unregister_trace_android_vh_readahead_add_folio(mi_vh_readahead_add_folio, NULL);
	if (mi_readahead_sysfs_created && mi_readahead_kobj) {
		sysfs_remove_group(mi_readahead_kobj, &readahead_attr_group);
		kobject_put(mi_readahead_kobj);
		mi_readahead_kobj = NULL;
		mi_readahead_sysfs_created = 0;
	}

	spin_lock_irqsave(&mi_readahead_lru_lock, flags);
	for (i = 0; i < ARRAY_SIZE(mi_readahead_lrus); i++) {
		struct mi_readahead_lru *q = mi_readahead_lrus[i];

		if (!q)
			continue;
		list_for_each_safe(pos, next, &q->head) {
			struct folio *folio = list_entry(pos, struct folio, lru);

			list_del_init(pos);
			if (!folio_try_get(folio))
				continue;
			if (folio_test_clear_lru(folio)) {
				mi_folio_clear_flag(folio, MI_FOLIO_FLAG_RA);
				list_add_tail(pos, &tmp);
				pages += folio_nr_pages(folio);
			} else {
				mi_folio_clear_flag(folio, MI_FOLIO_FLAG_RA);
				folio_put(folio);
			}
		}
		q->age_ts = 0;
	}
	mi_stat_reset(MI_STAT_READAHEAD);
	WRITE_ONCE(mi_readahead_lru_count, 0);
	WRITE_ONCE(global_lru_index, 0);
	WRITE_ONCE(global_steal_index, 0);
	spin_unlock_irqrestore(&mi_readahead_lru_lock, flags);

	list_for_each_safe(pos, next, &tmp) {
		struct folio *folio = list_entry(pos, struct folio, lru);

		list_del_init(pos);
		folio_add_lru(folio);
		folio_put(folio);
	}
	spin_lock_irqsave(&mi_readahead_lru_lock, flags);
	mi_readahead_lru_free_unused(0, ARRAY_SIZE(mi_readahead_lrus));
	spin_unlock_irqrestore(&mi_readahead_lru_lock, flags);
	if (pages)
		pr_info("mi_mtmr: Cleaning up %lu folios from readahead LRU\n", pages);
	mi_readahead_lru_is_inited = 0;
}

int mi_noncompress_lru_init(void)
{
	int ret;

	if (!READ_ONCE(noncompress_lru_enable))
		return 0;
	if (mi_noncompress_lru_is_inited)
		return 0;

	ret = mi_mtmr_hooks_init();
	if (ret)
		return ret;

	ret = register_trace_android_vh_do_swap_page(mi_vh_do_swap_page, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "do_swap_page", ret);
		goto err;
	}
	ret = register_trace_android_vh_do_wp_page(mi_vh_do_wp_page, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "do_wp_page", ret);
		goto err_swap;
	}
	ret = mi_noncompress_sysfs_init();
	if (ret) {
		pr_err("mi_mtmr: Failed to create noncompress sysfs: %d\n", ret);
		goto err_wp;
	}
	mi_noncompress_lru_is_inited = 1;
	pr_info("mi_mtmr: Noncompress hooks registered successfully\n");
	return 0;

err_wp:
	unregister_trace_android_vh_do_wp_page(mi_vh_do_wp_page, NULL);
err_swap:
	unregister_trace_android_vh_do_swap_page(mi_vh_do_swap_page, NULL);
err:
	pr_err("mi_mtmr: Failed to register noncompress hooks: %d\n", ret);
	return ret;
}

void mi_noncompress_lru_exit(void)
{
	LIST_HEAD(tmp);
	struct list_head *pos, *next;
	unsigned long flags, pages = 0;

	if (!mi_noncompress_lru_is_inited)
		return;

	unregister_trace_android_vh_do_wp_page(mi_vh_do_wp_page, NULL);
	unregister_trace_android_vh_do_swap_page(mi_vh_do_swap_page, NULL);
	if (mi_noncompress_sysfs_created && mi_mtmr_noncompress_kobj) {
		sysfs_remove_group(mi_mtmr_noncompress_kobj, &noncompress_attr_group);
		kobject_put(mi_mtmr_noncompress_kobj);
		mi_mtmr_noncompress_kobj = NULL;
		mi_noncompress_sysfs_created = 0;
	}

	spin_lock_irqsave(&noncompress_lru_lock, flags);
	list_for_each_safe(pos, next, &noncompress_lru) {
		struct folio *folio = list_entry(pos, struct folio, lru);

		list_del_init(pos);
		if (!folio_try_get(folio))
			continue;
		if (folio_test_clear_lru(folio)) {
			mi_folio_clear_flag(folio, MI_FOLIO_FLAG_NC);
			list_add_tail(pos, &tmp);
			pages++;
		} else {
			mi_folio_clear_flag(folio, MI_FOLIO_FLAG_NC);
			folio_put(folio);
		}
	}
	mi_stat_reset(MI_STAT_NONCOMPRESS);
	spin_unlock_irqrestore(&noncompress_lru_lock, flags);

	list_for_each_safe(pos, next, &tmp) {
		struct folio *folio = list_entry(pos, struct folio, lru);

		list_del_init(pos);
		folio_add_lru(folio);
		folio_put(folio);
	}
	if (pages)
		pr_info("mi_mtmr: Cleaning up %lu folios from noncompress LRU\n",
			pages);
	mi_noncompress_lru_is_inited = 0;
}

int mi_nomap_lru_init(void)
{
	int ret;

	if (!READ_ONCE(mi_nomap_lru_enable))
		return 0;
	if (mi_nomap_lru_is_inited)
		return 0;

	ret = mi_mtmr_hooks_init();
	if (ret)
		return ret;

	pr_info("mi_mtmr: Initializing nomap LRU...\n");
	ret = register_trace_android_vh_folio_remove_rmap(mi_vh_folio_remove_rmap, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "folio_remove_rmap", ret);
		goto err;
	}
	ret = register_trace_android_vh_folio_add_file_rmap(mi_vh_folio_add_file_rmap, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "folio_add_file_rmap", ret);
		goto err_rmap;
	}
	ret = mi_nomap_sysfs_init();
	if (ret) {
		pr_err("mi_mtmr: Failed to create nomap sysfs: %d\n", ret);
		goto err_add;
	}
	mi_mtmr_reclaim_init();
	mi_nomap_lru_is_inited = 1;
	pr_info("mi_mtmr: Nomap LRU initialized successfully\n");
	return 0;

err_add:
	unregister_trace_android_vh_folio_add_file_rmap(mi_vh_folio_add_file_rmap, NULL);
err_rmap:
	unregister_trace_android_vh_folio_remove_rmap(mi_vh_folio_remove_rmap, NULL);
err:
	pr_err("mi_mtmr: Failed to register nomap hooks: %d\n", ret);
	return ret;
}

void mi_nomap_lru_exit(void)
{
	LIST_HEAD(tmp);
	struct list_head *pos, *next;
	unsigned long flags, pages = 0;

	if (!mi_nomap_lru_is_inited)
		return;

	unregister_trace_android_vh_folio_add_file_rmap(mi_vh_folio_add_file_rmap, NULL);
	unregister_trace_android_vh_folio_remove_rmap(mi_vh_folio_remove_rmap, NULL);
	if (mi_nomap_sysfs_created && mi_mtmr_nomap_kobj) {
		sysfs_remove_group(mi_mtmr_nomap_kobj, &nomap_attr_group);
		kobject_put(mi_mtmr_nomap_kobj);
		mi_mtmr_nomap_kobj = NULL;
		mi_nomap_sysfs_created = 0;
	}

	spin_lock_irqsave(&nomap_lock, flags);
	list_for_each_safe(pos, next, &nomap_list) {
		struct folio *folio = list_entry(pos, struct folio, lru);

		list_del_init(pos);
		if (!folio_try_get(folio))
			continue;
		if (folio_test_clear_lru(folio)) {
			mi_folio_clear_flag(folio, MI_FOLIO_FLAG_NOMAP);
			list_add_tail(pos, &tmp);
			pages++;
		} else {
			mi_folio_clear_flag(folio, MI_FOLIO_FLAG_NOMAP);
			folio_put(folio);
		}
	}
	mi_stat_reset(MI_STAT_NOMAP);
	spin_unlock_irqrestore(&nomap_lock, flags);

	list_for_each_safe(pos, next, &tmp) {
		struct folio *folio = list_entry(pos, struct folio, lru);

		list_del_init(pos);
		folio_add_lru(folio);
		folio_put(folio);
	}
	if (pages)
		pr_info("mi_mtmr: Cleaning up %lu folios from nomap LRU\n", pages);
	pr_info("mi_mtmr: Nomap LRU exit complete\n");
	mi_nomap_lru_is_inited = 0;
}
