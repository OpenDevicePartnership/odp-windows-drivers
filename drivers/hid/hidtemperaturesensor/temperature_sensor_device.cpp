#include "temperature_sensor_device.h"

#include <algorithm>
#include <tuple>
#include <utility>
#include <vector>

#include <wil/nt_result_macros.h>

#include "Trace.h"
#include "hidtemperaturesensor_ioctl.h"
#include "temperature_sensor_values.h"
#include "thermal_hid_usages.h"

namespace
{

constexpr LONGLONG
relative_timeout_in_seconds(ULONGLONG seconds)
{
    return seconds * -1 * WDF_TIMEOUT_TO_SEC;
}

constexpr LONGLONG hid_operation_timeout = relative_timeout_in_seconds(5);

struct ThermalWaitContext
{
    ULONG minimum;
    ULONG maximum;
    ULONGLONG started;
    std::optional<ULONGLONG> deadline;
};

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(ThermalWaitContext, GetThermalWaitContext)

ULONGLONG
sample_time() noexcept
{
    ULONGLONG ticks;
    QueryInterruptTimePrecise(&ticks);
    return ticks;
}

} // namespace

_Use_decl_annotations_ NTSTATUS
TemperatureSensorContext::create(WDFDRIVER driver, PWDFDEVICE_INIT device_init)
{
    UNREFERENCED_PARAMETER(driver);

    WdfDeviceInitSetPowerPolicyOwnership(device_init, FALSE);

    WDF_PNPPOWER_EVENT_CALLBACKS pnp_callbacks;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp_callbacks);
    pnp_callbacks.EvtDevicePrepareHardware = on_prepare_hardware;
    pnp_callbacks.EvtDeviceReleaseHardware = on_release_hardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(device_init, &pnp_callbacks);

    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, TemperatureSensorContext);
    attributes.EvtDestroyCallback = on_destroy;

    WDFDEVICE device;
    NT_RETURN_IF_NTSTATUS_FAILED(WdfDeviceCreate(&device_init, &attributes, &device));

    auto *context = new (GetTemperatureSensorContext(device)) TemperatureSensorContext{};
    WDF_WORKITEM_CONFIG work_item_config;
    WDF_WORKITEM_CONFIG_INIT(&work_item_config, on_thermal_work_item);
    work_item_config.AutomaticSerialization = FALSE;

    WDF_OBJECT_ATTRIBUTES work_item_attributes;
    WDF_OBJECT_ATTRIBUTES_INIT(&work_item_attributes);
    work_item_attributes.ParentObject = device;
    NT_RETURN_IF_NTSTATUS_FAILED(WdfWorkItemCreate(&work_item_config, &work_item_attributes, &context->m_thermal_work_item));

    WDF_IO_QUEUE_CONFIG wait_queue_config;
    WDF_IO_QUEUE_CONFIG_INIT(&wait_queue_config, WdfIoQueueDispatchManual);
    wait_queue_config.PowerManaged = WdfFalse;
    wait_queue_config.EvtIoCanceledOnQueue = on_wait_cancelled;
    NT_RETURN_IF_NTSTATUS_FAILED(WdfIoQueueCreate(device, &wait_queue_config, WDF_NO_OBJECT_ATTRIBUTES, &context->m_thermal_queue));

    WDF_TIMER_CONFIG timer_config;
    WDF_TIMER_CONFIG_INIT(&timer_config, on_thermal_timer);
    timer_config.AutomaticSerialization = FALSE;

    WDF_OBJECT_ATTRIBUTES timer_attributes;
    WDF_OBJECT_ATTRIBUTES_INIT(&timer_attributes);
    timer_attributes.ParentObject = device;
    timer_attributes.ExecutionLevel = WdfExecutionLevelPassive;
    NT_RETURN_IF_NTSTATUS_FAILED(WdfTimerCreate(&timer_config, &timer_attributes, &context->m_thermal_timer));

    WDF_IO_QUEUE_CONFIG queue_config;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue_config, WdfIoQueueDispatchParallel);
    queue_config.EvtIoDeviceControl = on_ioctl;
    queue_config.PowerManaged = WdfFalse;

    WDF_OBJECT_ATTRIBUTES queue_attributes;
    WDF_OBJECT_ATTRIBUTES_INIT(&queue_attributes);
    queue_attributes.ExecutionLevel = WdfExecutionLevelPassive;

    NT_RETURN_IF_NTSTATUS_FAILED(WdfIoQueueCreate(device, &queue_config, &queue_attributes, WDF_NO_HANDLE));
    NT_RETURN_IF_NTSTATUS_FAILED(WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_HIDTEMPERATURESENSOR, nullptr));

    return STATUS_SUCCESS;
}

