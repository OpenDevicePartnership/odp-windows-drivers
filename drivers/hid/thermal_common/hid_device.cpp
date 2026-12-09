#include "hid_device.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cwchar>
#include <iterator>

#include <wil/nt_result_macros.h>

#include "Trace.h"
#include "thermal_hid_properties.h"
#include "thermal_hid_usages.h"

namespace
{
constexpr LONGLONG hid_operation_timeout = -5LL * WDF_TIMEOUT_TO_SEC;
}

NTSTATUS
ThermalHidDevice::find_value_caps(PHIDP_PREPARSED_DATA preparsed_data,
                                  HIDP_REPORT_TYPE report_type,
                                  USAGE_AND_PAGE usage,
                                  HIDP_VALUE_CAPS *value_caps) noexcept
{
    if (value_caps == nullptr)
    {
        NT_RETURN_NTSTATUS(STATUS_INVALID_PARAMETER);
    }
    USHORT count = 1;
    HIDP_VALUE_CAPS cap{};
    NT_RETURN_IF_NTSTATUS_FAILED(HidP_GetSpecificValueCaps(report_type,
                                                           usage.UsagePage,
                                                           HIDP_LINK_COLLECTION_UNSPECIFIED,
                                                           usage.Usage,
                                                           &cap,
                                                           &count,
                                                           preparsed_data));
    *value_caps = cap;
    return STATUS_SUCCESS;
}

NTSTATUS
ThermalHidDevice::find_value_field(PHIDP_PREPARSED_DATA preparsed_data,
                                   HIDP_REPORT_TYPE report_type,
                                   USAGE_AND_PAGE usage,
                                   thermal_hid::HidValueField &field) noexcept
{
    HIDP_VALUE_CAPS caps{};
    NT_RETURN_IF_NTSTATUS_FAILED(find_value_caps(preparsed_data, report_type, usage, &caps));
    const auto range = thermal_hid::HidValueRange::from_caps(caps);
    if (!range)
    {
        NT_RETURN_NTSTATUS(STATUS_DEVICE_CONFIGURATION_ERROR);
    }
    field = {caps, *range};
    return STATUS_SUCCESS;
}

NTSTATUS
ThermalHidDevice::initialize(WDFDEVICE device,
                             const ThermalHidConfiguration &configuration,
                             std::optional<ThermalHidDevice> &output) noexcept
try
{
    output.reset();

    wil::unique_wdf_any<WDFIOTARGET> hid_target;
    NT_RETURN_IF_NTSTATUS_FAILED(WdfIoTargetCreate(device, WDF_NO_OBJECT_ATTRIBUTES, hid_target.put()));

    WDF_IO_TARGET_OPEN_PARAMS open_params;
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_FILE(&open_params, nullptr);
    NT_RETURN_IF_NTSTATUS_FAILED(WdfIoTargetOpen(hid_target.get(), &open_params));

    std::optional<HidPreparsedData> preparsed_data;
    NT_RETURN_IF_NTSTATUS_FAILED(HidPreparsedData::load_from_device(hid_target.get(), hid_operation_timeout, preparsed_data));

    const auto &caps = preparsed_data->caps();
    if (caps.UsagePage != thermal_hid::usage_page || caps.Usage != configuration.collection_usage)
    {
        NT_RETURN_NTSTATUS(STATUS_DEVICE_CONFIGURATION_ERROR);
    }

    thermal_hid::HidValueField input_field{};
    thermal_hid::HidValueField output_field{};
    HIDP_VALUE_CAPS device_id_caps{};
    NT_RETURN_IF_NTSTATUS_FAILED(
        find_value_field(preparsed_data->data(), HidP_Input, {configuration.input_usage, thermal_hid::usage_page}, input_field));
    NT_RETURN_IF_NTSTATUS_FAILED(find_value_caps(preparsed_data->data(),
                                                 HidP_Feature,
                                                 {thermal_hid::usage::device_id, thermal_hid::usage_page},
                                                 &device_id_caps));
    if (configuration.output_usage != 0)
    {
        NT_RETURN_IF_NTSTATUS_FAILED(find_value_field(preparsed_data->data(),
                                                      HidP_Output,
                                                      {configuration.output_usage, thermal_hid::usage_page},
                                                      output_field));
    }

    ThermalHidDevice hardware{configuration,
                              std::move(hid_target),
                              std::move(*preparsed_data),
                              input_field,
                              output_field,
                              device_id_caps};
    NT_RETURN_IF_NTSTATUS_FAILED(hardware.publish_device_id(device));
    output.emplace(std::move(hardware));
    return STATUS_SUCCESS;
}
CATCH_RETURN_NTSTATUS();

