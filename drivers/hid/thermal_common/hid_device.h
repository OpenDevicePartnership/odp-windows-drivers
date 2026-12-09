#pragma once

#include <windows.h>

#include <wdf.h>

#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <hidusage.h>

#include <hidclass.h>
#include <hidpi.h>

#include "hid_preparsed_data.h"
#include "hid_value.h"
#include <wil/resource.h>

struct ThermalHidConfiguration
{
    USAGE collection_usage;
    USAGE input_usage;
    USAGE output_usage;
};

// Handles common functionality for "thermal" HID devices, i.e. fans and temperature sensors.
// These all have the following common characteristics:
// - A single input report with a single value representing the current state of the device (fan RPM or temperature sensor reading)
// - A feature report that contains a string uniquely identifying the device - this gets published as a device property
// - An optional output report for modifying the state of the device (e.g., setting fan speed)
class ThermalHidDevice final
{
  public:
    ThermalHidDevice(const ThermalHidDevice &) = delete;

    ThermalHidDevice &
    operator=(const ThermalHidDevice &) = delete;

    ThermalHidDevice(ThermalHidDevice &&) = default;

    ThermalHidDevice &
    operator=(ThermalHidDevice &&) = default;

    // Creates a ThermalHidDevice instance in output
    static NTSTATUS
    initialize(WDFDEVICE device, const ThermalHidConfiguration &configuration, std::optional<ThermalHidDevice> &output) noexcept;

    NTSTATUS
    get_report_value(ULONG *value) const noexcept;

    NTSTATUS
    set_report_value(std::optional<ULONG> value) const noexcept;

    NTSTATUS
    parse_input_report(std::span<CHAR> report, ULONG *value) const noexcept;

    // Returns the complete feature report containing the device ID, including any shared configuration fields.
    NTSTATUS
    get_device_id_feature_report(std::vector<CHAR> &report) const noexcept;

    WDFIOTARGET
    target() const noexcept
    {
        return m_hid_target.get();
    }

    const HidPreparsedData &
    preparsed_data() const noexcept
    {
        return m_preparsed_data;
    }

    const thermal_hid::HidValueField &
    input_field() const noexcept
    {
        return m_input_field;
    }

    const HIDP_VALUE_CAPS &
    device_id_caps() const noexcept
    {
        return m_device_id_caps;
    }

    static NTSTATUS
    find_value_caps(PHIDP_PREPARSED_DATA preparsed_data,
                    HIDP_REPORT_TYPE report_type,
                    USAGE_AND_PAGE usage,
                    HIDP_VALUE_CAPS *value_caps) noexcept;

    static NTSTATUS
    find_value_field(PHIDP_PREPARSED_DATA preparsed_data,
                     HIDP_REPORT_TYPE report_type,
                     USAGE_AND_PAGE usage,
                     thermal_hid::HidValueField &field) noexcept;

  private:
    ThermalHidDevice(const ThermalHidConfiguration &configuration,
                     wil::unique_wdf_any<WDFIOTARGET> hid_target,
                     HidPreparsedData preparsed_data,
                     const thermal_hid::HidValueField &input_field,
                     const thermal_hid::HidValueField &output_field,
                     const HIDP_VALUE_CAPS &device_id_caps) noexcept
        : m_configuration(configuration), m_hid_target(std::move(hid_target)), m_preparsed_data(std::move(preparsed_data)),
          m_output_field(output_field), m_input_field(input_field), m_device_id_caps(device_id_caps)
    {
    }

    NTSTATUS
    publish_device_id(WDFDEVICE device) const noexcept;

    ThermalHidConfiguration m_configuration{};
    wil::unique_wdf_any<WDFIOTARGET> m_hid_target{};
    HidPreparsedData m_preparsed_data;
    thermal_hid::HidValueField m_output_field{};
    thermal_hid::HidValueField m_input_field{};
    HIDP_VALUE_CAPS m_device_id_caps{};
};