_Use_decl_annotations_ VOID
TemperatureSensorContext::on_destroy(WDFOBJECT object)
{
    GetTemperatureSensorContext(object)->~TemperatureSensorContext();
}

_Use_decl_annotations_ VOID
TemperatureSensorContext::on_ioctl(
    WDFQUEUE queue, WDFREQUEST request, size_t output_buffer_length, size_t input_buffer_length, ULONG ioctl_code)
{
    UNREFERENCED_PARAMETER(output_buffer_length);
    UNREFERENCED_PARAMETER(input_buffer_length);
    auto *context = GetTemperatureSensorContext(WdfIoQueueGetDevice(queue));

    ULONG information = 0;

    const NTSTATUS status = [&]() {
        switch (ioctl_code)
        {
        case IOCTL_THERMAL_READ_TEMPERATURE: {
            const NTSTATUS result = context->read_temperature(request);
            if (result == STATUS_SUCCESS)
            {
                information = sizeof(ULONG);
            }

            return result;
        }
        default:
            NT_RETURN_NTSTATUS(STATUS_INVALID_DEVICE_REQUEST);
        }
    }();

    if (status == STATUS_PENDING)
    {
        return;
    }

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

_Use_decl_annotations_ NTSTATUS
TemperatureSensorContext::on_prepare_hardware(WDFDEVICE device, WDFCMRESLIST resources_raw, WDFCMRESLIST resources_translated)
try
{
    UNREFERENCED_PARAMETER(resources_raw);
    UNREFERENCED_PARAMETER(resources_translated);

    auto *context = GetTemperatureSensorContext(device);
    auto lock = std::scoped_lock(context->m_device_lock);
    std::optional<ThermalHidDevice> hid;
    NT_RETURN_IF_NTSTATUS_FAILED(
        ThermalHidDevice::initialize(device,
                                     {thermal_hid::usage::temperature_sensor_device, thermal_hid::usage::sensor_temperature, 0},
                                     hid));
    HardwareState hardware{std::move(*hid)};

    for (auto [usage, field] : {std::pair{thermal_hid::usage::minimum_temperature, &hardware.minimum_temperature},
                                std::pair{thermal_hid::usage::maximum_temperature, &hardware.maximum_temperature},
                                std::pair{thermal_hid::usage::read_timeout, &hardware.read_timeout}})
    {
        NT_RETURN_IF_NTSTATUS_FAILED(ThermalHidDevice::find_value_field(hardware.hid.preparsed_data().data(),
                                                                        HidP_Feature,
                                                                        {usage, thermal_hid::usage_page},
                                                                        *field));
        if (field->caps.ReportID != hardware.hid.device_id_caps().ReportID)
        {
            NT_RETURN_NTSTATUS(STATUS_DEVICE_CONFIGURATION_ERROR);
        }
    }

    if (!thermal_hid::sensor_read_timeout(hardware.read_timeout.range, std::nullopt, 0))
    {
        NT_RETURN_NTSTATUS(STATUS_DEVICE_CONFIGURATION_ERROR);
    }

    WDF_OBJECT_ATTRIBUTES read_attributes;
    WDF_OBJECT_ATTRIBUTES_INIT(&read_attributes);
    read_attributes.ParentObject = hardware.hid.target();

    NT_RETURN_IF_NTSTATUS_FAILED(WdfRequestCreate(&read_attributes, hardware.hid.target(), hardware.read_request.put()));
    NT_RETURN_IF_NTSTATUS_FAILED(WdfMemoryCreate(&read_attributes,
                                                 NonPagedPoolNx,
                                                 0,
                                                 hardware.hid.preparsed_data().caps().InputReportByteLength,
                                                 hardware.read_memory.put(),
                                                 nullptr));

    {
        auto completion_lock = std::scoped_lock(context->m_read_completion_lock);
        context->m_read_completion.reset();
    }
    context->m_thermal_stopping = false;
    WdfIoQueueStart(context->m_thermal_queue);
    context->m_hardware.emplace(std::move(hardware));

    return STATUS_SUCCESS;
}
CATCH_RETURN_NTSTATUS();

_Use_decl_annotations_ NTSTATUS
TemperatureSensorContext::on_release_hardware(WDFDEVICE device, WDFCMRESLIST resources_translated)
{
    UNREFERENCED_PARAMETER(resources_translated);

    auto *context = GetTemperatureSensorContext(device);
    {
        auto lock = std::scoped_lock(context->m_device_lock);
        context->m_thermal_stopping = true;
    }

    WdfTimerStop(context->m_thermal_timer, TRUE);

    if (context->m_hardware)
    {
        WdfIoTargetStop(context->m_hardware->hid.target(), WdfIoTargetCancelSentIo);
    }

    WdfIoQueuePurgeSynchronously(context->m_thermal_queue);
    WdfWorkItemFlush(context->m_thermal_work_item);

    auto lock = std::scoped_lock(context->m_device_lock);
    context->m_hardware.reset();

    return STATUS_SUCCESS;
}

NTSTATUS
TemperatureSensorContext::read_temperature(WDFREQUEST request) noexcept
{
    const auto started = sample_time();
    auto lock = std::scoped_lock(m_device_lock);
    if (!m_hardware || m_thermal_stopping)
    {
        NT_RETURN_NTSTATUS(STATUS_DEVICE_NOT_READY);
    }

    THERMAL_WAIT_READ *read_params = nullptr;
    NT_RETURN_IF_NTSTATUS_FAILED(
        WdfRequestRetrieveInputBuffer(request, sizeof(*read_params), reinterpret_cast<void **>(&read_params), nullptr));

    ULONG *output = nullptr;
    NT_RETURN_IF_NTSTATUS_FAILED(
        WdfRequestRetrieveOutputBuffer(request, sizeof(*output), reinterpret_cast<void **>(&output), nullptr));
    if (read_params->Timeout == THERMAL_WAIT_READ_TIMEOUT_IMMEDIATE)
    {
        return m_hardware->hid.get_report_value(output);
    }

    const auto &hardware = *m_hardware;
    if (!thermal_hid::sensor_reporting_window(read_params->LowTemperature,
                                              read_params->HighTemperature,
                                              hardware.minimum_temperature.range,
                                              hardware.maximum_temperature.range,
                                              hardware.hid.input_field().range))
    {
        NT_RETURN_NTSTATUS(STATUS_NOT_SUPPORTED);
    }

    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, ThermalWaitContext);

    ThermalWaitContext *wait = nullptr;
    NT_RETURN_IF_NTSTATUS_FAILED(WdfObjectAllocateContext(request, &attributes, reinterpret_cast<void **>(&wait)));

    new (wait) ThermalWaitContext{
        read_params->LowTemperature,
        read_params->HighTemperature,
        started,
        read_params->Timeout == THERMAL_WAIT_READ_TIMEOUT_NONE
            ? std::nullopt
            : std::optional{started + static_cast<ULONGLONG>(read_params->Timeout) * thermal_hid::sensor_ticks_per_ms}};

    NT_RETURN_IF_NTSTATUS_FAILED(WdfRequestForwardToIoQueue(request, m_thermal_queue));
    WdfWorkItemEnqueue(m_thermal_work_item);

    return STATUS_PENDING;
}

