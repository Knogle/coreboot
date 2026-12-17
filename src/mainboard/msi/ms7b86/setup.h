/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef MS7B86_SETUP_H
#define MS7B86_SETUP_H

#define OPT_SVM		"svm"
#define OPT_IOMMU	"iommu"
#define OPT_BOOST	"core_perf_boost"
#define OPT_CSTATES	"c_states"
#define OPT_POWER_FAIL	"power_on_after_fail"
#define OPT_PBO		"pbo_enable"
#define OPT_PBO_PPT	"pbo_ppt_w"
#define OPT_PBO_TDC	"pbo_tdc_a"
#define OPT_PBO_EDC	"pbo_edc_a"
#define OPT_PBO_TCTL	"pbo_tctl_c"
#define OPT_PBO_SCALAR	"pbo_scalar"
#define OPT_PBO_CO	"pbo_co_negative"
#define OPT_CORE_C6	"cpu_core_c6"
#define OPT_PERF_LIMIT	"cpu_performance_limit"
#define OPT_RESTORE_DEFAULTS "restore_defaults"
#define OPT_SLOT_MODE	"pcie_slot_mode"
#define OPT_REBAR	"resizable_bar"
#define OPT_ABOVE_4G	"above_4g"
#define OPT_ASPM	"pcie_aspm"
#define OPT_FAST_BOOT	"ram_fast_boot"

#include <types.h>
bool apob_nv_update_allowed(void);

#endif /* MS7B86_SETUP_H */
