// SPDX-License-Identifier: GPL-2.0
/*
 * mca_charge_mievent->c
 *
 * mca charger mievent driver
 *
 * Copyright (c) 2024-2024 Xiaomi Technologies Co., Ltd.
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 */

#include <mca/common/mca_charge_mievent.h>
#include <mca/common/mca_log.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <linux/mutex.h>
#include <mca/common/mca_event.h>

#if IS_REACHABLE(CONFIG_MIEV)
#include <miev/mievent.h>
#endif

#ifndef MCA_LOG_TAG
#define MCA_LOG_TAG "mca_charge_mievent"
#endif

#if IS_REACHABLE(CONFIG_MIEV)
static struct charge_mievent_info g_charge_mievent_info[] = {
	[CHARGE_DFX_PD_AUTH_FAILED] = {
		.event_code = MIEVENT_CODE_PD_AUTH_FAILED,
		.event_type = "chgErrInfo",
		.event_describe = "PdAuthFail",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_PD_AUTH_FAILED,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "adapterId" },
	},
	[CHARGE_DFX_CP_OPEN_FAILED] = {
		.event_code = MIEVENT_CODE_CP_OPEN_FAILED,
		.event_type = "chgErrInfo",
		.event_describe = "CpEnFail",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_CP_OPEN_FAILED,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "cpId" },
	},
	[CHARGE_DFX_NOT_STANDARD_ADAPTER] = {
		.event_code = MIEVENT_CODE_NON_STANDARD_ADAPTER,
		.event_type = "chgErrInfo",
		.event_describe = "NoneStandartChg",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_NOT_STANDARD_ADAPTER,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_RP_SHORT_VBUS_DETECTED] = {
		.event_code = MIEVENT_CODE_RP_SHORT_VBUS_DETECTED,
		.event_type = "chgErrInfo",
		.event_describe = "CorrosionDischarge",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_RP_SHORT_VBUS_DETECTED,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_LPD_DETECTED] = { .event_code = MIEVENT_CODE_LPD_DETECTED,
	  .event_type = "chgErrInfo",
	  .event_describe = "LpdDetected",
	  .upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
	  .type_index = PLUG_TYPE_LPD_DETECTED,
	  .data_type = MIEVENT_DATA_TYPE_INT,
	  .data_count = 1,
	  .para_name = { "lpdFlag" } },
	[CHARGE_DFX_CP_VBUS_OVP] = {
		.event_code = MIEVENT_CODE_CP_VBUS_OVP,
		.event_type = "chgErrInfo",
		.event_describe = "CpVbusOvp",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_CP_VBUS_OVP,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_CP_IBUS_OCP] = {
		.event_code = MIEVENT_CODE_CP_IBUS_OCP,
		.event_type = "chgErrInfo",
		.event_describe = "CpIbusOcp",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_CP_IBUS_OCP,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_CP_VBAT_OVP] = {
		.event_code = MIEVENT_CODE_CP_VBAT_OVP,
		.event_type = "chgErrInfo",
		.event_describe = "CpVbatOvp",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_CP_VBAT_OVP,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 2,
		.para_name = { "vbat", "vbatMax" },
	},
	[CHARGE_DFX_CP_IBAT_OCP] = {
		.event_code = MIEVENT_CODE_CP_IBAT_OCP,
		.event_type = "chgErrInfo",
		.event_describe = "CpIbatOcp",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_CP_IBAT_OCP,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_CP_VAC_OVP] = {
		.event_code = MIEVENT_CODE_CP_VAC_OVP,
		.event_type = "chgErrInfo",
		.event_describe = "CpVacOvp",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_CP_VAC_OVP,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_ANTI_BURN_TRIGGERED] = {
		.event_code = MIEVENT_CODE_ANTI_BURN_TRIGGERED,
		.event_type = "chgStatInfo",
		.event_describe = "AntiBurnTirg",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_ANTI_BURN_TRIGGERED,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "tconn" },
	},
	[CHARGE_DFX_SOC_NOT_FULL] = {
		.event_code = MIEVENT_CODE_SOC_NOT_FULL,
		.event_type = "chgErrInfo",
		.event_describe = "SocNotFull",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_SOC_NOT_FULL,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 3,
		.para_name = { "vbat", "soc", "rsoc" },
	},
	[CHARGE_DFX_SMART_ENDURANCE_TRIGGERED] = {
		.event_code = MIEVENT_CODE_SMART_ENDURANCE_TRIGGERED,
	  .event_type = "chgStatInfo",
	  .event_describe = "SmartEnduraTrig",
	  .upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
	  .type_index = PLUG_TYPE_SMART_ENDURANCE_TRIGGERED,
	  .data_type = MIEVENT_DATA_TYPE_INT,
	  .data_count = 1,
	  .para_name = { "soc" } },
	[CHARGE_DFX_SMART_NAVIGATION_TRIGGERED] = {
		.event_code = MIEVENT_CODE_SMART_NAVIGATION_TRIGGERED,
		.event_type = "chgStatInfo",
		.event_describe = "SmartNaviTrig",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_SMART_NAVIGATION_TRIGGERED,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "soc" },
	},
	[CHARGE_DFX_BATTERY_MISSING] = {
		.event_code = MIEVENT_CODE_BATTERY_MISSING,
		.event_type = "chgErrInfo",
		.event_describe = "BattLinkerAbsent",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_BATTERY_MISSING,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_CP_TDIE_HOT] = {
		.event_code = MIEVENT_CODE_CP_TDIE_HOT,
		.event_type = "chgStatInfo",
		.event_describe = "CpTdieHot",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_CP_TDIE_HOT,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 2,
		.para_name = { "masterTdie", "slaveTdie" },
	},
	[CHARGE_DFX_VBUS_UVLO] = {
		.event_code = MIEVENT_CODE_VBUS_UVLO,
		.event_type = "chgErrInfo",
		.event_describe = "VbusUvlo",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_VBUS_UVLO,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 3,
		.para_name = { "vbat", "vbus", "aicl" },
	},
	[CHARGE_DFX_LOW_TEMP_DISCHARGING] = {
		.event_code = MIEVENT_CODE_LOW_TEMP_DISCHARGING,
		.event_type = "chgErrInfo",
		.event_describe = "NotChgInLowTemp",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_LOW_TEMP_DISCHARGING,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "tbat" },
	},
	[CHARGE_DFX_HIGH_TEMP_DISCHARGING] = {
		.event_code = MIEVENT_CODE_HIGH_TEMP_DISCHARGING,
		.event_type = "chgErrInfo",
		.event_describe = "NotChgInHighTemp",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_HIGH_TEMP_DISCHARGING,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "tbat" },
	},
	[CHARGE_DFX_DUAL_BATTERY_MISSING] = {
		.event_code = MIEVENT_CODE_DUAL_BATTERY_MISSING,
		.event_type = "chgErrInfo",
		.event_describe = "DualBattLinkerAbsent",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_DUAL_BATTERY_MISSING,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "status" },
	},
	[CHARGE_DFX_SMART_ENDURANCE_SOC_ERR] = {
		.event_code = MIEVENT_CODE_SMART_ENDURANCE_SOC_ERR,
		.event_type = "chgErrInfo",
		.event_describe = "SmartEnduraSocErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_SMART_ENDURANCE_SOC_ERR,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "soc" },
	},
	[CHARGE_DFX_SMART_NAVIGATION_SOC_ERR] = {
		.event_code = MIEVENT_CODE_SMART_NAVIGATION_SOC_ERR,
		.event_type = "chgErrInfo",
		.event_describe = "SmartNaviSocErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_SMART_NAVIGATION_SOC_ERR,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "soc" },
	},
	[CHARGE_DFX_BATTERY_AUTH_FAIL] = {
		.event_code = MIEVENT_CODE_BATTERY_AUTH_FAIL,
		.event_type = "chgErrInfo",
		.event_describe = "BattAuthFail",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_BATTERY_AUTH_FAIL,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_DUAL_BATTERY_AUTH_FAIL] = {
		.event_code = MIEVENT_CODE_DUAL_BATTERY_AUTH_FAIL,
		.event_type = "chgErrInfo",
		.event_describe = "ChgBattAuthFail",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_DUAL_BATTERY_AUTH_FAIL,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "status" },
	},
	[CHARGE_DFX_ANTIBURN_ERR] = {
		.event_code = MIEVENT_CODE_ANTIBURN_ERR,
		.event_type = "chgErrInfo",
		.event_describe = "AntiFail",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_ANTIBURN_ERR,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_WLS_FASTCHG_FAIL] = {
		.event_code = MIEVENT_CODE_WLS_FASTCHG_FAIL,
		.event_type = "chgErrInfo",
		.event_describe = "WlsFastChgFail",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_WLS_FASTCHG_FAIL,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_WLS_FOD_LOW_POWER] = {
		.event_code = MIEVENT_CODE_WLS_FOD_LOW_POWER,
		.event_type = "chgErrInfo",
		.event_describe = "WlsQLow",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_WLS_FOD_LOW_POWER,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 2,
		.para_name = { "chgQbase", "chgQreal" },
	},
	[CHARGE_DFX_WLS_RX_OTP] = {
		.event_code = MIEVENT_CODE_WLS_RX_OTP,
		.event_type = "chgErrInfo",
		.event_describe = "WlsRxOTP",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_WLS_RX_OTP,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "chgRxtemp" },
	},
	[CHARGE_DFX_WLS_RX_OVP] = {
		.event_code = MIEVENT_CODE_WLS_RX_OVP,
		.event_type = "chgErrInfo",
		.event_describe = "WlsRxOVP",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_WLS_RX_OVP,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_WLS_RX_OCP] = {
		.event_code = MIEVENT_CODE_WLS_RX_OCP,
		.event_type = "chgErrInfo",
		.event_describe = "WlsRxOCP",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_WLS_RX_OCP,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_WLS_TRX_FOD] = {
		.event_code = MIEVENT_CODE_WLS_TRX_FOD,
		.event_type = "chgErrInfo",
		.event_describe = "WlsTrxFod",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_WLS_TRX_FOD,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_WLS_TRX_OCP] = {
		.event_code = MIEVENT_CODE_WLS_TRX_OCP,
		.event_type = "chgErrInfo",
		.event_describe = "WlsTrxOCP",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_WLS_TRX_OCP,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_WLS_TRX_UVLO] = {
		.event_code = MIEVENT_CODE_WLS_TRX_UVLO,
		.event_type = "chgErrInfo",
		.event_describe = "WlsTrxUVLO",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_WLS_TRX_UVLO,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_WLS_TRX_IIC_ERR] = {
		.event_code = MIEVENT_CODE_WLS_TRX_IIC_ERR,
		.event_type = "chgErrInfo",
		.event_describe = "WlsTrxI2cErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_WLS_TRX_IIC_ERR,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_WLS_RX_IIC_ERR] = {
		.event_code = MIEVENT_CODE_WLS_RX_IIC_ERR,
		.event_type = "chgErrInfo",
		.event_describe = "WlsRxI2cErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_WLS_RX_IIC_ERR,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_LOAD_SWITCH_I2C_ERR] = {
		.event_code = MIEVENT_CODE_LOAD_SWITCH_I2C_ERR,
		.event_type = "chgErrInfo",
		.event_describe = "LoadSwitchI2cErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_LOAD_SWITCH_I2C_ERR,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_WLS_FW_UPGRADE_FAIL] = {
		.event_code = MIEVENT_CODE_WLS_FW_UPGRADE_FAIL,
		.event_type = "chgErrInfo",
		.event_describe = "WlsFwUpgradeErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_WLS_FW_UPGRADE_FAIL,
		.data_type = MIEVENT_DATA_TYPE_STRING,
		.data_count = 1,
		.para_name = { "errReason" },
	},
	[CHARGE_DFX_CHARGE_SLOWLY] = {
		.event_code = MIEVENT_CODE_CHARGE_SLOWLY,
		.event_type = "chgStatInfo",
		.event_describe = "ChargeSlowly",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_CHARGE_SLOWLY,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 5,
		.para_name = { "maxPower", "initialRm", "endRm", "initialSoc",
			       "endSoc" },
	},
	[CHARGE_DFX_NON_STANDARD_CHARGER] = {
		.event_code = MIEVENT_CODE_NON_STANDARD_CHARGER,
		.event_type = "chgStatInfo",
		.event_describe = "NonStandardCharger",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_NON_STANDARD_CHARGER,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "chgType" },
	},
	[CHARGE_DFX_BATTERY_OCD] = {
		.event_code = MIEVENT_CODE_BATTERY_OCD,
		.event_type = "chgErrInfo",
		.event_describe = "BatteryOcd",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_BATTERY_OCD,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 7,
		.para_name = { "ocdCount", "ocdLastCycle", "hocdCount",
			       "hocdLastCycle", "uiSoc", "voltage", "temp" },
	},
	[CHARGE_DFX_BATTERY_CUV] = {
		.event_code = MIEVENT_CODE_BATTERY_CUV,
		.event_type = "chgErrInfo",
		.event_describe = "BatteryCuv",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_BATTERY_CUV,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 7,
		.para_name = { "cuvCount", "cuvLastCycle", "hcuvCount",
			       "hcuvLastCycle", "uiSoc", "voltage", "temp" },
	},
	[CHARGE_DFX_BATTERY_HSCD] = {
		.event_code = MIEVENT_CODE_BATTERY_HSCD,
		.event_type = "chgErrInfo",
		.event_describe = "BatteryScd",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_BATTERY_HSCD,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 2,
		.para_name = { "hscdCount", "hscdLastCycle" },
	},
	[CHARGE_DFX_RM_FCC_ERR] = {
		.event_code = MIEVENT_CODE_RM_FCC_ERR,
		.event_type = "chgErrInfo",
		.event_describe = "rmFccErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_RM_FCC_ERR,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 8,
		.para_name = { "rsoc", "uiSoc", "vbat", "temp", "rm", "lastRm", "fcc", "lastFcc" },
	},
	[CHARGE_DFX_RECHG_SOC_ERR] = {
		.event_code = MIEVENT_CODE_RECHG_SOC_ERR,
		.event_type = "chgErrInfo",
		.event_describe = "RechgSocErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_RECHG_SOC_ERR,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 4,
		.para_name = { "soc", "vbat", "tbat", "cycleCnt" },
	},
	[CHARGE_DFX_NOT_STOP_CHG_ERR] = {
		.event_code = MIEVENT_CODE_NOT_STOP_CHG_ERR,
		.event_type = "chgErrInfo",
		.event_describe = "NotStopChgErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_NOT_STOP_CHG_ERR,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 4,
		.para_name = { "current", "vbat", "tbat", "cycleCnt" },
	},
	[CHARGE_DFX_CHG_BROKEN] = {
		.event_code = MIEVENT_CODE_CHG_BROKEN,
		.event_type = "chgErrInfo",
		.event_describe = "ChgBroken",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_CHG_BROKEN,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_BATTERY_COV] = {
		.event_code = MIEVENT_CODE_BATTERY_COV,
		.event_type = "chgErrInfo",
		.event_describe = "BatteryCov",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_BATTERY_COV,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 8,
		.para_name = {
			"covCount",
			"covLastCycle",
			"hcovCount",
			"hcovLastCycle",
			"uiSoc",
			"voltage",
			"current",
			"temp",
		},
	},
	[CHARGE_DFX_BATTERY_OCC] = {
		.event_code = MIEVENT_CODE_BATTERY_OCC,
		.event_type = "chgErrInfo",
		.event_describe = "BatteryOcc",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_BATTERY_OCC,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 8,
		.para_name = {
			"occCount",
			"occLastCycle",
			"hoccCount",
			"hoccLastCycle",
			"uiSoc",
			"voltage",
			"current",
			"temp",
		},
	},
	[CHARGE_DFX_ISP_LEVEL_ONE] = {
		.event_code = MIEVENT_CODE_ISP_LEVEL_ONE,
		.event_type = "chgStatInfo",
		.event_describe = "IspLevelOne",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_ISP_LEVEL_ONE,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "ispLevel" },
	},
	[CHARGE_DFX_ISP_LEVEL_TWO] = {
		.event_code = MIEVENT_CODE_ISP_LEVEL_TWO,
		.event_type = "chgStatInfo",
		.event_describe = "IspLevelTwo",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_ISP_LEVEL_TWO,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "ispLevel" },
	},
	[CHARGE_DFX_ISP_LEVEL_THREE] = {
		.event_code = MIEVENT_CODE_ISP_LEVEL_THREE,
		.event_type = "chgStatInfo",
		.event_describe = "IspLevelThree",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_ISP_LEVEL_THREE,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "ispLevel" },
	},
	[CHARGE_DFX_CSD_FLAG] = {
		.event_code = MIEVENT_CODE_CSD_FLAG,
		.event_type = "chgErrInfo",
		.event_describe = "csdFlag",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_CSD_FLAG,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "csdFlag" },
	},
	[CHARGE_DFX_SOC_JUMP] = {
		.event_code = MIEVENT_CODE_SOC_JUMP,
		.event_type = "chgErrInfo",
		.event_describe = "socJump",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_SOC_JUMP,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 10,
		.para_name = {
			"preUIsoc",
			"preRsoc",
			"uisoc",
			"rsoc",
			"temp",
			"vbat",
			"online",
			"current",
			"fcc",
			"qmax",
		},
	},
	[CHARGE_DFX_VBAT_MEAN_SHUTDOWN] = {
		.event_code = MIEVENT_CODE_VBAT_MEAN_SHUTDOWN,
		.event_type = "chgStatInfo",
		.event_describe = "vbatMeanShutdown",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_VBAT_MEAN_SHUTDOWN,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 3,
		.para_name = { "vbat_mean", "current", "temp" },
	},
	[CHARGE_DFX_BATTERY_OVER_VOLTAGE] = {
		.event_code = MIEVENT_CODE_BATTERY_OVER_VOLTAGE,
		.event_type = "chgErrInfo",
		.event_describe = "BatteryOverVoltage",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_BATTERY_OVER_VOLTAGE,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 4,
		.para_name = { "targerVoltage", "vbat", "cycleCnt", "chgMode" },
	},
	[CHARGE_DFX_BATTERY_CYCLECOUNT] = {
		.event_code = MIEVENT_CODE_BATTERY_CYCLECOUNT,
		.event_type = "chgStatInfo",
		.event_describe = "chgBattCycle",
		.upload_type = MIEVENT_UPLOAD_TYPE_TIME,
		.type_index = TIME_TYPE_BATTERY_CYCLECOUNT,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "cycleCnt" },
	},
	[CHARGE_DFX_FG_IIC_ERR] = {
		.event_code = MIEVENT_CODE_FG_IIC_ERR,
		.event_type = "chgErrInfo",
		.event_describe = "FgI2cErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_TIME,
		.type_index = TIME_TYPE_FG_IIC_ERR,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 1,
		.para_name = { "soc" },
	},
	[CHARGE_DFX_CP_ABSENT] = {
		.event_code = MIEVENT_CODE_CP_ABSENT,
		.event_type = "chgErrInfo",
		.event_describe = "CpI2cErr",
		.upload_type = MIEVENT_UPLOAD_TYPE_TIME,
		.type_index = TIME_TYPE_CP_ABSENT,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 2,
		.para_name = { "masterOk", "slaveOk" },
	},
	[CHARGE_DFX_VBATT_SOC_NOT_MATCH] = {
		.event_code = MIEVENT_CODE_VBATT_SOC_NOT_MATCH,
		.event_type = "chgErrInfo",
		.event_describe = "VbatSocNotMatch",
		.upload_type = MIEVENT_UPLOAD_TYPE_TIME,
		.type_index = TIME_TYPE_VBATT_SOC_NOT_MATCH,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 3,
		.para_name = { "vbat", "soc", "cycleCnt" },
	},
	[CHARGE_DFX_BATTERY_TEMP_HOT] = {
		.event_code = MIEVENT_CODE_BATTERY_TEMP_HOT,
		.event_type = "chgStatInfo",
		.event_describe = "TbatHot",
		.upload_type = MIEVENT_UPLOAD_TYPE_TIME,
		.type_index = TIME_TYPE_BATTERY_TEMP_HOT,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 4,
		.para_name = { "tbat", "tbatMax", "isCharging", "tboard" },
	},
	[CHARGE_DFX_BATTERY_TEMP_COLD] = {
		.event_code = MIEVENT_CODE_BATTERY_TEMP_COLD,
		.event_type = "chgStatInfo",
		.event_describe = "TbatCold",
		.upload_type = MIEVENT_UPLOAD_TYPE_TIME,
		.type_index = TIME_TYPE_BATTERY_TEMP_COLD,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 4,
		.para_name = { "tbat", "tbatMin", "isCharging", "tboard" },
	},
	[CHARGE_DFX_BATTERY_VOLTAGE_DIFFER] = {
		.event_code = MIEVENT_CODE_BATTERY_VOLTAGE_DIFFER,
		.event_type = "chgErrInfo",
		.event_describe = "DualVbatDiff",
		.upload_type = MIEVENT_UPLOAD_TYPE_TIME,
		.type_index = TIME_TYPE_BATTERY_VOLTAGE_DIFFER,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 2,
		.para_name = { "chgBaseBattVol", "chgFlipBattVol" },
	},
	[CHARGE_DFX_WLS_MAGNETIC_CASE_ATTACH] = {
		.event_code = MIEVENT_CODE_WLS_MAGNETIC_CASE_ATTACH,
		.event_type = "chgStatInfo",
		.event_describe = "WlsMagCaseAttach",
		.upload_type = MIEVENT_UPLOAD_TYPE_TIME,
		.type_index = TIME_TYPE_WLS_MAGNETIC_CASE_ATTACH,
		.data_type = MIEVENT_DATA_TYPE_NULL,
		.data_count = 0,
		.para_name = { "" },
	},
	[CHARGE_DFX_BATT_SAFE_LVL] = {
		.event_code = MIEVENT_CODE_BATT_SAFE_LVL,
		.event_type = "chgErrInfo",
		.event_describe = "BattSafeLvl",
		.upload_type = MIEVENT_UPLOAD_TYPE_PLUG,
		.type_index = PLUG_TYPE_BATT_SAFE_LVL,
		.data_type = MIEVENT_DATA_TYPE_INT,
		.data_count = 3,
		.para_name = { "level", "vlimit", "ilimit" },
	},

};

