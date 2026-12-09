#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>

#include <cfgmgr32.h>
#include <initguid.h>

#include <devpkey.h>

#include <algorithm>
#include <array>
#include <format>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

#include <wil/resource.h>

#include "..\..\drivers\hid\hidfan\hidfan_ioctl.h"
#include "..\..\drivers\hid\hidtemperaturesensor\hidtemperaturesensor_ioctl.h"
#include "..\..\drivers\hid\thermal_common\thermal_hid_properties.h"

// For variant visitation
template <typename... T> struct overloaded : T...
{
    using T::operator()...;
};

std::string
to_string(const wchar_t *wstr)
{
    std::string result;
    result.resize(std::wcslen(wstr));
    std::transform(wstr, wstr + std::wcslen(wstr), result.begin(), [](wchar_t c) { return static_cast<char>(c); });
    return result;
}

void
usage()
{
    std::wcout << L"Usage: hidthermalctl [--device INDEX] COMMAND [OPTIONS]\n"
                  L"  list                  List fan/sensor types, device identities, paths, and indices\n"
                  L"  get-fan               Get the current fan speed in RPM\n"
                  L"  set-fan VALUE         Set RPM within the device's supported range, or auto for automatic control\n"
                  L"  get-temperature       Get the current temperature in decikelvin\n"
                  L"    --min VALUE         Inclusive lower bound in decikelvin (default: 0)\n"
                  L"    --max VALUE         Inclusive upper bound in decikelvin (default: ULONG maximum)\n"
                  L"    --timeout MS|infinite  Wait for an out-of-range value or timeout (default: 0, immediate)\n"
                  L"  --proxy               Use standard temperature-sensor interfaces for list/get-temperature\n"
                  L"Run from an elevated terminal. Without --device, selects the first device of the required type.\n"
                  L"Use the index from list with --device to select a particular fan or sensor.\n"
                  L"Use list --proxy for indices used by get-temperature --proxy.\n";
}

ULONG
parse_unsigned(const wchar_t *text)
{
    ULONG result;
    std::wstringstream wss;
    wss << text;
    wss >> result;

    if (text[0] == L'-' || wss.fail() || !wss.eof())
    {
        throw std::runtime_error("Could not parse argument as ULONG");
    }
    return result;
}

namespace Operation
{
enum class DeviceType
{
    Fan,
    Temperature
};

struct Help
{
};
struct List
{
    bool proxy = false;
};
struct Get
{
    std::optional<ULONG> device_index;
    DeviceType type;
    THERMAL_WAIT_READ temperature_wait{THERMAL_WAIT_READ_TIMEOUT_IMMEDIATE, 0, (std::numeric_limits<ULONG>::max)()};
    bool proxy = false;
};
struct Set
{
    std::optional<ULONG> device_index;
    ULONG value;
};

enum class Opcode
{
    Help,
    List,
    GetFan,
    SetFan,
    GetTemperature,
};
} // namespace Operation

