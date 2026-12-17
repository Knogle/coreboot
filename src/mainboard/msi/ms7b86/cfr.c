/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/coreboot_tables.h>
#include <drivers/option/cfr_frontend.h>

#include "ram_oc.h"
#include "setup.h"

static const struct sm_object ram_profile = SM_DECLARE_ENUM({
	.opt_name	= OPT_RAM_PROFILE,
	.ui_name	= "Memory profile",
	.ui_helptext	= "Keep current leaves memory training alone. Saved is the profile "
			  "recovered from this board: DDR4-3733 20-24-24-24-44. Try It "
			  "applies one of MSI's presets. Manual starts from Saved and "
			  "applies the values on the pages below. A profile that fails "
			  "to train goes back to Stock until a memory setting changes.",
	.default_value	= RAM_PROFILE_KEEP,
	.values		= (const struct sm_enum_value[]) {
		{ "Keep current (no change)",	RAM_PROFILE_KEEP },
		{ "Stock (AMD Auto)",		RAM_PROFILE_STOCK },
		{ "Saved DDR4-3733",		RAM_PROFILE_SAVED },
		{ "Memory Try It preset",	RAM_PROFILE_TRYIT },
		{ "Manual",			RAM_PROFILE_MANUAL },
		SM_ENUM_VALUE_END
	},
});

static const struct sm_object ram_retry = SM_DECLARE_BOOL({
	.opt_name	= OPT_RAM_RETRY,
	.ui_name	= "Memory Failure Retry",
	.ui_helptext	= "On: retry failed memory training before going back to stock. "
			  "Off: go back to stock on the first failure.",
	.default_value	= true,
});

static const struct sm_object ram_retry_count = SM_DECLARE_NUMBER({
	.opt_name	= OPT_RAM_RETRY_COUNT,
	.ui_name	= "Memory Failure Retry Count",
	.ui_helptext	= "Retries before going back to stock.",
	.default_value	= 1,
	.min		= 1,
	.max		= 5,
	.step		= 1,
}, WITH_DEP_VALUES(&ram_retry, true));

static const struct sm_object dram_mv = SM_DECLARE_NUMBER({
	.opt_name	= OPT_DRAM_MV,
	.ui_name	= "DRAM Voltage (mV)",
	.ui_helptext	= "Applied before memory training for Saved and Manual. The board's "
			  "default is 1210. Limited to 1100-1550.",
	.default_value	= RAM_SAVED_DRAM_MV,
	.min		= 1100,
	.max		= 1550,
	.step		= 10,
});

static const struct sm_object ram_fast_boot = SM_DECLARE_BOOL({
	.opt_name	= OPT_FAST_BOOT,
	.ui_name	= "Memory Fast Boot",
	.ui_helptext	= "Keeps the result of memory training in flash so that later "
			  "boots can skip it. Training runs again after a memory setting "
			  "changes or a boot fails. Experimental.",
	.default_value	= false,
});

static const struct sm_object ram_uclk = SM_DECLARE_ENUM({
	.opt_name	= OPT_RAM_UCLK,
	.ui_name	= "UCLK mode",
	.ui_helptext	= "Memory controller clock. UCLK = MEMCLK is the fast 1:1 mode. "
			  "MEMCLK / 2 lets memory run faster than the controller can, at "
			  "the cost of latency.",
	.default_value	= 0,
	.values		= (const struct sm_enum_value[]) {
		{ "Keep saved value",	0 },
		{ "UCLK = MEMCLK / 2",	1 },
		{ "UCLK = MEMCLK",	2 },
		SM_ENUM_VALUE_END
	},
}, WITH_DEP_VALUES(&ram_profile, RAM_PROFILE_MANUAL));

static const struct sm_object ram_vddg_mv = SM_DECLARE_NUMBER({
	.opt_name	= OPT_VDDG_MV,
	.ui_name	= "VDDG Voltage (mV, 0 keeps saved)",
	.ui_helptext	= "Infinity Fabric data voltage, derived from the SoC voltage and "
			  "always below it. Used from 700 to 1150.",
	.default_value	= 0,
	.min		= 0,
	.max		= 1150,
	.step		= 5,
}, WITH_DEP_VALUES(&ram_profile, RAM_PROFILE_MANUAL));