static_assert(ARRAY_SIZE(g_charge_mievent_info) == CHARGE_DFX_MAX_NUM);
static DEFINE_MUTEX(mievent_lock);

static struct mievent_upload_type_plug
	g_upload_type_plug_info[PLUG_TYPE_MAX_NUM] = {
		[PLUG_TYPE_PD_AUTH_FAILED] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_CP_OPEN_FAILED] = { LEVEL0_MAX_REPORT_COUNT, 0 },
		[PLUG_TYPE_NOT_STANDARD_ADAPTER] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_RP_SHORT_VBUS_DETECTED] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_LPD_DETECTED] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_CP_VBUS_OVP] = { LEVEL0_MAX_REPORT_COUNT, 0 },
		[PLUG_TYPE_CP_IBUS_OCP] = { LEVEL0_MAX_REPORT_COUNT, 0 },
		[PLUG_TYPE_CP_VBAT_OVP] = { LEVEL0_MAX_REPORT_COUNT, 0 },
		[PLUG_TYPE_CP_IBAT_OCP] = { LEVEL0_MAX_REPORT_COUNT, 0 },
		[PLUG_TYPE_CP_VAC_OVP] = { LEVEL0_MAX_REPORT_COUNT, 0 },
		[PLUG_TYPE_ANTI_BURN_TRIGGERED] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_SOC_NOT_FULL] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_SMART_ENDURANCE_TRIGGERED] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_SMART_NAVIGATION_TRIGGERED] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_BATTERY_MISSING] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_CP_TDIE_HOT] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_VBUS_UVLO] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_LOW_TEMP_DISCHARGING] = { LEVEL0_MAX_REPORT_COUNT, 0 },
		[PLUG_TYPE_HIGH_TEMP_DISCHARGING] = { LEVEL0_MAX_REPORT_COUNT, 0 },
		[PLUG_TYPE_DUAL_BATTERY_MISSING] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_SMART_ENDURANCE_SOC_ERR] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_SMART_NAVIGATION_SOC_ERR] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_BATTERY_AUTH_FAIL] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_DUAL_BATTERY_AUTH_FAIL] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_ANTIBURN_ERR] = { LEVEL0_MAX_REPORT_COUNT, 0 },
		[PLUG_TYPE_WLS_FASTCHG_FAIL] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_WLS_FOD_LOW_POWER] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_WLS_RX_OTP] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_WLS_RX_OVP] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_WLS_RX_OCP] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_WLS_TRX_FOD] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_WLS_TRX_OCP] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_WLS_TRX_UVLO] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_WLS_TRX_IIC_ERR] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_WLS_RX_IIC_ERR] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_LOAD_SWITCH_I2C_ERR] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_WLS_FW_UPGRADE_FAIL] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_CHARGE_SLOWLY] = { CHARGE_SLOWLY_MAX_REPORT_COUNT, 0 },
		[PLUG_TYPE_NON_STANDARD_CHARGER] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_BATTERY_OCD] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_BATTERY_CUV] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_BATTERY_HSCD] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_RM_FCC_ERR] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_RECHG_SOC_ERR] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_NOT_STOP_CHG_ERR] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_CHG_BROKEN] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_BATTERY_COV] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_BATTERY_OCC] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_ISP_LEVEL_ONE] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_ISP_LEVEL_TWO] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_ISP_LEVEL_THREE] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_CSD_FLAG] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_SOC_JUMP] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_VBAT_MEAN_SHUTDOWN] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_BATTERY_OVER_VOLTAGE] = { DEFAULT_MAX_COUNT, 0 },
		[PLUG_TYPE_BATT_SAFE_LVL] = { DEFAULT_MAX_COUNT, 0 },

	};