NTSTATUS
TemperatureSensorContext::configure_reporting(const thermal_hid::SensorReadPolicy &requested) noexcept
try
{
    auto &hardware = *m_hardware;
    const auto policy = thermal_hid::sensor_reporting_window(requested.minimum,
                                                             requested.maximum,
                                                             hardware.minimum_temperature.range,
                                                             hardware.maximum_temperature.range,
                                                             hardware.hid.input_field().range);
    if (!policy)
    {
        NT_RETURN_NTSTATUS(STATUS_NOT_SUPPORTED);
    }

    if (hardware.armed_policy != requested)
    {
        std::vector<CHAR> report;
        NT_RETURN_IF_NTSTATUS_FAILED(hardware.hid.get_device_id_feature_report(report));
        const auto report_size = static_cast<ULONG>(report.size());
        const auto timeout = thermal_hid::sensor_read_timeout(hardware.read_timeout.range, requested.deadline, sample_time());
        if (!timeout)
        {
            NT_RETURN_NTSTATUS(STATUS_DEVICE_CONFIGURATION_ERROR);
        }

        for (auto [caps, usage, value] : {std::tuple{&hardware.minimum_temperature.caps,
                                                     thermal_hid::usage::minimum_temperature,
                                                     static_cast<ULONG>(policy->minimum)},
                                          std::tuple{&hardware.maximum_temperature.caps,
                                                     thermal_hid::usage::maximum_temperature,
                                                     static_cast<ULONG>(policy->maximum)},
                                          std::tuple{&hardware.read_timeout.caps, thermal_hid::usage::read_timeout, *timeout}})
        {
            NT_RETURN_IF_NTSTATUS_FAILED(HidP_SetUsageValue(HidP_Feature,
                                                            thermal_hid::usage_page,
                                                            caps->LinkCollection,
                                                            usage,
                                                            value,
                                                            hardware.hid.preparsed_data().data(),
                                                            report.data(),
                                                            report_size));
        }

        WDF_MEMORY_DESCRIPTOR descriptor;
        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&descriptor, report.data(), report_size);

        WDF_REQUEST_SEND_OPTIONS options;
        WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
        WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, hid_operation_timeout);

        const auto arm_started = sample_time();
        NT_RETURN_IF_NTSTATUS_FAILED(WdfIoTargetSendIoctlSynchronously(hardware.hid.target(),
                                                                       nullptr,
                                                                       IOCTL_HID_SET_FEATURE,
                                                                       &descriptor,
                                                                       nullptr,
                                                                       &options,
                                                                       nullptr));
        hardware.armed_policy = requested;
        hardware.arm_started = arm_started;
    }

    return STATUS_SUCCESS;
}
CATCH_RETURN_NTSTATUS();

