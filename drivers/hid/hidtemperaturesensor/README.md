# HID temperature sensor driver

`hidtemperaturesensor` is a UMDF HID client driver that exposes a HID-based
temperature sensor through the same `IOCTL_THERMAL_READ_TEMPERATURE` contract
that Windows uses for temperature sensors, but under a different device
interface GUID:

```text
GUID_DEVINTERFACE_HIDTEMPERATURESENSOR
{40B2A314-3417-4684-9280-7E7CD5645C4D}
```

The driver does **not** expose `GUID_DEVINTERFACE_TEMPERATURE_SENSOR` directly.
Windows expects that interface on an ACPI thermal-zone device, whereas HID
collections are enumerated by the HID transport. The companion
[`acpihidtemperaturesensor`](../acpihidtemperaturesensor/) driver bridges an
ACPI-enumerated device to this HID interface.

## Device matching

To load this driver, the HID report descriptor must  expose a top-level Application
Collection with usage page `0xFFED` and usage `0x0001`.

These are temporary vendor-defined usages and will need to change when we get this standardized.

Because this matches only on usage page//usage, this driver cannot be shipped 3rd party as written;
it needs to be inboxed to ship publicly.

## HID report shape

The collection must provide a single input report containing the current temperature
and a single feature report containing the sensor identity and reporting configuration.
All usages below are on usage page `0xFFED`.

| Report | Usage | Name | Value |
| --- | --- | --- | --- |
| Input | `0x0021` | Sensor temperature | Current temperature in decikelvin (0.1 K). |
| Feature | `0x0010` | Device ID | An ASCII identifier, 1-32 bytes. |
| Feature | `0x0022` | Minimum temperature | Inclusive lower bound of the reporting window, in decikelvin. |
| Feature | `0x0023` | Maximum temperature | Inclusive upper bound of the reporting window, in decikelvin. |
| Feature | `0x0024` | Read timeout | Relative timeout in milliseconds; HID null means no timeout. |


```text
Input:   [report ID] [temperature]
Feature: [report ID] [device ID bytes] [minimum] [maximum] [timeout]
```

Temperatures must be in decikelvin. Timeout must be nullable. The device ID must be a string that is unique
among all temperature sensor top-level collections on the device.  This ID will be published on the device
as DEVPKEY_HidThermal_DeviceId.

### Reporting window and timeout

Reports can be either requested immediately or programmed to be returned asynchronously when the temperature
sensor's value leaves some 'reporting window'.

Immediate reads are done by just requesting the input report.  Async reads are done by writing the feature report:
provide a minimum and maximum temperature and a timeout.  A null timeout means "wait forever".

The device must emit a report when any of the following conditions are met:
- the temperature falls below the minimum
- the temperature rises above the maximum
- the timeout expires

## IOCTL contract

Clients open `GUID_DEVINTERFACE_HIDTEMPERATURESENSOR` and send
`IOCTL_THERMAL_READ_TEMPERATURE`, which is documented [here](https://learn.microsoft.com/en-us/windows-hardware/design/device-experiences/ioctl-thermal-read-temperature)