NTSTATUS
ThermalHidDevice::publish_device_id(WDFDEVICE device) const noexcept
try
{
    const auto &caps = m_device_id_caps;
    if (caps.IsRange || caps.BitSize != 8 || caps.ReportCount == 0 || caps.ReportCount > thermal_hid::device_id_max_length)
    {
        NT_RETURN_NTSTATUS(STATUS_DEVICE_CONFIGURATION_ERROR);
    }
    std::vector<CHAR> report;
    NT_RETURN_IF_NTSTATUS_FAILED(get_device_id_feature_report(report));
    const auto report_size = static_cast<ULONG>(report.size());
    std::array<CHAR, thermal_hid::device_id_max_length> id{};
    if (caps.ReportCount == 1)
    {
        ULONG character = 0;
        NT_RETURN_IF_NTSTATUS_FAILED(HidP_GetUsageValue(HidP_Feature,
                                                        thermal_hid::usage_page,
                                                        caps.LinkCollection,
                                                        thermal_hid::usage::device_id,
                                                        &character,
                                                        m_preparsed_data.data(),
                                                        report.data(),
                                                        report_size));
        id[0] = static_cast<CHAR>(character);
    }
    else
    {
        NT_RETURN_IF_NTSTATUS_FAILED(HidP_GetUsageValueArray(HidP_Feature,
                                                             thermal_hid::usage_page,
                                                             caps.LinkCollection,
                                                             thermal_hid::usage::device_id,
                                                             id.data(),
                                                             caps.ReportCount,
                                                             m_preparsed_data.data(),
                                                             report.data(),
                                                             report_size));
    }

    auto should_trim = [](CHAR c) { return c == 0 || std::isspace(static_cast<unsigned char>(c)); };
    auto begin = std::find_if_not(id.begin(), id.end(), should_trim);
    auto end = std::find_if_not(id.rbegin(), id.rend(), should_trim).base();
    if (begin >= end)
    {
        NT_RETURN_NTSTATUS(STATUS_DEVICE_DATA_ERROR);
    }

    std::array<WCHAR, id.size() + 1> property_value{};
    std::transform(begin, end, property_value.begin(), [](CHAR c) { return static_cast<WCHAR>(c); });

    WDF_DEVICE_PROPERTY_DATA property;
    WDF_DEVICE_PROPERTY_DATA_INIT(&property, &DEVPKEY_HidThermal_DeviceId);

    const auto property_size = static_cast<ULONG>((std::wcslen(property_value.data()) + 1) * sizeof(WCHAR));
    NT_RETURN_IF_NTSTATUS_FAILED(
        WdfDeviceAssignProperty(device, &property, DEVPROP_TYPE_STRING, property_size, property_value.data()));

    return STATUS_SUCCESS;
}
CATCH_RETURN_NTSTATUS()

NTSTATUS
ThermalHidDevice::get_device_id_feature_report(std::vector<CHAR> &report) const noexcept
try
{
    const auto &caps = m_device_id_caps;
    report.resize(m_preparsed_data.caps().FeatureReportByteLength);
    if (report.empty())
    {
        NT_RETURN_NTSTATUS(STATUS_DEVICE_CONFIGURATION_ERROR);
    }

    const auto report_size = static_cast<ULONG>(report.size());
    NT_RETURN_IF_NTSTATUS_FAILED(
        HidP_InitializeReportForID(HidP_Feature, caps.ReportID, m_preparsed_data.data(), report.data(), report_size));

    WDF_MEMORY_DESCRIPTOR descriptor;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&descriptor, report.data(), report_size);

    WDF_REQUEST_SEND_OPTIONS options;
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, hid_operation_timeout);

    ULONG_PTR bytes_returned = 0;
    NT_RETURN_IF_NTSTATUS_FAILED(WdfIoTargetSendIoctlSynchronously(m_hid_target.get(),
                                                                   nullptr,
                                                                   IOCTL_HID_GET_FEATURE,
                                                                   &descriptor,
                                                                   &descriptor,
                                                                   &options,
                                                                   &bytes_returned));
    if (bytes_returned != report_size || static_cast<UCHAR>(report[0]) != caps.ReportID)
    {
        NT_RETURN_NTSTATUS(STATUS_DEVICE_DATA_ERROR);
    }

    return STATUS_SUCCESS;
}
CATCH_RETURN_NTSTATUS()

