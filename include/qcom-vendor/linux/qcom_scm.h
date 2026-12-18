/* SPDX-License-Identifier: GPL-2.0-only */
#include <linux/firmware/qcom/qcom_scm.h>

/* haotian 6.18 vendor compat: SDE memory protection SCM call */
int qcom_scm_mem_protect_sd_ctrl(u32 devid, phys_addr_t mem_addr,
				u64 mem_size, u32 vmid);

int qcom_scm_pas_shutdown_retry(u32 peripheral);
int qcom_scm_io_reset(void);
int qcom_scm_kgsl_set_smmu_aperture(unsigned int num_context_bank);
int qcom_scm_kgsl_set_smmu_lpac_aperture(unsigned int num_context_bank);
int qcom_scm_kgsl_init_regs(u32 gpu_req);
int qcom_scm_kgsl_dcvs_tuning(u32 mingap, u32 penalty, u32 numbusy);
bool qcom_scm_dcvs_core_available(void);
bool qcom_scm_dcvs_ca_available(void);
int qcom_scm_dcvs_reset(void);
int qcom_scm_dcvs_init_v2(phys_addr_t addr, size_t size, int *version);
int qcom_scm_dcvs_init_ca_v2(phys_addr_t addr, size_t size);
int qcom_scm_dcvs_update(int level, s64 total_time, s64 busy_time);
int qcom_scm_dcvs_update_v2(int level, s64 total_time, s64 busy_time);
int qcom_scm_dcvs_update_ca_v2(int level, s64 total_time, s64 busy_time,
			       int context_count);