NTSTATUS
TemperatureSensorContext::process_thermal_waits(std::optional<thermal_hid::TemperatureSample> sample,
                                                std::optional<thermal_hid::SensorReadPolicy> &remaining_policy) noexcept
try
{
    ULONG count = 0;
    WdfIoQueueGetState(m_thermal_queue, &count, nullptr);
    const auto &range = m_hardware->hid.input_field().range;
    remaining_policy.reset();

    std::vector<WDFREQUEST> requests;
    requests.reserve(count);

    NTSTATUS queue_status = STATUS_SUCCESS;
    for (ULONG index = 0; index < count; ++index)
    {
        WDFREQUEST request;
        const auto status = WdfIoQueueRetrieveNextRequest(m_thermal_queue, &request);
        if (status == STATUS_NO_MORE_ENTRIES)
        {
            break;
        }
        if (!NT_SUCCESS(status))
        {
            queue_status = status;
            break;
        }

        requests.push_back(request);
    }

    for (auto request : requests)
    {
        if (!NT_SUCCESS(queue_status))
        {
            WdfRequestComplete(request, queue_status);
            continue;
        }

        if (WdfRequestIsCanceled(request))
        {
            WdfRequestComplete(request, STATUS_CANCELLED);
            continue;
        }

        // Copy before requeuing: cancellation may delete the request as soon as the queue owns it.
        const auto wait = *GetThermalWaitContext(request);
        if (sample && thermal_hid::sensor_wait_satisfied(*sample, wait.minimum, wait.maximum, wait.deadline, wait.started))
        {
            ULONG *output = nullptr;
            const auto buffer_status =
                WdfRequestRetrieveOutputBuffer(request, sizeof(*output), reinterpret_cast<void **>(&output), nullptr);
            if (NT_SUCCESS(buffer_status))
            {
                *output = sample->decikelvin;
            }

            WdfRequestCompleteWithInformation(request, buffer_status, NT_SUCCESS(buffer_status) ? sizeof(*output) : 0);
        }
        else
        {
            // The sample we received wasn't suitable for handling this request - we need to wait for the next one
            const auto forward_status = WdfRequestRequeue(request);
            if (!NT_SUCCESS(forward_status))
            {
                WdfRequestComplete(request, forward_status);
                if (forward_status != STATUS_CANCELLED)
                {
                    queue_status = forward_status;
                }

                continue;
            }

            if (!remaining_policy)
            {
                remaining_policy = thermal_hid::SensorReadPolicy{range.minimum, range.maximum, std::nullopt};
            }

            remaining_policy->include(wait.minimum, wait.maximum, wait.deadline);
        }
    }

    NT_RETURN_IF_NTSTATUS_FAILED(queue_status);

    return STATUS_SUCCESS;
}
CATCH_RETURN_NTSTATUS()