using Command = std::variant<Operation::Help, Operation::List, Operation::Get, Operation::Set>;
Command
parse_command(int argc, wchar_t **argv)
{

    std::optional<Operation::Opcode> operation = std::nullopt;
    std::optional<ULONG> device_index;
    std::optional<ULONG> set_value = std::nullopt;
    THERMAL_WAIT_READ temperature_wait{THERMAL_WAIT_READ_TIMEOUT_IMMEDIATE, 0, (std::numeric_limits<ULONG>::max)()};
    bool has_temperature_options = false;
    bool proxy = false;

    int i = 1;
    auto take_int = [&](const char *operation_name) {
        if (i + 1 >= argc)
        {
            throw std::runtime_error(std::format("Expected an integer argument for {}", operation_name));
        }
        i++;
        return parse_unsigned(argv[i]);
    };
    auto update_operation = [&](Operation::Opcode op) {
        if (operation.has_value())
        {
            throw std::runtime_error("Multiple commands specified.");
        }
        operation = op;
    };

    for (; i < argc; i++)
    {
        if ((!std::wcscmp(argv[i], L"--help")) || (!std::wcscmp(argv[i], L"-h")) || (!std::wcscmp(argv[i], L"-?")))
        {
            update_operation(Operation::Opcode::Help);
        }
        else if (!std::wcscmp(argv[i], L"--device"))
        {
            device_index = take_int("device");
        }
        else if (!std::wcscmp(argv[i], L"--proxy"))
        {
            proxy = true;
        }
        else if (!std::wcscmp(argv[i], L"--min"))
        {
            temperature_wait.LowTemperature = take_int("--min");
            has_temperature_options = true;
        }
        else if (!std::wcscmp(argv[i], L"--max"))
        {
            temperature_wait.HighTemperature = take_int("--max");
            has_temperature_options = true;
        }
        else if (!std::wcscmp(argv[i], L"--timeout"))
        {
            if (i + 1 < argc && !std::wcscmp(argv[i + 1], L"infinite"))
            {
                ++i;
                temperature_wait.Timeout = THERMAL_WAIT_READ_TIMEOUT_NONE;
            }
            else
            {
                temperature_wait.Timeout = take_int("--timeout");
            }
            has_temperature_options = true;
        }
        else if (!std::wcscmp(argv[i], L"list"))
        {
            update_operation(Operation::Opcode::List);
        }
        else if (!std::wcscmp(argv[i], L"get-fan"))
        {
            update_operation(Operation::Opcode::GetFan);
        }
        else if (!std::wcscmp(argv[i], L"set-fan"))
        {
            update_operation(Operation::Opcode::SetFan);
            if (i + 1 < argc && !std::wcscmp(argv[i + 1], L"auto"))
            {
                ++i;
                set_value = HIDFAN_SPEED_AUTOMATIC;
            }
            else
            {
                set_value = take_int("set-fan");
            }
        }
        else if (!std::wcscmp(argv[i], L"get-temperature"))
        {
            update_operation(Operation::Opcode::GetTemperature);
        }
        else
        {
            throw std::runtime_error(std::format("Unrecognized argument: {}", to_string(argv[i])));
        }
    }

    const auto opcode = operation.value_or(Operation::Opcode::Help);
    if (has_temperature_options && opcode != Operation::Opcode::GetTemperature)
    {
        throw std::runtime_error("--min, --max, and --timeout require get-temperature");
    }
    if (proxy && opcode != Operation::Opcode::List && opcode != Operation::Opcode::GetTemperature)
    {
        throw std::runtime_error("--proxy requires list or get-temperature");
    }

    switch (opcode)
    {
    case Operation::Opcode::Help:
        return Operation::Help{};
    case Operation::Opcode::List:
        return Operation::List{proxy};
    case Operation::Opcode::GetFan:
        return Operation::Get{device_index, Operation::DeviceType::Fan};
    case Operation::Opcode::SetFan:
        return Operation::Set{device_index, set_value.value()};
    case Operation::Opcode::GetTemperature:
        return Operation::Get{device_index, Operation::DeviceType::Temperature, temperature_wait, proxy};
    default:
        throw std::runtime_error("Unknown command");
    }
}

