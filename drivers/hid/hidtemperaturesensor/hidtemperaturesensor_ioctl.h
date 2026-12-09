#pragma once

#include <devioctl.h>
#include <windows.h>

#include <poclass.h>

// Device interface for HID temperature sensor.  Shares the same IOCTL contract as GUID_DEVINTERFACE_TEMPERATURE_SENSOR
// (expecting to receive a THERMAL_WAIT_READ request), but we expose a different interface GUID because Windows expects
// GUID_DEVINTERFACE_TEMPERATURE_SENSOR devices to be loaded on ACPI thermal zones, and HID devices can't be in a thermal
// zone because they're not enumerated by ACPI, they're dynamically enumerated by the HID transport.
//
// The `acpihidtemperaturesensor` driver can be enumerated in ACPI and pointed at an instance of this device to bridge
// between an ACPI thermal zone and this class of HID temperature sensor device.
//
// {40B2A314-3417-4684-9280-7E7CD5645C4D}
//
inline constexpr GUID GUID_DEVINTERFACE_HIDTEMPERATURESENSOR = {
    0x40b2a314, 0x3417, 0x4684, {0x92, 0x80, 0x7e, 0x7c, 0xd5, 0x64, 0x5c, 0x4d}};
