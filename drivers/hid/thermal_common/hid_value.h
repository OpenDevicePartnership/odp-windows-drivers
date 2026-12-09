#pragma once

#include <windows.h>

#include <hidusage.h>

#include <hidpi.h>

#include <cstdint>
#include <optional>

namespace thermal_hid
{

struct HidValueRange
{
    int64_t minimum;
    int64_t maximum;
    USHORT bit_size;
    bool has_null;

    static std::optional<HidValueRange>
    from_caps(const HIDP_VALUE_CAPS &caps) noexcept
    {
        if (caps.IsRange || caps.ReportCount != 1 || caps.BitSize == 0 || caps.BitSize > 32 || caps.LogicalMin < 0)
        {
            return std::nullopt;
        }
        const int64_t minimum = caps.LogicalMin;
        const int64_t maximum = caps.LogicalMax;
        const bool identity_scaling = (caps.PhysicalMin == 0 && caps.PhysicalMax == 0) ||
                                      (caps.PhysicalMin == caps.LogicalMin && caps.PhysicalMax == caps.LogicalMax);
        const int64_t field_maximum = (1LL << caps.BitSize) - 1;
        if (maximum > field_maximum || minimum > maximum || !identity_scaling)
        {
            return std::nullopt;
        }

        return HidValueRange{minimum, maximum, caps.BitSize, caps.HasNull != FALSE};
    }

    bool
    contains(int64_t value) const noexcept
    {
        return value >= minimum && value <= maximum;
    }

    // Returns a null value for this range if it exists, or std::nullopt if there is no null value.
    // The returned encoding fits the unsigned report field but lies outside its logical range.
    // Note that while this returns *a* null value, it does not necessarily return the *only* null value;
    // to determine if a value received from the device represents a null value, use `contains()` instead.
    std::optional<ULONG>
    null_value() const noexcept
    {
        if (!has_null)
        {
            return std::nullopt;
        }

        const int64_t field_maximum = (1LL << bit_size) - 1;
        if (minimum > 0)
        {
            return static_cast<ULONG>(minimum - 1);
        }
        if (maximum < field_maximum)
        {
            return static_cast<ULONG>(maximum + 1);
        }

        return std::nullopt;
    }
};

struct HidValueField
{
    HIDP_VALUE_CAPS caps{};
    HidValueRange range{};
};

} // namespace thermal_hid
