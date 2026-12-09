# ACPI HID temperature sensor proxy

This UMDF 2 / C++20 driver lets an ACPI thermal zone use a separate ACPI sensor
device backed by `hidtemperaturesensor`.

## Firmware contract (provisional)

`example.asl` is a standalone SSDT illustrating both devices. Adapt its namespace
paths, sensor ID, and thermal policy before using it on a machine.

The sensor device uses example hardware ID `ODPH0001`. This ID and the following
binding UUID are temporary - we'll need to establish an official hardware ID and DSM.

The sensor's `_DSM` uses UUID `519e44ba-6191-4f03-815e-3d4434bb0f8a`, revision 1;
we should consider collapsing this into the [existing DSMs](https://learn.microsoft.com/en-us/windows-hardware/drivers/bringup/device-specific-method-for-microsoft-thermal-extensions) before ship.

| Function | Result |
| --- | --- |
| 0 | Supported-function buffer `{ 0x01, 0x04 }` (bits 0 and 10) |
| 10 | Package of two strings: ACPI path to the HID transport, and sensor ID |

For example, on a system that has a HID-I2C device at `\\_SB.OHI2` that advertises
a sensor with the ID `SENSOR0`, function 10 should return
`Package () { "\\_SB.OHI2", "SENSOR0" }`.
Note that `\\_SB.OHI2` in this example names the HID-I2C device, not the I2C controller.

The binding is transport-independent (e.g. HID-I2C, HID-I3C, and a potential future HID-eSPI),
it just requires that the endpoint is represented in the Windows PnP ancestry with `DEVPKEY_Device_BiosDeviceName`.

The firmware path must exactly match the Windows `DEVPKEY_Device_BiosDeviceName`
value, including case and underscores. Sensor IDs are case-sensitive ASCII strings,
1-32 characters, without leading/trailing whitespace. They match
`DEVPKEY_HidThermal_DeviceId`, which the HID driver publishes from its feature
report. This (bus path, device ID) tuple must be unique on the system or the driver will
fail to load.

## Discovery and request handling

The driver registers interface notifications before enumerating
`GUID_DEVINTERFACE_HIDTEMPERATURESENSOR`. It matches the published sensor ID on
the interface's devnode and walks its PnP parents looking for the configured
ACPI namespace path.

- No match: the proxy stays started, but reads fail explicitly. Arrival/removal
  notifications and subsequent failed reads trigger rediscovery.
- Multiple matches: startup fails, or an already-started proxy is marked failed
  without automatic restart (yellow bang). It never chooses the first match.
  This indicates that the EC is not programmed correctly and is always a bug.
- One match: each `IOCTL_THERMAL_READ_TEMPERATURE` is forwarded to the target device.