static const struct sm_object ram_soc_mv = SM_DECLARE_NUMBER({
	.opt_name	= OPT_SOC_MV,
	.ui_name	= "SoC Voltage (mV, 0 keeps saved)",
	.ui_helptext	= "The saved profile used 1100.",
	.default_value	= 0,
	.min		= 0,
	.max		= 1200,
	.step		= 5,
}, WITH_DEP_VALUES(&ram_profile, RAM_PROFILE_MANUAL));

static const struct sm_object ram_vddp_mv = SM_DECLARE_NUMBER({
	.opt_name	= "ram_vddp_mv",
	.ui_name	= "VDDP Voltage (mV, 0 keeps saved)",
	.ui_helptext	= "The saved profile used 1100.",
	.default_value	= 0,
	.min		= 0,
	.max		= 1150,
	.step		= 5,
}, WITH_DEP_VALUES(&ram_profile, RAM_PROFILE_MANUAL));

#include "ram_tryit_menu.inc"
#include "ram_menu.inc"

static struct sm_obj_form memory = {
	.ui_name = "Memory Overclocking",
	.obj_list = (const struct sm_object *[]) {
		&ram_profile,
		&ram_tryit,
		&ram_retry,
		&ram_retry_count,
		&ram_fast_boot,
		&dram_mv,
		&o_ram_clock,
		&o_ram_fclk,
		&ram_uclk,
		&ram_soc_mv,
		&ram_vddp_mv,
		&ram_vddg_mv,
		NULL
	},
};

static const struct sm_object slot_mode = SM_DECLARE_ENUM({
	.opt_name	= OPT_SLOT_MODE,
	.ui_name	= "PCI_E1 lanes (bifurcation)",
	.ui_helptext	= "Experimental, not tested on this board. Splits the x16 slot "
			  "for a passive riser card. A graphics card then runs on the "
			  "first port only, at that port's width. If the screen stays "
			  "black, clear CMOS to return to x16.",
	.default_value	= 0,
	.values		= (const struct sm_enum_value[]) {
		{ "x16",	0 },
		{ "x8 x8",	1 },
		{ "x8 x4 x4",	2 },
		{ "x4 x4 x4 x4", 3 },
		SM_ENUM_VALUE_END
	},
});

static const struct sm_object above_4g = SM_DECLARE_BOOL({
	.opt_name	= OPT_ABOVE_4G,
	.ui_name	= "Above 4G decoding",
	.ui_helptext	= "Provides address space above 4 GB for large PCIe resources, "
			  "including SR-IOV virtual functions on supported devices. "
			  "The operating system enables the virtual functions.",
	.default_value	= false,
});

static const struct sm_object rebar = SM_DECLARE_BOOL({
	.opt_name	= OPT_REBAR,
	.ui_name	= "Resizable BAR (Above 4G decoding)",
	.ui_helptext	= "Lets a graphics card map all of its memory, above 4 GB. "
			  "If the screen stays black with this on, clear CMOS.",
	.default_value	= false,
});

static const struct sm_object aspm = SM_DECLARE_BOOL({
	.opt_name	= OPT_ASPM,
	.ui_name	= "PCIe ASPM (link power saving)",
	.ui_helptext	= "Lets idle PCIe links enter L0s/L1. Saves a little power. Turn "
			  "it off again if a drive or the graphics card misbehaves.",
	.default_value	= false,
});

static struct sm_obj_form pcie = {
	.ui_name = "PCIe",
	.obj_list = (const struct sm_object *[]) {
		&rebar,
		&above_4g,
		&slot_mode,
		&aspm,
		NULL
	},
};

static const struct sm_object svm = SM_DECLARE_BOOL({
	.opt_name	= OPT_SVM,
	.ui_name	= "SVM (AMD-V)",
	.ui_helptext	= "CPU virtualization, used by KVM and other hypervisors.",
	.default_value	= true,
});

static const struct sm_object iommu = SM_DECLARE_BOOL({
	.opt_name	= OPT_IOMMU,
	.ui_name	= "IOMMU (AMD-Vi)",
	.ui_helptext	= "DMA remapping, needed for PCI passthrough. If the OS will not "
			  "boot with this on, add amd_iommu=off to the kernel command line.",
	.default_value	= true,
});

static struct sm_obj_form virtualization = {
	.ui_name = "Virtualization",
	.obj_list = (const struct sm_object *[]) {
		&svm,
		&iommu,
		NULL
	},
};

static const struct sm_object boost = SM_DECLARE_BOOL({
	.opt_name	= OPT_BOOST,
	.ui_name	= "Core Performance Boost",
	.ui_helptext	= "Off limits the CPU to its base clock of 3.4 GHz.",
	.default_value	= true,
});

