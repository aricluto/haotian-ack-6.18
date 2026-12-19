/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minimal 6.18-adapted thermal zone internal helpers for haotian BCL drivers.
 * Derived from the 6.6 vendor drivers/thermal/qcom/thermal_zone_internal.h.
 */
#ifndef __QTI_THERMAL_ZONE_INTERNAL_H
#define __QTI_THERMAL_ZONE_INTERNAL_H

#include <linux/thermal.h>
#include "../thermal_core.h"

static inline __maybe_unused int qti_tz_change_mode(struct thermal_zone_device *tz,
		enum thermal_device_mode mode)
{
	if (!tz)
		return 0;

	tz->passive = 0;
	tz->temperature = THERMAL_TEMP_INVALID;
	tz->prev_low_trip = -INT_MAX;
	tz->prev_high_trip = INT_MAX;

	return 0;
}

static inline __maybe_unused int qti_thermal_zone_trip_id(
		const struct thermal_zone_device *tz,
		const struct thermal_trip *trip)
{
	const struct thermal_trip_desc *td;

	if (!tz || !trip)
		return -EINVAL;

	td = container_of(trip, const struct thermal_trip_desc, trip);
	return td - tz->trips;
}

static inline __maybe_unused int qti_update_tz_ops(struct thermal_zone_device *tz, bool enable)
{
	if (!tz || !tz->ops.get_temp)
		return -EINVAL;

	tz->ops.change_mode = enable ? qti_tz_change_mode : NULL;
	return 0;
}


static inline __maybe_unused int qti_tz_get_trend(
				struct thermal_zone_device *tz,
				const struct thermal_trip *trip,
				enum thermal_trend *trend)
{
	const struct thermal_trip_desc *td;
	struct thermal_instance *instance;
	int trip_temp, trip_hyst, temp;
	bool monitor_trip_only = false;

	if (!tz || !trip)
		return -EINVAL;

	trip_temp = READ_ONCE(trip->temperature);
	trip_hyst = READ_ONCE(trip->hysteresis);
	temp = READ_ONCE(tz->temperature);

	td = container_of(trip, const struct thermal_trip_desc, trip);
	list_for_each_entry(instance, &td->thermal_instances, trip_node) {
		if (instance->lower != instance->upper)
			return -EINVAL;
		monitor_trip_only = true;
	}

	if (monitor_trip_only && temp < trip_temp &&
			(temp > (trip_temp - trip_hyst))) {
		*trend = THERMAL_TREND_STABLE;
		return 0;
	}

	return -EINVAL;
}

#endif  /* __QTI_THERMAL_ZONE_INTERNAL_H */
