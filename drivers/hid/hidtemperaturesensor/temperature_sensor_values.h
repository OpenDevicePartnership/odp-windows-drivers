#pragma once

#include "..\thermal_common\hid_value.h"

#include <algorithm>

namespace thermal_hid
{

struct TemperatureSample
{
    ULONG decikelvin;

    // Timestamp of the sample, measured by the host in QueryInterruptTime units (100ns).
    ULONGLONG timestamp;
};

struct SensorReportingWindow
{
    int64_t minimum;
    int64_t maximum;
};

//  Selects report trigger bounds that both cover the range requested by the user and the range
//  advertised by the device.
//
//  All temperatures and logical limits are in decikelvin.
//
//  params:
//    minimum: Inclusive lower bound outside of which a report should be triggered.
//    maximum: Inclusive upper bound outside of which a report should be triggered.
//    minimum_range: Descriptor-derived logical limits for the feature report's low-temperature setting.
//    maximum_range: Descriptor-derived logical limits for the feature report's high-temperature setting.
//    input_range: Descriptor-derived logical limits for reported input temperatures.
//
//  Returns bounds that cover every requested exit, or nullopt if the descriptor cannot support them.
//
inline std::optional<SensorReportingWindow>
sensor_reporting_window(int64_t minimum,
                        int64_t maximum,
                        const HidValueRange &minimum_range,
                        const HidValueRange &maximum_range,
                        const HidValueRange &input_range) noexcept
{
    const auto covers_requested_range = [&](const SensorReportingWindow &window) {
        const auto low = std::max(window.minimum, input_range.minimum);
        const auto high = std::min(window.maximum, input_range.maximum);
        return low > high || (low >= minimum && high <= maximum);
    };
    SensorReportingWindow window{std::clamp(minimum, minimum_range.minimum, minimum_range.maximum),
                                 std::clamp(maximum, maximum_range.minimum, maximum_range.maximum)};
    if (!covers_requested_range(window))
    {
        // A narrower band may produce extra reports, but will at least give us a value - we can drop it
        // ourselves and reprogram if necessary.
        window = {minimum_range.maximum, maximum_range.minimum};
        if (!covers_requested_range(window))
        {
            return std::nullopt;
        }
    }

    return window;
}

constexpr ULONGLONG sensor_ticks_per_ms = 10000;

struct SensorReadPolicy
{
    int64_t minimum;
    int64_t maximum;
    std::optional<ULONGLONG> deadline;

    // Extend the policy to also include the specified range/deadline constraints
    void
    include(ULONG low, ULONG high, std::optional<ULONGLONG> expires) noexcept
    {
        minimum = std::max(minimum, static_cast<int64_t>(low));
        maximum = std::min(maximum, static_cast<int64_t>(high));
        if (expires)
        {
            deadline = deadline ? std::min(*deadline, *expires) : expires;
        }
    }

    bool
    operator==(const SensorReadPolicy &) const = default;
};

// Deadlines and sample timestamps use QueryInterruptTimePrecise's 100 ns units.
inline std::optional<ULONG>
sensor_read_timeout(const HidValueRange &range, std::optional<ULONGLONG> deadline, ULONGLONG now) noexcept
{
    const auto minimum = std::max(int64_t{1}, range.minimum);
    if (minimum > range.maximum || !range.null_value())
    {
        return std::nullopt;
    }

    if (!deadline)
    {
        return range.null_value();
    }

    const auto remaining = *deadline > now ? *deadline - now : 0;
    const auto milliseconds = remaining / sensor_ticks_per_ms + (remaining % sensor_ticks_per_ms != 0);
    // The host deadline timer handles waits shorter than the device's minimum timeout.
    return static_cast<ULONG>(std::clamp(static_cast<int64_t>(milliseconds), minimum, range.maximum));
}

inline bool
sensor_wait_satisfied(
    const TemperatureSample &sample, ULONG minimum, ULONG maximum, std::optional<ULONGLONG> deadline, ULONGLONG started) noexcept
{
    return sample.timestamp >= started &&
           (sample.decikelvin < minimum || sample.decikelvin > maximum || (deadline && sample.timestamp >= *deadline));
}

} // namespace thermal_hid
