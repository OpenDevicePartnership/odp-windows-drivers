#pragma once

#include <cstddef>
#include <devpropdef.h>

namespace thermal_hid
{
inline constexpr std::size_t device_id_max_length = 32;
}

// ASCII EC device ID represented as a DEVPROP_TYPE_STRING on the collection's device node.
// {F2D25054-0A7C-42C9-B9FF-5794FB112D51}
inline constexpr DEVPROPKEY DEVPKEY_HidThermal_DeviceId = {
    {0xf2d25054, 0xa7c, 0x42c9, {0xb9, 0xff, 0x57, 0x94, 0xfb, 0x11, 0x2d, 0x51}}, 2};