static const struct sm_object c_states = SM_DECLARE_BOOL({
	.opt_name	= OPT_CSTATES,
	.ui_name	= "Deep C-states",
	.ui_helptext	= "Off offers the OS only C1. Uses more power at idle.",
	.default_value	= true,
});

static const struct sm_object core_c6 = SM_DECLARE_BOOL({
	.opt_name	= OPT_CORE_C6,
	.ui_name	= "Core C6 idle state",
	.ui_helptext	= "Lets idle cores power off (stock default). Off keeps them in C1.",
	.default_value	= true,
});

static const struct sm_object perf_limit = SM_DECLARE_ENUM({
	.opt_name	= OPT_PERF_LIMIT,
	.ui_name	= "ACPI performance limit (_PPC)",
	.ui_helptext	= "Highest P-state the OS may use with acpi-cpufreq. "
			  "amd-pstate ignores it.",
	.default_value	= 0,
	.values		= (const struct sm_enum_value[]) {
		{ "Full OS control",	0 },
		{ "P1 and lower",	1 },
		{ "P2 and lower",	2 },
		SM_ENUM_VALUE_END
	},
});

static const struct sm_object smt_off = SM_DECLARE_BOOL({
	.opt_name	= OPT_SMT_OFF,
	.ui_name	= "Disable SMT",
	.ui_helptext	= "Experimental. One thread per core. Needs a memory profile other "
			  "than Keep current, and takes effect after an extra restart. "
			  "Turning SMT back on needs a full power off. If the PC does not "
			  "boot with this on, clear CMOS.",
	.default_value	= false,
});

static struct sm_obj_form cpu = {
	.ui_name = "CPU",
	.obj_list = (const struct sm_object *[]) {
		&smt_off,
		&boost,
		&c_states,
		&core_c6,
		&perf_limit,
		NULL
	},
};

static const struct sm_object pbo = SM_DECLARE_BOOL({
	.opt_name	= OPT_PBO,
	.ui_name	= "Precision Boost Overdrive",
	.ui_helptext	= "Experimental. Applies the settings below at every boot. "
			  "Clearing CMOS skips them for one boot.",
	.default_value	= false,
});

static const struct sm_object pbo_warning = SM_DECLARE_COMMENT({
	.ui_name	= "5950X stock: PPT 142 W, TDC 95 A, EDC 140 A. "
			  "This board's VRM is modest: raise limits in small steps.",
}, WITH_DEP_VALUES(&pbo, true));

static const struct sm_object pbo_ppt = SM_DECLARE_NUMBER({
	.opt_name	= OPT_PBO_PPT,
	.ui_name	= "PPT limit (W, 0 = auto)",
	.ui_helptext	= "Socket power limit.",
	.default_value	= 0,
	.min		= 0,
	.max		= 220,
	.step		= 1,
}, WITH_DEP_VALUES(&pbo, true));

static const struct sm_object pbo_tdc = SM_DECLARE_NUMBER({
	.opt_name	= OPT_PBO_TDC,
	.ui_name	= "TDC limit (A, 0 = auto)",
	.ui_helptext	= "Sustained current limit.",
	.default_value	= 0,
	.min		= 0,
	.max		= 160,
	.step		= 1,
}, WITH_DEP_VALUES(&pbo, true));

static const struct sm_object pbo_edc = SM_DECLARE_NUMBER({
	.opt_name	= OPT_PBO_EDC,
	.ui_name	= "EDC limit (A, 0 = auto)",
	.ui_helptext	= "Peak current limit.",
	.default_value	= 0,
	.min		= 0,
	.max		= 200,
	.step		= 1,
}, WITH_DEP_VALUES(&pbo, true));

static const struct sm_object pbo_tctl = SM_DECLARE_NUMBER({
	.opt_name	= OPT_PBO_TCTL,
	.ui_name	= "Temperature limit (C, 0 = auto)",
	.ui_helptext	= "The CPU reduces clocks at this temperature. Stock is 90.",
	.default_value	= 0,
	.min		= 0,
	.max		= 95,
	.step		= 1,
}, WITH_DEP_VALUES(&pbo, true));

