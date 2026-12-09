#include "fan_device.h"

#include <utility>

#include <wil/nt_result_macros.h>

#include "Trace.h"
#include "hidfan_ioctl.h"
#include "thermal_hid_usages.h"

_Use_decl_annotations_ NTSTATUS
FanDeviceContext::create(WDFDRIVER driver, PWDFDEVICE_INIT device_init) noexcept
try
{
    UNREFERENCED_PARAMETER(driver);

    WdfDeviceInitSetPowerPolicyOwnership(device_init, FALSE);

    WDF_PNPPOWER_EVENT_CALLBACKS pnp_callbacks;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp_callbacks);
    pnp_callbacks.EvtDevicePrepareHardware = on_prepare_hardware;
    pnp_callbacks.EvtDeviceReleaseHardware = on_release_hardware;

    WdfDeviceInitSetPnpPowerEventCallbacks(device_init, &pnp_callbacks);

    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, FanDeviceContext);
    attributes.EvtDestroyCallback = on_destroy;

    WDFDEVICE device;
    NT_RETURN_IF_NTSTATUS_FAILED(WdfDeviceCreate(&device_init, &attributes, &device));
    new (GetFanDeviceContext(device)) FanDeviceContext{};

    WDF_IO_QUEUE_CONFIG queue_config;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue_config, WdfIoQueueDispatchParallel);
    queue_config.EvtIoDeviceControl = on_ioctl;
    queue_config.PowerManaged = WdfFalse;

    WDF_OBJECT_ATTRIBUTES queue_attributes;
    WDF_OBJECT_ATTRIBUTES_INIT(&queue_attributes);
    queue_attributes.ExecutionLevel = WdfExecutionLevelPassive;

    NT_RETURN_IF_NTSTATUS_FAILED(WdfIoQueueCreate(device, &queue_config, &queue_attributes, WDF_NO_HANDLE));
    NT_RETURN_IF_NTSTATUS_FAILED(WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_HIDFAN, nullptr));
    return STATUS_SUCCESS;
}
CATCH_RETURN_NTSTATUS()

_Use_decl_annotations_ VOID
FanDeviceContext::on_destroy(WDFOBJECT object)
{
    GetFanDeviceContext(object)->~FanDeviceContext();
}

_Use_decl_annotations_ NTSTATUS
FanDeviceContext::on_prepare_hardware(WDFDEVICE device, WDFCMRESLIST resources_raw, WDFCMRESLIST resources_translated)
try
{
    UNREFERENCED_PARAMETER(resources_raw);
    UNREFERENCED_PARAMETER(resources_translated);
    auto *context = GetFanDeviceContext(device);
    auto lock = std::scoped_lock(context->m_device_lock);
    std::optional<ThermalHidDevice> hardware;
    NT_RETURN_IF_NTSTATUS_FAILED(
        ThermalHidDevice::initialize(device,
                                     {thermal_hid::usage::fan_device, thermal_hid::usage::fan_speed, thermal_hid::usage::fan_speed},
                                     hardware));
    context->m_hardware = std::move(hardware);
    return STATUS_SUCCESS;
}
CATCH_RETURN_NTSTATUS();

_Use_decl_annotations_ NTSTATUS
FanDeviceContext::on_release_hardware(WDFDEVICE device, WDFCMRESLIST resources_translated)
{
    UNREFERENCED_PARAMETER(resources_translated);
    auto *context = GetFanDeviceContext(device);
    auto lock = std::scoped_lock(context->m_device_lock);
    context->m_hardware.reset();
    return STATUS_SUCCESS;
}

_Use_decl_annotations_ VOID
FanDeviceContext::on_ioctl(
    WDFQUEUE queue, WDFREQUEST request, size_t output_buffer_length, size_t input_buffer_length, ULONG ioctl_code)
{
    auto *context = GetFanDeviceContext(WdfIoQueueGetDevice(queue));
    ULONG_PTR information = 0;
    const NTSTATUS status = [&]() -> NTSTATUS {
        auto lock = std::scoped_lock(context->m_device_lock);
        switch (ioctl_code)
        {
        case IOCTL_HIDFAN_SET_FAN_SPEED: {
            if (input_buffer_length != sizeof(HidFanSpeed))
            {
                NT_RETURN_NTSTATUS(STATUS_BUFFER_TOO_SMALL);
            }
            if (output_buffer_length != 0)
            {
                NT_RETURN_NTSTATUS(STATUS_INVALID_PARAMETER);
            }
            HidFanSpeed *input = nullptr;
            NT_RETURN_IF_NTSTATUS_FAILED(
                WdfRequestRetrieveInputBuffer(request, sizeof(*input), reinterpret_cast<void **>(&input), nullptr));
            if (!context->m_hardware)
            {
                NT_RETURN_NTSTATUS(STATUS_DEVICE_NOT_READY);
            }
            return context->m_hardware->set_report_value(
                input->value == HIDFAN_SPEED_AUTOMATIC ? std::nullopt : std::optional<ULONG>{input->value});
        }
        case IOCTL_HIDFAN_GET_FAN_SPEED: {
            if (input_buffer_length != 0)
            {
                NT_RETURN_NTSTATUS(STATUS_INVALID_PARAMETER);
            }
            HidThermalReading *output = nullptr;
            NT_RETURN_IF_NTSTATUS_FAILED(
                WdfRequestRetrieveOutputBuffer(request, sizeof(*output), reinterpret_cast<void **>(&output), nullptr));
            if (!context->m_hardware)
            {
                NT_RETURN_NTSTATUS(STATUS_DEVICE_NOT_READY);
            }
            ULONG value = 0;
            NT_RETURN_IF_NTSTATUS_FAILED(context->m_hardware->get_report_value(&value));
            output->value = value;
            information = sizeof(*output);
            return STATUS_SUCCESS;
        }
        default:
            NT_RETURN_NTSTATUS(STATUS_INVALID_DEVICE_REQUEST);
        }
    }();
    if (!NT_SUCCESS(status))
    {
        TraceLoggingWrite(g_hTraceProvider,
                          "DeviceControlFailed",
                          TraceLoggingLevel(WINEVENT_LEVEL_ERROR),
                          TraceLoggingValue(ioctl_code, "IoControlCode"),
                          TraceLoggingNTStatus(status));
    }
    WdfRequestCompleteWithInformation(request, status, information);
}
