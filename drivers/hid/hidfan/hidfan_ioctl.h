#pragma once

#include <windows.h>
#include <winioctl.h>

inline constexpr GUID GUID_DEVINTERFACE_HIDFAN = {0x69f3fc18, 0xea05, 0x419c, {0x87, 0xb8, 0xb0, 0x7c, 0x3a, 0xcc, 0xe7, 0x6f}};

inline constexpr DWORD IOCTL_HIDFAN_GET_FAN_SPEED = CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_READ_DATA);
inline constexpr DWORD IOCTL_HIDFAN_SET_FAN_SPEED = CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_WRITE_DATA);

inline constexpr ULONG HIDFAN_SPEED_AUTOMATIC = 0xFFFFFFFFUL;

// Fan readings are in RPM.
struct HidThermalReading
{
    ULONG value;
};

static_assert(sizeof(HidThermalReading) == 4);

// RPM within the device's reported range, or HIDFAN_SPEED_AUTOMATIC to restore automatic control if supported.
struct HidFanSpeed
{
    ULONG value;
};

static_assert(sizeof(HidFanSpeed) == 4);
