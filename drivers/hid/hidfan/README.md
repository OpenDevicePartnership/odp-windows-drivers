# HID fan driver

`hidfan` is a UMDF HID client driver that exposes a HID-based fan through
IOCTLs for reading its current speed and setting its target speed.
Clients use the following device interface:

```text
GUID_DEVINTERFACE_HIDFAN
{69F3FC18-EA05-419C-87B8-B07C3ACCE76F}
```

## Device matching

To load this driver, the HID report descriptor must  expose a top-level Application
Collection with usage page `0xFFED` and usage `0002`.

These are temporary vendor-defined usages and will need to change when we get this standardized.

Because this matches only on usage page//usage, this driver cannot be shipped 3rd party as written;
it needs to be inboxed to ship publicly.

## HID report shape

The collection must provide a single input report containing the current fan
speed, a single output report for setting the target speed, and a single
feature report containing the fan identity. All usages below are on usage
page `0xFFED`.

| Report | Usage | Name | Value |
| --- | --- | --- | --- |
| Input | `0x0020` | Fan speed | Current speed in RPM. |
| Output | `0x0020` | Fan speed | Target speed in RPM; HID null restores automatic control if supported. |
| Feature | `0x0010` | Device ID | An ASCII identifier, 1-32 bytes. |

```text
Input:   [report ID] [current RPM]
Output:  [report ID] [target RPM]
Feature: [report ID] [device ID bytes]
```

Speeds must be in RPM. A null speed indicates that the EC should use whatever
algorithm it would use if not programmed to drive the fan, not necessarily that
the fan should stop.  The device ID must be a string that is unique among all fan
top-elevel collections on the device.  THis ID will be published on the device as
DEVPKEY_HidThermal_DeviceId.

## IOCTL contract

Clients open `GUID_DEVINTERFACE_HIDFAN` and use the definitions in
[`hidfan_ioctl.h`](hidfan_ioctl.h):

| IOCTL | Input | Output |
| --- | --- | --- |
| `IOCTL_HIDFAN_GET_FAN_SPEED` | None. | `HidThermalReading`: one `ULONG value` containing current RPM (4 bytes). |
| `IOCTL_HIDFAN_SET_FAN_SPEED` | `HidFanSpeed`: one `ULONG value` containing target RPM (exactly 4 bytes). | None. |

Target RPM must be within the output field's logical range.
`HIDFAN_SPEED_AUTOMATIC` (`0xFFFFFFFF`) requests automatic control and is
translated to the output field's HID null value.