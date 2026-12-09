#pragma once

#include <hidusage.h>

// TODO - these usages are provisional and will need to change when we get a HUTTR proposal finalized
namespace thermal_hid
{
constexpr USAGE usage_page = 0xFFED;

namespace usage
{
constexpr USAGE temperature_sensor_device = 0x0001;
constexpr USAGE fan_device = 0x0002;
constexpr USAGE device_id = 0x0010;
constexpr USAGE fan_speed = 0x0020;
constexpr USAGE sensor_temperature = 0x0021;
constexpr USAGE minimum_temperature = 0x0022;
constexpr USAGE maximum_temperature = 0x0023;
constexpr USAGE read_timeout = 0x0024;
} // namespace usage
} // namespace thermal_hid