NTSTATUS
ThermalHidDevice::set_report_value(std::optional<ULONG> value) const noexcept
try
{
    std::vector<CHAR> report(m_preparsed_data.caps().OutputReportByteLength);
    if (report.empty())
    {
        NT_RETURN_NTSTATUS(STATUS_DEVICE_CONFIGURATION_ERROR);
    }
    const auto report_size = static_cast<ULONG>(report.size());
    const auto &caps = m_output_field.caps;
    const auto &range = m_output_field.range;
    ULONG report_value = 0;
    if (value)
    {
        if (!range.contains(*value))
        {
            NT_RETURN_NTSTATUS(STATUS_INVALID_PARAMETER);
        }
        report_value = *value;
    }
    else
    {
        const auto null_value = range.null_value();
        if (!null_value)
        {
            NT_RETURN_NTSTATUS(STATUS_NOT_SUPPORTED);
        }
        report_value = *null_value;
    }
    NT_RETURN_IF_NTSTATUS_FAILED(
        HidP_InitializeReportForID(HidP_Output, caps.ReportID, m_preparsed_data.data(), report.data(), report_size));
    NT_RETURN_IF_NTSTATUS_FAILED(HidP_SetUsageValue(HidP_Output,
                                                    thermal_hid::usage_page,
                                                    caps.LinkCollection,
                                                    m_configuration.output_usage,
                                                    report_value,
                                                    m_preparsed_data.data(),
                                                    report.data(),
                                                    report_size));
    WDF_MEMORY_DESCRIPTOR descriptor;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&descriptor, report.data(), report_size);
    WDF_REQUEST_SEND_OPTIONS options;
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, hid_operation_timeout);
    NT_RETURN_IF_NTSTATUS_FAILED(
        WdfIoTargetSendWriteSynchronously(m_hid_target.get(), nullptr, &descriptor, nullptr, &options, nullptr));
    return STATUS_SUCCESS;
}
CATCH_RETURN_NTSTATUS();

NTSTATUS
ThermalHidDevice::get_report_value(ULONG *value) const noexcept
try
{
    const auto &caps = m_input_field.caps;
    std::vector<CHAR> report(m_preparsed_data.caps().InputReportByteLength);
    if (report.empty())
    {
        NT_RETURN_NTSTATUS(STATUS_DEVICE_CONFIGURATION_ERROR);
    }
    const auto report_size = static_cast<ULONG>(report.size());
    NT_RETURN_IF_NTSTATUS_FAILED(
        HidP_InitializeReportForID(HidP_Input, caps.ReportID, m_preparsed_data.data(), report.data(), report_size));

    WDF_MEMORY_DESCRIPTOR descriptor;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&descriptor, report.data(), report_size);

    WDF_REQUEST_SEND_OPTIONS options;
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, hid_operation_timeout);
    ULONG_PTR bytes_returned = 0;
    NT_RETURN_IF_NTSTATUS_FAILED(WdfIoTargetSendIoctlSynchronously(m_hid_target.get(),
                                                                   nullptr,
                                                                   IOCTL_HID_GET_INPUT_REPORT,
                                                                   &descriptor,
                                                                   &descriptor,
                                                                   &options,
                                                                   &bytes_returned));
    if (bytes_returned != report_size || static_cast<UCHAR>(report[0]) != caps.ReportID)
    {
        NT_RETURN_NTSTATUS(STATUS_DEVICE_DATA_ERROR);
    }
    return parse_input_report(report, value);
}
CATCH_RETURN_NTSTATUS();

NTSTATUS
ThermalHidDevice::parse_input_report(std::span<CHAR> report, ULONG *value) const noexcept
{
    const auto &caps = m_input_field.caps;
    if (report.size() != m_preparsed_data.caps().InputReportByteLength || report.empty() ||
        static_cast<UCHAR>(report[0]) != caps.ReportID)
    {
        NT_RETURN_NTSTATUS(STATUS_DEVICE_DATA_ERROR);
    }
    ULONG raw_value = 0;
    NT_RETURN_IF_NTSTATUS_FAILED(HidP_GetUsageValue(HidP_Input,
                                                    thermal_hid::usage_page,
                                                    caps.LinkCollection,
                                                    m_configuration.input_usage,
                                                    &raw_value,
                                                    m_preparsed_data.data(),
                                                    report.data(),
                                                    static_cast<ULONG>(report.size())));

    const auto &range = m_input_field.range;
    if (!range.contains(raw_value))
    {
        NT_RETURN_NTSTATUS(range.has_null ? STATUS_DEVICE_NOT_READY : STATUS_DEVICE_DATA_ERROR);
    }
    *value = raw_value;
    return STATUS_SUCCESS;
}
