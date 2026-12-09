#pragma once

#include <acpiioct.h>
#include <windows.h>

#include "..\thermal_common\thermal_hid_properties.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace acpi_hid_thermal
{

// TODO - this DSM GUID / function / revision are not final and may need to be changed - in particular, we may want to
//        consider extending the existing thermal management DSM with this functionality (and renumber as appropriate for that)
// {519e44ba-6191-4f03-815e-3d4434bb0f8a}
inline constexpr GUID binding_dsm_guid = {0x519e44ba, 0x6191, 0x4f03, {0x81, 0x5e, 0x3d, 0x44, 0x34, 0xbb, 0x0f, 0x8a}};
inline constexpr ULONG binding_revision = 1;
inline constexpr ULONG binding_function = 10;

struct HidAcpiBinding
{
    std::wstring transport_path;
    std::wstring sensor_id;
};

namespace detail
{

inline constexpr std::size_t argument_header_size = offsetof(ACPI_METHOD_ARGUMENT_V1, Data);
inline constexpr std::size_t output_header_size = offsetof(ACPI_EVAL_OUTPUT_BUFFER_V1, Argument);

inline constexpr std::size_t
argument_size(std::size_t length)
{
    return argument_header_size + (length < sizeof(ULONG) ? sizeof(ULONG) : length);
}

template <typename T>
inline T
load(std::span<const uint8_t> bytes, std::size_t offset)
{
    T value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

struct Argument
{
    USHORT type;
    std::span<const uint8_t> data;
};

template <std::size_t Count>
inline std::optional<std::array<Argument, Count>>
read_output(std::span<const uint8_t> bytes)
{
    if (bytes.size() < output_header_size ||
        load<ULONG>(bytes, offsetof(ACPI_EVAL_OUTPUT_BUFFER_V1, Signature)) != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE_V1 ||
        load<ULONG>(bytes, offsetof(ACPI_EVAL_OUTPUT_BUFFER_V1, Count)) != Count)
    {
        return std::nullopt;
    }
    const auto length = load<ULONG>(bytes, offsetof(ACPI_EVAL_OUTPUT_BUFFER_V1, Length));
    if (length < output_header_size || length > bytes.size())
    {
        return std::nullopt;
    }

    bytes = bytes.first(length);
    auto offset = output_header_size;
    std::array<Argument, Count> arguments{};
    for (auto &argument : arguments)
    {
        if (bytes.size() - offset < argument_size(0))
        {
            return std::nullopt;
        }
        const auto data_length = load<USHORT>(bytes, offset + offsetof(ACPI_METHOD_ARGUMENT_V1, DataLength));
        const auto size = argument_size(data_length);
        if (size > bytes.size() - offset)
        {
            return std::nullopt;
        }
        argument = {load<USHORT>(bytes, offset + offsetof(ACPI_METHOD_ARGUMENT_V1, Type)),
                    bytes.subspan(offset + argument_header_size, data_length)};
        offset += size;
    }
    if (offset != bytes.size())
    {
        return std::nullopt;
    }
    return arguments;
}

inline std::optional<std::wstring>
read_string(const Argument &argument)
{
    // ACPI_METHOD_ARGUMENT_STRING DataLength includes exactly one trailing NUL.
    if (argument.type != ACPI_METHOD_ARGUMENT_STRING || argument.data.size() < 2 || argument.data.back() != 0)
    {
        return std::nullopt;
    }

    std::wstring result;
    result.reserve(argument.data.size() - 1);
    std::transform(argument.data.begin(), argument.data.end() - 1, std::back_inserter(result), [](uint8_t c) {
        return static_cast<wchar_t>(c);
    });

    return result;
}

} // namespace detail

// Create a payload for IOCTL_ACPI_EVAL_METHOD_V1 that calls the _DSM method with the specified function index
inline std::vector<uint8_t>
make_dsm_input(ULONG function)
{
    constexpr auto arguments_size =
        detail::argument_size(sizeof(GUID)) + 2 * detail::argument_size(sizeof(ULONG)) + detail::argument_size(0);
    constexpr auto header_size = offsetof(ACPI_EVAL_INPUT_BUFFER_COMPLEX_V1, Argument);
    std::vector<uint8_t> bytes(header_size + arguments_size);
    ACPI_EVAL_INPUT_BUFFER_COMPLEX_V1 header{};
    header.Signature = ACPI_EVAL_INPUT_BUFFER_COMPLEX_SIGNATURE_V1;
    // Size describes only the Argument array, not the whole payload
    header.Size = static_cast<ULONG>(arguments_size);
    header.ArgumentCount = 4;
    std::memcpy(header.MethodName, "_DSM", sizeof(header.MethodName));

    std::memcpy(bytes.data(), &header, header_size);

    auto offset = header_size;
    const auto append = [&](USHORT type, const void *data, USHORT length) {
        ACPI_METHOD_ARGUMENT_V1 argument{};
        argument.Type = type;
        argument.DataLength = length;
        std::memcpy(bytes.data() + offset, &argument, detail::argument_header_size);
        if (length != 0)
        {
            std::memcpy(bytes.data() + offset + detail::argument_header_size, data, length);
        }
        offset += detail::argument_size(length);
    };

    append(ACPI_METHOD_ARGUMENT_BUFFER, &binding_dsm_guid, sizeof(binding_dsm_guid));
    append(ACPI_METHOD_ARGUMENT_INTEGER, &binding_revision, sizeof(binding_revision));
    append(ACPI_METHOD_ARGUMENT_INTEGER, &function, sizeof(function));
    append(ACPI_METHOD_ARGUMENT_PACKAGE_EX, nullptr, 0);

    return bytes;
}

inline bool
supports_binding_function(std::span<const uint8_t> output)
{
    const auto arguments = detail::read_output<1>(output);
    if (!arguments)
    {
        return false;
    }
    const auto &argument = arguments->front();
    // note - _DSM returns an array of bitflags indicating which functions are supported by the device
    //        byte 1 & 0x04 indicates support for function *10*.
    // TODO - what function ID we use for this is probably going to have to change when we reconcile this with
    //        existing thermal management _DSMs
    return argument.type == ACPI_METHOD_ARGUMENT_BUFFER && argument.data.size() >= 2 && (argument.data[0] & 0x01) != 0 &&
           (argument.data[1] & 0x04) != 0;
}

inline std::optional<HidAcpiBinding>
parse_binding(std::span<const uint8_t> output)
{
    // We expect two string arguments: the ACPI path to the bus and the sensor ID.
    const auto arguments = detail::read_output<2>(output);
    if (!arguments)
    {
        return std::nullopt;
    }
    auto path = detail::read_string((*arguments)[0]);
    auto sensor = detail::read_string((*arguments)[1]);
    if (!path || !sensor || sensor->size() > thermal_hid::device_id_max_length || std::iswspace(sensor->front()) ||
        std::iswspace(sensor->back()))
    {
        return std::nullopt;
    }

    return HidAcpiBinding{std::move(*path), std::move(*sensor)};
}

} // namespace acpi_hid_thermal
