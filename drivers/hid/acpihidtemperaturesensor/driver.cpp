#include <windows.h>

#include <wdf.h>

#include "Trace.h"
#include "proxy_device.h"

extern "C" DRIVER_INITIALIZE DriverEntry;
EVT_WDF_OBJECT_CONTEXT_CLEANUP AcpiHidTemperatureSensorDriverCleanup;
EVT_WDF_DRIVER_DEVICE_ADD AcpiHidTemperatureSensorDeviceAdd;

_Use_decl_annotations_ NTSTATUS
AcpiHidTemperatureSensorDeviceAdd(WDFDRIVER driver, PWDFDEVICE_INIT device_init)
{
    UNREFERENCED_PARAMETER(driver);
    return AcpiHidTemperatureSensorContext::create(device_init);
}

_Use_decl_annotations_ VOID
AcpiHidTemperatureSensorDriverCleanup(WDFOBJECT driver)
{
    UNREFERENCED_PARAMETER(driver);
    TraceLoggingUnregister(g_hTraceProvider);
}

_Use_decl_annotations_ extern "C" NTSTATUS
DriverEntry(PDRIVER_OBJECT driver_object, PUNICODE_STRING registry_path)
{
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.EvtCleanupCallback = AcpiHidTemperatureSensorDriverCleanup;
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, AcpiHidTemperatureSensorDeviceAdd);

    TraceLoggingRegister(g_hTraceProvider);
    thermal_hid::initialize_logging();
    const auto status = WdfDriverCreate(driver_object, registry_path, &attributes, &config, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status))
    {
        TraceLoggingUnregister(g_hTraceProvider);
    }
    return status;
}