std::vector<std::wstring>
find_device_paths(GUID interface_guid)
{
    std::vector<std::wstring> devices;
    for (;;)
    {
        ULONG length = 0;
        CONFIGRET result =
            CM_Get_Device_Interface_List_SizeW(&length, &interface_guid, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
        if (result != CR_SUCCESS)
        {
            THROW_WIN32(CM_MapCrToWin32Err(result, ERROR_GEN_FAILURE));
        }

        std::vector<wchar_t> buffer(length);
        result =
            CM_Get_Device_Interface_ListW(&interface_guid, nullptr, buffer.data(), length, CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
        if (result == CR_BUFFER_SMALL)
        {
            continue;
        }
        if (result != CR_SUCCESS)
        {
            THROW_WIN32(CM_MapCrToWin32Err(result, ERROR_GEN_FAILURE));
        }

        for (const wchar_t *path = buffer.data(); *path != L'\0'; path += std::wcslen(path) + 1)
        {
            devices.emplace_back(path);
        }

        return devices;
    }
}

std::wstring
device_identity(const std::wstring &device_path, bool proxy)
{
    DEVPROPTYPE type = 0;
    std::array<wchar_t, MAX_DEVICE_ID_LEN> instance_id{};
    ULONG size = sizeof(instance_id);
    CONFIGRET result = CM_Get_Device_Interface_PropertyW(device_path.c_str(),
                                                         &DEVPKEY_Device_InstanceId,
                                                         &type,
                                                         reinterpret_cast<PBYTE>(instance_id.data()),
                                                         &size,
                                                         0);
    if (result != CR_SUCCESS)
    {
        THROW_WIN32(CM_MapCrToWin32Err(result, ERROR_GEN_FAILURE));
    }
    if (type != DEVPROP_TYPE_STRING || size < sizeof(wchar_t) || size > sizeof(instance_id) || size % sizeof(wchar_t) != 0 ||
        instance_id[size / sizeof(wchar_t) - 1] != L'\0')
    {
        throw std::runtime_error("Invalid device instance ID property");
    }
    if (proxy)
    {
        return instance_id.data();
    }
    DEVINST node = 0;
    result = CM_Locate_DevNodeW(&node, instance_id.data(), CM_LOCATE_DEVNODE_NORMAL);
    if (result != CR_SUCCESS)
    {
        THROW_WIN32(CM_MapCrToWin32Err(result, ERROR_GEN_FAILURE));
    }
    std::array<wchar_t, thermal_hid::device_id_max_length + 1> id{};
    size = sizeof(id);
    result = CM_Get_DevNode_PropertyW(node, &DEVPKEY_HidThermal_DeviceId, &type, reinterpret_cast<PBYTE>(id.data()), &size, 0);
    if (result != CR_SUCCESS)
    {
        THROW_WIN32(CM_MapCrToWin32Err(result, ERROR_GEN_FAILURE));
    }
    if (type != DEVPROP_TYPE_STRING || size < sizeof(wchar_t) || size > sizeof(id) || size % sizeof(wchar_t) != 0 ||
        id[size / sizeof(wchar_t) - 1] != L'\0')
    {
        throw std::runtime_error("Invalid thermal device ID property");
    }
    return id.data();
}

struct Device
{
    Operation::DeviceType type;
    std::wstring path;
    std::wstring id;
};

std::vector<Device>
find_devices(bool proxy)
{
    std::vector<Device> devices;
    auto append = [&](const GUID &guid, Operation::DeviceType type) {
        auto paths = find_device_paths(guid);
        std::sort(paths.begin(), paths.end());
        for (auto &path : paths)
        {
            auto id = device_identity(path, proxy);
            devices.push_back({type, std::move(path), std::move(id)});
        }
    };
    if (proxy)
    {
        append(GUID_DEVINTERFACE_TEMPERATURE_SENSOR, Operation::DeviceType::Temperature);
    }
    else
    {
        append(GUID_DEVINTERFACE_HIDFAN, Operation::DeviceType::Fan);
        append(GUID_DEVINTERFACE_HIDTEMPERATURESENSOR, Operation::DeviceType::Temperature);
    }
    return devices;
}

const Device &
select_device(const std::vector<Device> &devices, std::optional<ULONG> index, Operation::DeviceType type)
{
    if (index)
    {
        if (*index >= devices.size())
        {
            throw std::runtime_error("Device index is out of range; use list to see available devices");
        }
        const auto &device = devices.at(*index);
        if (device.type != type)
        {
            throw std::runtime_error("Selected device is the wrong type for this command");
        }
        return device;
    }
    const auto device =
        std::find_if(devices.begin(), devices.end(), [&](const Device &candidate) { return candidate.type == type; });
    if (device == devices.end())
    {
        throw std::runtime_error(type == Operation::DeviceType::Fan ? "No HID fan devices found"
                                                                    : "No HID temperature sensor devices found");
    }
    return *device;
}

wil::unique_hfile
open_device(const std::wstring &device_path, bool write)
{
    wil::unique_hfile device{CreateFileW(device_path.c_str(),
                                         write ? GENERIC_WRITE : GENERIC_READ,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE,
                                         nullptr,
                                         OPEN_EXISTING,
                                         FILE_ATTRIBUTE_NORMAL,
                                         nullptr)};
    if (!device)
    {
        throw std::runtime_error(std::format("Opening device failed with error (try running as admin) {}", GetLastError()));
    }
    return device;
}

int
wmain(int argc, wchar_t **argv)
try
{
    Command cmd = parse_command(argc, argv);
    if (std::holds_alternative<Operation::Help>(cmd))
    {
        usage();
        return 0;
    }

    const bool proxy = std::visit(overloaded{[](Operation::List list) { return list.proxy; },
                                             [](Operation::Get get) { return get.proxy; },
                                             [](const auto &) { return false; }},
                                  cmd);
    const auto devices = find_devices(proxy);
    if (devices.empty())
    {
        throw std::runtime_error(proxy ? "No standard temperature sensor devices found"
                                       : "No HID fan or temperature sensor devices found");
    }

    std::visit(overloaded{[&](Operation::List) {
                              for (size_t index = 0; index < devices.size(); ++index)
                              {
                                  const auto &device = devices[index];
                                  const auto type =
                                      device.type == Operation::DeviceType::Fan
                                          ? L"fan"
                                          : (proxy ? L"temperature-sensor (standard interface)" : L"temperature-sensor");
                                  std::wcout << std::format(L"[{}] {} \"{}\"\n  {}\n", index, type, device.id, device.path);
                              }
                          },
                          [&](Operation::Get get) {
                              const auto &selected = select_device(devices, get.device_index, get.type);
                              wil::unique_hfile device = open_device(selected.path, false);
                              ULONG value = 0;
                              DWORD bytes_returned = 0;
                              const DWORD ioctl = [&]() -> DWORD {
                                  switch (get.type)
                                  {
                                  case Operation::DeviceType::Fan:
                                      return IOCTL_HIDFAN_GET_FAN_SPEED;
                                  case Operation::DeviceType::Temperature:
                                      return IOCTL_THERMAL_READ_TEMPERATURE;
                                  default:
                                      throw std::runtime_error("Unrecognized device type");
                                  }
                              }();
                              const bool temperature = get.type == Operation::DeviceType::Temperature;
                              THROW_IF_WIN32_BOOL_FALSE(DeviceIoControl(device.get(),
                                                                        ioctl,
                                                                        temperature ? &get.temperature_wait : nullptr,
                                                                        temperature ? sizeof(get.temperature_wait) : 0,
                                                                        &value,
                                                                        sizeof(value),
                                                                        &bytes_returned,
                                                                        nullptr));
                              if (bytes_returned != sizeof(value))
                              {
                                  throw std::runtime_error(std::format("Unexpected driver response size: {}", bytes_returned));
                              }

                              switch (get.type)
                              {
                              case Operation::DeviceType::Fan:
                                  std::wcout << std::format(L"Fan speed: {} RPM\n", value);
                                  break;
                              case Operation::DeviceType::Temperature:
                                  std::wcout << std::format(L"Temperature: {} decikelvin\n", value);
                                  break;
                              }
                          },
                          [&](Operation::Set set) {
                              const auto &selected = select_device(devices, set.device_index, Operation::DeviceType::Fan);
                              wil::unique_hfile device = open_device(selected.path, true);
                              HidFanSpeed speed{set.value};
                              DWORD bytes_returned = 0;
                              THROW_IF_WIN32_BOOL_FALSE(DeviceIoControl(device.get(),
                                                                        IOCTL_HIDFAN_SET_FAN_SPEED,
                                                                        &speed,
                                                                        sizeof(speed),
                                                                        nullptr,
                                                                        0,
                                                                        &bytes_returned,
                                                                        nullptr));
                              if (set.value == HIDFAN_SPEED_AUTOMATIC)
                              {
                                  std::wcout << L"Fan automatic control restored\n";
                              }
                              else
                              {
                                  std::wcout << std::format(L"Fan speed set to: {} RPM\n", set.value);
                              }
                          },
                          [&](Operation::Help) { usage(); }},
               cmd);

    return 0;
}
catch (const std::exception &ex)
{
    std::cerr << "Failed: " << ex.what() << "\n";
    return -1;
}