NTSTATUS
TemperatureSensorContext::arm_temperature_read(const std::optional<thermal_hid::SensorReadPolicy> &policy) noexcept
{
    if (!policy)
    {
        // We have no need to request a sample
        return STATUS_SUCCESS;
    }

    if (policy->deadline && sample_time() >= *policy->deadline)
    {
        return STATUS_SUCCESS;
    }

    // Post the read before arming the window: updating the feature can immediately generate an input report.
    NT_RETURN_IF_NTSTATUS_FAILED(post_temperature_read());

    return configure_reporting(*policy);
}

NTSTATUS
TemperatureSensorContext::post_temperature_read() noexcept
{
    auto &hardware = *m_hardware;
    if (!hardware.read_pending)
    {
        WDF_REQUEST_REUSE_PARAMS reuse;
        WDF_REQUEST_REUSE_PARAMS_INIT(&reuse, WDF_REQUEST_REUSE_NO_FLAGS, STATUS_SUCCESS);
        NT_RETURN_IF_NTSTATUS_FAILED(WdfRequestReuse(hardware.read_request.get(), &reuse));
        NT_RETURN_IF_NTSTATUS_FAILED(WdfIoTargetFormatRequestForRead(hardware.hid.target(),
                                                                     hardware.read_request.get(),
                                                                     hardware.read_memory.get(),
                                                                     nullptr,
                                                                     nullptr));
        WdfRequestSetCompletionRoutine(hardware.read_request.get(), on_temperature_read, this);
        hardware.read_pending = true;
        if (!WdfRequestSend(hardware.read_request.get(), hardware.hid.target(), nullptr))
        {
            hardware.read_pending = false;
            NT_RETURN_NTSTATUS(WdfRequestGetStatus(hardware.read_request.get()));
        }
    }

    return STATUS_SUCCESS;
}

_Use_decl_annotations_ VOID
TemperatureSensorContext::on_wait_cancelled(WDFQUEUE queue, WDFREQUEST request)
{
    auto *context = GetTemperatureSensorContext(WdfIoQueueGetDevice(queue));
    WdfWorkItemEnqueue(context->m_thermal_work_item);
    WdfRequestComplete(request, STATUS_CANCELLED);
}

_Use_decl_annotations_ VOID
TemperatureSensorContext::on_thermal_timer(WDFTIMER timer)
{
    auto *context = GetTemperatureSensorContext(WdfTimerGetParentObject(timer));
    WdfWorkItemEnqueue(context->m_thermal_work_item);
}