static const struct sm_object pbo_scalar = SM_DECLARE_NUMBER({
	.opt_name	= OPT_PBO_SCALAR,
	.ui_name	= "PBO scalar (0 = auto)",
	.ui_helptext	= "How long the CPU may hold boost voltage. Higher values "
			  "add silicon wear.",
	.default_value	= 0,
	.min		= 0,
	.max		= 10,
	.step		= 1,
}, WITH_DEP_VALUES(&pbo, true));

static const struct sm_object pbo_co = SM_DECLARE_NUMBER({
	.opt_name	= OPT_PBO_CO,
	.ui_name	= "Curve Optimizer, all cores: negative steps",
	.ui_helptext	= "0 is off and 30 is the largest undervolt. Too many steps "
			  "cause crashes and silent errors: stress-test each change.",
	.default_value	= 0,
	.min		= 0,
	.max		= 30,
	.step		= 1,
}, WITH_DEP_VALUES(&pbo, true));

static struct sm_obj_form overdrive = {
	.ui_name = "Precision Boost Overdrive",
	.obj_list = (const struct sm_object *[]) {
		&pbo,
		&pbo_warning,
		&pbo_ppt,
		&pbo_tdc,
		&pbo_edc,
		&pbo_tctl,
		&pbo_scalar,
		&pbo_co,
		NULL
	},
};

static const struct sm_object power_fail = SM_DECLARE_ENUM({
	.opt_name	= OPT_POWER_FAIL,
	.ui_name	= "After power loss",
	.ui_helptext	= "What the PC does when mains power comes back.",
	.default_value	= CONFIG_MAINBOARD_POWER_FAILURE_STATE,
	.values		= (const struct sm_enum_value[]) {
		{ "Stay off",		0 },
		{ "Power on",		1 },
		{ "Previous state",	2 },
		SM_ENUM_VALUE_END
	},
});

static struct sm_obj_form power = {
	.ui_name = "Power",
	.obj_list = (const struct sm_object *[]) {
		&power_fail,
		NULL
	},
};

static const struct sm_object debug_level = SM_DECLARE_ENUM({
	.opt_name	= "debug_level",
	.ui_name	= "coreboot log level",
	.ui_helptext	= "Serial and cbmem log detail after the first console. "
			  "Debug adds about 10 seconds to every boot.",
	.default_value	= 5,
	.values		= (const struct sm_enum_value[]) {
		{ "Emergency", 0 }, { "Alert", 1 }, { "Critical", 2 }, { "Error", 3 },
		{ "Warning", 4 }, { "Notice", 5 }, { "Info", 6 }, { "Debug", 7 },
		{ "Spew", 8 }, SM_ENUM_VALUE_END
	},
});

static const struct sm_object skip_boot_wait = SM_DECLARE_BOOL({
	.opt_name	= "skip_boot_wait",
	.ui_name	= "Skip the 1 second boot menu wait",
	.ui_helptext	= "Boots one second sooner. This menu then only opens if ESC is "
			  "held from power-on, which may not work with every keyboard. "
			  "Clearing CMOS turns the wait back on.",
	.default_value	= false,
});

static const struct sm_object fast_boot = SM_DECLARE_BOOL({
	.opt_name	= "fast_boot",
	.ui_name	= "Fast boot (no USB before the OS)",
	.ui_helptext	= "Skips USB and connects only the boot disk, about 3 seconds faster. "
			  "The keyboard starts only when a menu reads it, so ESC at power-on "
			  "does not work; use 'systemctl reboot --firmware-setup' to get here. "
			  "Off when the OS asks for this menu, when BootNext is set, or when "
			  "nothing boots. Clearing CMOS turns it off.",
	.default_value	= false,
});

static const struct sm_object restore_defaults = SM_DECLARE_BOOL({
	.opt_name	= OPT_RESTORE_DEFAULTS,
	.ui_name	= "Restore defaults on next boot",
	.ui_helptext	= "Resets every option on this menu to its default during the next "
			  "boot, then turns itself off.",
	.default_value	= false,
});

static struct sm_obj_form system = {
	.ui_name = "System",
	.obj_list = (const struct sm_object *[]) {
		&debug_level,
		&skip_boot_wait,
		&fast_boot,
		&restore_defaults,
		NULL
	},
};

static struct sm_obj_form *sm_root[] = {
	&memory,
#include "ram_forms.inc"
	&pcie,
	&virtualization,
	&cpu,
	&overdrive,
	&power,
	&system,
	NULL
};

void mb_cfr_setup_menu(struct lb_cfr *cfr_root)
{
	cfr_write_setup_menu(cfr_root, sm_root);
}
