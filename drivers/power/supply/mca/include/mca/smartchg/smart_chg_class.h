#ifndef _MCA_SMARTCHG_SMART_CHG_CLASS_H_
#define _MCA_SMARTCHG_SMART_CHG_CLASS_H_

#include <linux/types.h>
#include <linux/mutex.h>
#include <linux/sched.h>
#include <linux/build_bug.h>
#include <linux/stddef.h>

/*
 * ARM64 layout checked against stock MCA split BTF and parsing instructions.
 * Blob spec records contain the prefix before steps followed by inline curves;
 * the steps pointer is only used locally by the charging strategy callbacks.
 */
struct smart_batt_spec_curve {
	int mv;
	int ma_h;
	int ma_l;
};

struct smart_batt_jeita_term_para {
	struct {
		int idx;
		int min;
		int max;
	} t_range;
	int vterm;
	int iterm;
};

struct smart_batt_spec {
	u32 type;
	u32 ffc;
	struct {
		int idx;
		int min;
		int max;
	} t_range;
	u32 step_size;
	struct smart_batt_spec_curve *steps;
};

struct smart_basp_header {
	u32 checksum;
	u32 type;
	u32 total_len;
	u32 jeita_ffc_term_size;
	u32 jeita_normal_term_size;
	u32 wired_ffc_size;
	u32 wired_normal_size;
	u32 wls_ffc_size;
	u32 wls_normal_size;
};

static_assert(sizeof(struct smart_basp_header) == 36);
static_assert(offsetof(struct smart_basp_header, checksum) == 0);
static_assert(offsetof(struct smart_basp_header, type) == 4);
static_assert(offsetof(struct smart_basp_header, total_len) == 8);
static_assert(sizeof(struct smart_batt_jeita_term_para) == 20);
static_assert(sizeof(struct smart_batt_spec_curve) == 12);
static_assert(offsetof(struct smart_batt_spec, step_size) == 20);
static_assert(offsetof(struct smart_batt_spec, steps) == 24);

/* Status callbacks may reenter the table reader on the owning task. */
struct mca_baa_guard {
	struct mutex lock;
	struct task_struct *owner;
};

static inline void mca_baa_guard_init(struct mca_baa_guard *guard)
{
	mutex_init(&guard->lock);
	guard->owner = NULL;
}

static inline bool mca_baa_guard_lock(struct mca_baa_guard *guard)
{
	if (READ_ONCE(guard->owner) == current)
		return false;
	mutex_lock(&guard->lock);
	WRITE_ONCE(guard->owner, current);
	return true;
}

static inline void mca_baa_guard_unlock(struct mca_baa_guard *guard, bool locked)
{
	if (!locked)
		return;
	WRITE_ONCE(guard->owner, NULL);
	mutex_unlock(&guard->lock);
}

enum mca_smartchg_if_chg_type {
	MCA_SMARTCHG_IF_CHG_TYPE_BUCK = 0,
	MCA_SMARTCHG_IF_CHG_TYPE_QC,
	MCA_SMARTCHG_IF_CHG_TYPE_JEITA,
	MCA_SMARTCHG_IF_CHG_TYPE_THERMAL,
	MCA_SMARTCHG_IF_CHG_TYPE_WL_BUCK,
	MCA_SMARTCHG_IF_CHG_TYPE_WL_QC,
	MCA_SMARTCHG_IF_CHG_TYPE_END,
};

struct mca_smartchg_if_ops {
	int type;
	void *data;
	int (*set_delta_fv)(void *data, int val);
	int (*set_delta_ichg)(void *data, int val);
	int (*set_fcc)(void *data, int val);
	int (*set_pwr_boost_sts)(void *data, int en);
	int (*set_soc_limit_sts)(void *data, int en);
	int (*set_wls_quiet_sts)(void *data, int en);
	int (*set_wls_super_sts)(void *data, int en);
	int (*update_baa_para)(void *data, char *baa_para, int ffc_size,
			       int normal_size);
	/* Prepare holds the table guard; commit cannot allocate or fail. */
	void *(*prepare_baa_para)(void *data, char *para, int ffc, int normal);
	void (*commit_baa_para)(void *data, void *plan);
	void (*finish_baa_para)(void *data, void *plan, bool committed);
};

/*
 * Registration and unregistration may sleep; call outside provider callbacks
 * without locks needed by them. Registration copies ops. Unregister drains
 * callbacks and complete BAA transactions and requires matching owner data.
 */
int mca_smartchg_if_ops_unregister(unsigned int type, void *data);
int mca_smartchg_if_ops_register(struct mca_smartchg_if_ops *ops);
void mca_smartchg_set_scene(int scene);
int mca_smartchg_get_scene(void);
void mca_smartchg_set_board_temp(int board_temp);
int mca_smartchg_get_board_temp(void);
int mca_smartchg_is_extreme_cold_enabled(void);
int mca_smartchg_get_limit_soc(void);

int mca_smartchg_set_batt_emerg_soc_limit(int value);

#endif /* _MCA_SMARTCHG_SMART_CHG_CLASS_H_ */