static struct mievent_upload_type_time
	g_upload_type_time_info[TIME_TYPE_MAX_NUM] = {
		[TIME_TYPE_BATTERY_CYCLECOUNT] = { 0, MINOR_TIMER_S, 0 },
		[TIME_TYPE_FG_IIC_ERR] = { 0, CRITICAL_TIMER_S, 0 },
		[TIME_TYPE_CP_ABSENT] = { 0, CRITICAL_TIMER_S, 0 },
		[TIME_TYPE_VBATT_SOC_NOT_MATCH] = { 0, BLOCK_TIMER_S, 0 },
		[TIME_TYPE_BATTERY_TEMP_HOT] = { 0, BLOCK_TIMER_S, 0 },
		[TIME_TYPE_BATTERY_TEMP_COLD] = { 0, BLOCK_TIMER_S, 0 },
		[TIME_TYPE_BATTERY_VOLTAGE_DIFFER] = { 0, BLOCK_TIMER_S, 0 },
		[TIME_TYPE_WLS_MAGNETIC_CASE_ATTACH] = { 0, MINOR_TIMER_S, 0 },
	};

void mca_charge_mievent_report(int event_index, void *data, int size)
{
#ifdef CONFIG_FACTORY_BUILD
	return;
#endif
	struct charge_mievent_info *mievent;
	struct misight_mievent *event = NULL;
	int g_index = 0;
	bool is_report = false;
	time64_t time_now;
	int ret;
	int *param;
	char **string;
	struct mca_event_notify_data n_data = { 0 };

	if (event_index >= CHARGE_DFX_MAX_NUM || event_index < 0) {
		mca_log_err("event_index[%d] invalid", event_index);
		return;
	}

	mievent = &g_charge_mievent_info[event_index];
	if (size != mievent->data_count) {
		mca_log_err("data_type is int param size invalid\n");
		return;
	} else {
		if (size && !data) {
			mca_log_err("data_type is int param null invalid\n");
			return;
		}
	}

	if (!strcmp(mievent->event_type, "chgErrInfo") &&
	    mievent->event_code != MIEVENT_CODE_NON_STANDARD_ADAPTER)
		mca_log_jirabot("%s %s\n", mievent->event_type,
				mievent->event_describe);

	if (mievent->data_type == MIEVENT_DATA_TYPE_STRING) {
		string = data;
		for (int i = 0; i < size; i++) {
			if (!string[i] ||
			    strnlen(string[i], MIEVENT_STRING_MAX_LEN) >=
				    MIEVENT_STRING_MAX_LEN)
				return;
		}
	}

	mutex_lock(&mievent_lock);
	g_index = mievent->type_index;
	if (mievent->upload_type == MIEVENT_UPLOAD_TYPE_PLUG) {
		if (g_upload_type_plug_info[g_index].count <
		    g_upload_type_plug_info[g_index].max_count) {
			is_report = true;
			mca_log_err("event_code[%d][%s] must report fault\n",
				    mievent->event_code,
				    mievent->event_describe);
			g_upload_type_plug_info[g_index].count++;
		}
	} else {
		time_now = ktime_get_boottime_seconds();
		if (!g_upload_type_time_info[g_index].count ||
		    time_now - g_upload_type_time_info[g_index].time_last >=
			    g_upload_type_time_info[g_index].time_interval) {
			is_report = true;
			mca_log_err("event_code[%d][%s] must report fault\n",
				    mievent->event_code,
				    mievent->event_describe);
			g_upload_type_time_info[g_index].time_last = time_now;
		}
		g_upload_type_time_info[g_index].count = 1;
	}

	mutex_unlock(&mievent_lock);

	if (is_report) {
		n_data.event = "MCA_LOG_FULL_EVENT";
		n_data.event_len = 18;
		mca_event_report_uevent(&n_data);

		event = cdev_tevent_alloc(mievent->event_code);
		if (!event) {
			mca_log_err("cdev_tevent_alloc failed");
			return;
		}

		ret = cdev_tevent_add_str(event, mievent->event_type,
					  mievent->event_describe);
		if (ret)
			goto destroy_event;
		mca_log_err("[%d] [%s] [%s]\n", mievent->event_code,
			    mievent->event_type, mievent->event_describe);
		switch (mievent->data_type) {
		case MIEVENT_DATA_TYPE_INT:
			param = (int *)data;
			for (int i = 0; i < mievent->data_count; i++) {
				ret = cdev_tevent_add_int(
					event, mievent->para_name[i], param[i]);
				if (ret)
					goto destroy_event;
				mca_log_err("[%s] [%d]\n",
					    mievent->para_name[i], param[i]);
			}
			break;
		case MIEVENT_DATA_TYPE_STRING:
			string = (char **)data;
			for (int i = 0; i < mievent->data_count; i++) {
				ret = cdev_tevent_add_str(event,
							  mievent->para_name[i],
							  string[i]);
				if (ret)
					goto destroy_event;
				mca_log_err("[%s] [%s]\n",
					    mievent->para_name[i], string[i]);
			}
			break;
		case MIEVENT_DATA_TYPE_NULL:
			break;
		default:
			break;
		}

		ret = cdev_tevent_write(event);
destroy_event:
		if (ret)
			mca_log_err("mievent upload failed: %d\n", ret);
		cdev_tevent_destroy(event);
	}
	return;
}
EXPORT_SYMBOL_GPL(mca_charge_mievent_report);
void mca_charge_mievent_set_state(enum charge_mievent_state_ele state,
				  int value)
{
#ifdef CONFIG_FACTORY_BUILD
	return;
#endif
	struct charge_mievent_info *mievent;

	mutex_lock(&mievent_lock);
	switch (state) {
	case MIEVENT_STATE_PLUG:
		if (value) {
			mca_log_info("don't plug out can't reset fault status");
			goto out;
		}
		for (int i = 0; i < PLUG_TYPE_MAX_NUM; i++)
			g_upload_type_plug_info[i].count = 0;
		break;
	case MIEVENT_STATE_END:
		if (value >= CHARGE_DFX_MAX_NUM || value < 0) {
			mca_log_err("event_index[%d] invalid", value);
			goto out;
		}
		mievent = &g_charge_mievent_info[value];
		if (mievent->upload_type == MIEVENT_UPLOAD_TYPE_PLUG)
			g_upload_type_plug_info[mievent->type_index].count = 0;
		else if (mievent->upload_type == MIEVENT_UPLOAD_TYPE_TIME) {
			g_upload_type_time_info[mievent->type_index].time_last =
				0;
			g_upload_type_time_info[mievent->type_index].count = 0;
		}
		break;
	default:
		break;
	}
out:
	mutex_unlock(&mievent_lock);
	return;
}
EXPORT_SYMBOL_GPL(mca_charge_mievent_set_state);
#else
void mca_charge_mievent_report(int event_index, void *data, int size)
{
	return;
}
EXPORT_SYMBOL_GPL(mca_charge_mievent_report);
void mca_charge_mievent_set_state(enum charge_mievent_state_ele state,
				  int value)
{
	return;
}
EXPORT_SYMBOL_GPL(mca_charge_mievent_set_state);
#endif

MODULE_DESCRIPTION("mca charge mievent");
MODULE_AUTHOR("lvxiaofeng@xiaomi.com");
MODULE_LICENSE("GPL v2");