_Use_decl_annotations_ VOID
TemperatureSensorContext::on_temperature_read(WDFREQUEST request,
                                              WDFIOTARGET target,
                                              PWDF_REQUEST_COMPLETION_PARAMS parameters,
                                              WDFCONTEXT context)
{
    UNREFERENCED_PARAMETER(request);
    UNREFERENCED_PARAMETER(target);
    auto *device_context = static_cast<TemperatureSensorContext *>(context);
    const auto received = sample_time();
    {
        auto lock = std::scoped_lock(device_context->m_read_completion_lock);
        device_context->m_read_completion = ReadCompletion{parameters->IoStatus.Status, parameters->IoStatus.Information, received};
    }

    WdfWorkItemEnqueue(device_context->m_thermal_work_item);
}

_Use_decl_annotations_ VOID
TemperatureSensorContext::on_thermal_work_item(WDFWORKITEM work_item)
{
    auto *context = GetTemperatureSensorContext(WdfWorkItemGetParentObject(work_item));
    auto lock = std::scoped_lock(context->m_device_lock);
    if (!context->m_hardware || context->m_thermal_stopping)
    {
        return;
    }

    const NTSTATUS status = [&]() -> NTSTATUS {
        try
        {
            auto &hardware = *context->m_hardware;
            std::optional<thermal_hid::TemperatureSample> sample;
            std::optional<ReadCompletion> completion;
            {
                auto completion_lock = std::scoped_lock(context->m_read_completion_lock);
                completion = std::exchange(context->m_read_completion, std::nullopt);
            }
            if (completion)
            {
                hardware.read_pending = false;

                if (completion->received_timestamp >= hardware.arm_started)
                {
                    hardware.armed_policy.reset();
                }

                NT_RETURN_IF_NTSTATUS_FAILED(completion->status);

                size_t length = 0;
                auto *report = static_cast<CHAR *>(WdfMemoryGetBuffer(hardware.read_memory.get(), &length));
                if (completion->length != length)
                {
                    NT_RETURN_NTSTATUS(STATUS_DEVICE_DATA_ERROR);
                }

                ULONG value = 0;
                NT_RETURN_IF_NTSTATUS_FAILED(hardware.hid.parse_input_report({report, length}, &value));
                sample = thermal_hid::TemperatureSample{value, completion->received_timestamp};
            }

            std::optional<thermal_hid::SensorReadPolicy> policy;
            NT_RETURN_IF_NTSTATUS_FAILED(context->process_thermal_waits(sample, policy));
            NT_RETURN_IF_NTSTATUS_FAILED(context->arm_temperature_read(policy));
            if (policy && policy->deadline && sample_time() >= *policy->deadline)
            {
                // We've timed out and the device hasn't given us a sample, so we need to tell it to give us an immediate reading
                const auto sampled = sample_time();
                ULONG value = 0;
                NT_RETURN_IF_NTSTATUS_FAILED(hardware.hid.get_report_value(&value));
                NT_RETURN_IF_NTSTATUS_FAILED(
                    context->process_thermal_waits(thermal_hid::TemperatureSample{value, sampled}, policy));
                NT_RETURN_IF_NTSTATUS_FAILED(context->arm_temperature_read(policy));
            }

            if (policy && policy->deadline)
            {
                const auto now = sample_time();
                const auto delay = *policy->deadline > now ? *policy->deadline - now : 1;
                WdfTimerStart(context->m_thermal_timer, -static_cast<LONGLONG>(delay));
            }
            else
            {
                WdfTimerStop(context->m_thermal_timer, FALSE);
            }

            return STATUS_SUCCESS;
        }
        CATCH_RETURN_NTSTATUS();
    }();

    if (!NT_SUCCESS(status))
    {
        // The device isn't behaving correctly, so fail any outstanding reads
        TraceLoggingWrite(g_hTraceProvider,
                          "ThermalReadFailed",
                          TraceLoggingLevel(WINEVENT_LEVEL_ERROR),
                          TraceLoggingNTStatus(status));

        context->m_hardware->armed_policy.reset();
        WdfTimerStop(context->m_thermal_timer, FALSE);
        WDFREQUEST request;
        while (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(context->m_thermal_queue, &request)))
        {
            WdfRequestComplete(request, status);
        }
    }
}
