#include "proxy_device.h"

#include <initguid.h>

#include <acpiioct.h>
#include <algorithm>
#include <cstring>
#include <devpkey.h>
#include <optional>
#include <utility>

#include "..\hidtemperaturesensor\hidtemperaturesensor_ioctl.h"
#include "Trace.h"
#include "thermal_hid_properties.h"

namespace
{
NTSTATUS
configret_to_ntstatus(CONFIGRET result) noexcept
{
    if (result == CR_SUCCESS)
    {
        return STATUS_SUCCESS;
    }
    if (result == CR_NO_SUCH_DEVNODE || result == CR_NO_SUCH_DEVICE_INTERFACE)
    {
        return STATUS_DEVICE_NOT_CONNECTED;
    }
    TraceLoggingWrite(g_hTraceProvider,
                      "ConfigurationManagerFailed",
                      TraceLoggingLevel(WINEVENT_LEVEL_ERROR),
                      TraceLoggingValue(result, "ConfigRet"));
    return STATUS_UNSUCCESSFUL;
}

template <typename Query>
NTSTATUS
read_string_property(Query query, std::optional<std::wstring> &value) noexcept
try
{
    value.reset();
    std::vector<wchar_t> buffer(256);
    for (;;)
    {
        DEVPROPTYPE type{};
        ULONG size = static_cast<ULONG>(buffer.size() * sizeof(wchar_t));
        const auto result = query(&type, reinterpret_cast<PBYTE>(buffer.data()), &size);
        if (result == CR_NO_SUCH_VALUE || result == CR_INVALID_PROPERTY)
        {
            return STATUS_SUCCESS;
        }

        if (result == CR_BUFFER_SMALL)
        {
            if (size <= buffer.size() * sizeof(wchar_t) || size > std::numeric_limits<uint16_t>::max() ||
                size % sizeof(wchar_t) != 0)
            {
                NT_RETURN_NTSTATUS(STATUS_DEVICE_DATA_ERROR);
            }
            buffer.resize(size / sizeof(wchar_t));
            continue;
        }

        NT_RETURN_IF_NTSTATUS_FAILED(configret_to_ntstatus(result));
        if (type != DEVPROP_TYPE_STRING || size < sizeof(wchar_t) || size > buffer.size() * sizeof(wchar_t) ||
            size % sizeof(wchar_t) != 0)
        {
            NT_RETURN_NTSTATUS(STATUS_DEVICE_DATA_ERROR);
        }

        const auto count = size / sizeof(wchar_t);
        const auto terminator = std::find(buffer.begin(), buffer.begin() + count, L'\0');
        if (terminator != buffer.begin() + count - 1)
        {
            NT_RETURN_NTSTATUS(STATUS_DEVICE_DATA_ERROR);
        }

        value.emplace(buffer.data(), count - 1);
        return STATUS_SUCCESS;
    }
}
CATCH_RETURN_NTSTATUS();

NTSTATUS
read_node_property(DEVINST node, const DEVPROPKEY &key, std::optional<std::wstring> &value) noexcept
{
    return read_string_property(
        [&](DEVPROPTYPE *type, PBYTE buffer, PULONG size) { return CM_Get_DevNode_PropertyW(node, &key, type, buffer, size, 0); },
        value);
}

NTSTATUS
matches_binding(const std::wstring &interface_path, const acpi_hid_thermal::HidAcpiBinding &binding, bool &matches) noexcept
try
{
    matches = false;
    std::optional<std::wstring> instance_id;
    NT_RETURN_IF_NTSTATUS_FAILED(read_string_property(
        [&](DEVPROPTYPE *type, PBYTE buffer, PULONG size) {
            return CM_Get_Device_Interface_PropertyW(interface_path.c_str(), &DEVPKEY_Device_InstanceId, type, buffer, size, 0);
        },
        instance_id));

    if (!instance_id)
    {
        NT_RETURN_NTSTATUS(STATUS_DEVICE_DATA_ERROR);
    }

    DEVINST node{};
    NT_RETURN_IF_NTSTATUS_FAILED(configret_to_ntstatus(CM_Locate_DevNodeW(&node, instance_id->data(), CM_LOCATE_DEVNODE_NORMAL)));

    std::optional<std::wstring> sensor_id;
    NT_RETURN_IF_NTSTATUS_FAILED(read_node_property(node, DEVPKEY_HidThermal_DeviceId, sensor_id));
    if (!sensor_id || *sensor_id != binding.sensor_id)
    {
        return STATUS_SUCCESS;
    }

    for (;;)
    {
        std::optional<std::wstring> bios_name;
        NT_RETURN_IF_NTSTATUS_FAILED(read_node_property(node, DEVPKEY_Device_BiosDeviceName, bios_name));
        if (bios_name && *bios_name == binding.transport_path)
        {
            matches = true;
            return STATUS_SUCCESS;
        }
        DEVINST parent{};
        const auto result = CM_Get_Parent(&parent, node, 0);
        if (result == CR_NO_SUCH_DEVNODE)
        {
            return STATUS_SUCCESS;
        }
        NT_RETURN_IF_NTSTATUS_FAILED(configret_to_ntstatus(result));
        node = parent;
    }
}
CATCH_RETURN_NTSTATUS();

NTSTATUS
find_targets(const acpi_hid_thermal::HidAcpiBinding &binding, std::vector<std::wstring> &matches)
{
    matches.clear();
    std::vector<wchar_t> interfaces;
    for (;;)
    {
        ULONG count{};
        NT_RETURN_IF_NTSTATUS_FAILED(
            configret_to_ntstatus(CM_Get_Device_Interface_List_SizeW(&count,
                                                                     const_cast<GUID *>(&GUID_DEVINTERFACE_HIDTEMPERATURESENSOR),
                                                                     nullptr,
                                                                     CM_GET_DEVICE_INTERFACE_LIST_PRESENT)));
        interfaces.resize(count);
        const auto result = CM_Get_Device_Interface_ListW(const_cast<GUID *>(&GUID_DEVINTERFACE_HIDTEMPERATURESENSOR),
                                                          nullptr,
                                                          interfaces.data(),
                                                          count,
                                                          CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
        if (result == CR_BUFFER_SMALL)
        {
            continue;
        }
        NT_RETURN_IF_NTSTATUS_FAILED(configret_to_ntstatus(result));
        break;
    }

    for (auto current = interfaces.begin(); current != interfaces.end() && *current != L'\0';)
    {
        const auto terminator = std::find(current, interfaces.end(), L'\0');
        if (terminator == interfaces.end())
        {
            NT_RETURN_NTSTATUS(STATUS_DEVICE_DATA_ERROR);
        }
        std::wstring path(current, terminator);
        bool matches_candidate{};
        const auto status = matches_binding(path, binding, matches_candidate);
        if (status == STATUS_DEVICE_NOT_CONNECTED)
        {
            TraceLoggingWrite(g_hTraceProvider, "CandidateRemovedDuringDiscovery", TraceLoggingWideString(path.c_str()));
        }
        else
        {
            NT_RETURN_IF_NTSTATUS_FAILED(status);
            if (matches_candidate)
            {
                matches.push_back(std::move(path));
                if (matches.size() > 1)
                {
                    NT_RETURN_NTSTATUS(STATUS_OBJECT_NAME_COLLISION);
                }
            }
        }
        current = terminator + 1;
    }
    return STATUS_SUCCESS;
}
} // namespace

NTSTATUS
AcpiHidTemperatureSensorContext::create(PWDFDEVICE_INIT device_init)
{
    WdfDeviceInitSetPowerPolicyOwnership(device_init, FALSE);
    WDF_PNPPOWER_EVENT_CALLBACKS callbacks;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&callbacks);
    callbacks.EvtDevicePrepareHardware = on_prepare_hardware;
    callbacks.EvtDeviceReleaseHardware = on_release_hardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(device_init, &callbacks);

    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, AcpiHidTemperatureSensorContext);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    attributes.EvtCleanupCallback = on_cleanup;
    attributes.EvtDestroyCallback = on_destroy;
    WDFDEVICE device{};
    NT_RETURN_IF_NTSTATUS_FAILED(WdfDeviceCreate(&device_init, &attributes, &device));
    auto *context = new (GetAcpiHidTemperatureSensorContext(device)) AcpiHidTemperatureSensorContext{};
    context->m_device = device;

    WDF_WORKITEM_CONFIG work;
    WDF_WORKITEM_CONFIG_INIT(&work, on_discovery);
    work.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES work_attributes;
    WDF_OBJECT_ATTRIBUTES_INIT(&work_attributes);
    work_attributes.ParentObject = device;
    NT_RETURN_IF_NTSTATUS_FAILED(WdfWorkItemCreate(&work, &work_attributes, &context->m_discovery));

    WDF_IO_QUEUE_CONFIG queue;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchParallel);
    queue.PowerManaged = WdfFalse;
    queue.EvtIoDeviceControl = on_ioctl;
    NT_RETURN_IF_NTSTATUS_FAILED(WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE));
    NT_RETURN_IF_NTSTATUS_FAILED(WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_TEMPERATURE_SENSOR, nullptr));
    return STATUS_SUCCESS;
}

_Use_decl_annotations_ VOID
AcpiHidTemperatureSensorContext::on_cleanup(WDFOBJECT object)
{
    const auto status = GetAcpiHidTemperatureSensorContext(object)->stop();
    LOG_IF_NTSTATUS_FAILED(status);
}

_Use_decl_annotations_ VOID
AcpiHidTemperatureSensorContext::on_destroy(WDFOBJECT object)
{
    GetAcpiHidTemperatureSensorContext(object)->~AcpiHidTemperatureSensorContext();
}

_Use_decl_annotations_ NTSTATUS
AcpiHidTemperatureSensorContext::on_prepare_hardware(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(raw);
    UNREFERENCED_PARAMETER(translated);
    auto *context = GetAcpiHidTemperatureSensorContext(device);
    const auto status = context->start();
    if (!NT_SUCCESS(status))
    {
        LOG_IF_NTSTATUS_FAILED(context->stop());
    }
    return status;
}

_Use_decl_annotations_ NTSTATUS
AcpiHidTemperatureSensorContext::on_release_hardware(WDFDEVICE device, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(translated);
    return GetAcpiHidTemperatureSensorContext(device)->stop();
}

NTSTATUS
AcpiHidTemperatureSensorContext::evaluate_dsm(ULONG function, std::vector<uint8_t> &output) noexcept
try
{
    auto input = acpi_hid_thermal::make_dsm_input(function);
    output.resize(512);
    for (;;)
    {
        WDF_MEMORY_DESCRIPTOR input_descriptor;
        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&input_descriptor, input.data(), static_cast<ULONG>(input.size()));

        WDF_MEMORY_DESCRIPTOR output_descriptor;
        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&output_descriptor, output.data(), static_cast<ULONG>(output.size()));

        WDF_REQUEST_SEND_OPTIONS options;
        WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
        options.Timeout = WDF_REL_TIMEOUT_IN_SEC(5);

        ULONG_PTR returned{};
        const auto status = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(m_device),
                                                              nullptr,
                                                              IOCTL_ACPI_EVAL_METHOD_V1,
                                                              &input_descriptor,
                                                              &output_descriptor,
                                                              &options,
                                                              &returned);
        if (status == STATUS_BUFFER_OVERFLOW)
        {
            if (returned < sizeof(ACPI_EVAL_OUTPUT_BUFFER_V1))
            {
                NT_RETURN_NTSTATUS(STATUS_DEVICE_DATA_ERROR);
            }

            const auto *header = reinterpret_cast<const ACPI_EVAL_OUTPUT_BUFFER_V1 *>(output.data());
            if (header->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE_V1 || header->Length <= output.size() ||
                header->Length > static_cast<ULONG>(std::numeric_limits<uint16_t>::max()))
            {
                NT_RETURN_NTSTATUS(STATUS_DEVICE_DATA_ERROR);
            }

            output.resize(header->Length);

            continue;
        }

        NT_RETURN_IF_NTSTATUS_FAILED(status);

        if (returned > output.size())
        {
            NT_RETURN_NTSTATUS(STATUS_DEVICE_DATA_ERROR);
        }

        output.resize(returned);
        return STATUS_SUCCESS;
    }
}
CATCH_RETURN_NTSTATUS();

NTSTATUS
AcpiHidTemperatureSensorContext::start() noexcept
try
{
    std::vector<uint8_t> output;
    NT_RETURN_IF_NTSTATUS_FAILED(evaluate_dsm(0, output));
    if (!acpi_hid_thermal::supports_binding_function(output))
    {
        NT_RETURN_NTSTATUS(STATUS_NOT_SUPPORTED);
    }
    NT_RETURN_IF_NTSTATUS_FAILED(evaluate_dsm(acpi_hid_thermal::binding_function, output));
    auto binding = acpi_hid_thermal::parse_binding(output);
    if (!binding)
    {
        NT_RETURN_NTSTATUS(STATUS_DEVICE_CONFIGURATION_ERROR);
    }
    {
        auto lock = std::scoped_lock(m_lock);
        m_binding = std::move(*binding);
        m_ambiguous = false;
        m_stopping = false;
    }

    CM_NOTIFY_FILTER filter{};
    filter.cbSize = sizeof(filter);
    filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINTERFACE;
    filter.u.DeviceInterface.ClassGuid = GUID_DEVINTERFACE_HIDTEMPERATURESENSOR;
    NT_RETURN_IF_NTSTATUS_FAILED(configret_to_ntstatus(CM_Register_Notification(&filter, this, on_notification, &m_notification)));

    auto lock = std::scoped_lock(m_lock);
    return refresh_target();
}
CATCH_RETURN_NTSTATUS();

void
AcpiHidTemperatureSensorContext::close_target() noexcept
{
    if (m_target)
    {
        WdfIoTargetStop(m_target.get(), WdfIoTargetCancelSentIo);
        m_target.reset();
    }
    m_target_path.clear();
}

NTSTATUS
AcpiHidTemperatureSensorContext::stop() noexcept
{
    HCMNOTIFICATION notification{};
    {
        auto lock = std::scoped_lock(m_lock);
        m_stopping = true;
        notification = std::exchange(m_notification, nullptr);
    }

    NTSTATUS status = STATUS_SUCCESS;
    if (notification)
    {
        status = configret_to_ntstatus(CM_Unregister_Notification(notification));
    }

    if (m_discovery)
    {
        WdfWorkItemFlush(m_discovery);
    }

    auto lock = std::scoped_lock(m_lock);
    close_target();
    m_discovery_status = STATUS_DEVICE_NOT_CONNECTED;

    return status;
}

DWORD CALLBACK
AcpiHidTemperatureSensorContext::on_notification(
    HCMNOTIFICATION notification, PVOID context, CM_NOTIFY_ACTION action, PCM_NOTIFY_EVENT_DATA event, DWORD event_size)
{
    UNREFERENCED_PARAMETER(notification);
    UNREFERENCED_PARAMETER(event);
    UNREFERENCED_PARAMETER(event_size);
    if (action == CM_NOTIFY_ACTION_DEVICEINTERFACEARRIVAL || action == CM_NOTIFY_ACTION_DEVICEINTERFACEREMOVAL)
    {
        WdfWorkItemEnqueue(static_cast<AcpiHidTemperatureSensorContext *>(context)->m_discovery);
    }
    return ERROR_SUCCESS;
}

NTSTATUS
AcpiHidTemperatureSensorContext::refresh_target() noexcept
try
{
    if (m_ambiguous)
    {
        NT_RETURN_NTSTATUS(STATUS_OBJECT_NAME_COLLISION);
    }

    std::vector<std::wstring> targets;
    const auto status = find_targets(m_binding, targets);
    if (!NT_SUCCESS(status))
    {
        close_target();
        m_discovery_status = status;
        m_ambiguous = status == STATUS_OBJECT_NAME_COLLISION;
        NT_RETURN_NTSTATUS(status);
    }

    if (targets.empty())
    {
        close_target();
        m_discovery_status = STATUS_DEVICE_NOT_CONNECTED;
        TraceLoggingWrite(g_hTraceProvider,
                          "TargetAbsent",
                          TraceLoggingWideString(m_binding.transport_path.c_str(), "Transport"),
                          TraceLoggingWideString(m_binding.sensor_id.c_str(), "SensorId"));
        return STATUS_SUCCESS;
    }

    const auto &path = targets.front();
    if (m_target && path == m_target_path && WdfIoTargetGetState(m_target.get()) != WdfIoTargetClosed)
    {
        return STATUS_SUCCESS;
    }

    close_target();

    m_discovery_status = STATUS_DEVICE_NOT_CONNECTED;

    wil::unique_wdf_any<WDFIOTARGET> target;
    NT_RETURN_IF_NTSTATUS_FAILED(WdfIoTargetCreate(m_device, WDF_NO_OBJECT_ATTRIBUTES, target.put()));

    UNICODE_STRING name;
    RtlInitUnicodeString(&name, path.c_str());

    WDF_IO_TARGET_OPEN_PARAMS parameters;
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&parameters, &name, GENERIC_READ | GENERIC_WRITE);
    parameters.ShareAccess = FILE_SHARE_READ | FILE_SHARE_WRITE;

    NT_RETURN_IF_NTSTATUS_FAILED(WdfIoTargetOpen(target.get(), &parameters));
    m_target_path = path;
    m_target = std::move(target);
    m_discovery_status = STATUS_SUCCESS;

    TraceLoggingWrite(g_hTraceProvider, "TargetOpened", TraceLoggingWideString(m_target_path.c_str(), "Interface"));
    return STATUS_SUCCESS;
}
CATCH_RETURN_NTSTATUS();

_Use_decl_annotations_ VOID
AcpiHidTemperatureSensorContext::on_discovery(WDFWORKITEM work)
{
    auto *context = GetAcpiHidTemperatureSensorContext(WdfWorkItemGetParentObject(work));
    NTSTATUS status;
    {
        auto lock = std::scoped_lock(context->m_lock);
        if (context->m_stopping)
        {
            return;
        }
        status = context->refresh_target();
        if (!NT_SUCCESS(status))
        {
            context->close_target();
            context->m_discovery_status = status;
        }
    }
    if (status == STATUS_OBJECT_NAME_COLLISION)
    {
        TraceLoggingWrite(g_hTraceProvider, "AmbiguousBinding", TraceLoggingLevel(WINEVENT_LEVEL_ERROR));
        WdfDeviceSetFailed(context->m_device, WdfDeviceFailedNoRestart);
    }
    else
    {
        LOG_IF_NTSTATUS_FAILED(status);
    }
}

NTSTATUS
AcpiHidTemperatureSensorContext::forward_read(WDFREQUEST request) noexcept
{
    WDFMEMORY input{};
    NT_RETURN_IF_NTSTATUS_FAILED(WdfRequestRetrieveInputMemory(request, &input));

    WDFMEMORY output{};
    NT_RETURN_IF_NTSTATUS_FAILED(WdfRequestRetrieveOutputMemory(request, &output));

    size_t input_size{};
    WdfMemoryGetBuffer(input, &input_size);

    size_t output_size{};
    WdfMemoryGetBuffer(output, &output_size);

    if (input_size < sizeof(THERMAL_WAIT_READ) || output_size < sizeof(ULONG))
    {
        NT_RETURN_NTSTATUS(STATUS_BUFFER_TOO_SMALL);
    }

    auto lock = std::scoped_lock(m_lock);
    if (m_stopping)
    {
        NT_RETURN_NTSTATUS(STATUS_DEVICE_NOT_READY);
    }

    if (!m_target || WdfIoTargetGetState(m_target.get()) != WdfIoTargetStarted)
    {
        WdfWorkItemEnqueue(m_discovery);
        NT_RETURN_NTSTATUS(NT_SUCCESS(m_discovery_status) ? STATUS_DEVICE_NOT_CONNECTED : m_discovery_status);
    }

    WDFMEMORY_OFFSET input_offset{0, sizeof(THERMAL_WAIT_READ)};
    WDFMEMORY_OFFSET output_offset{0, sizeof(ULONG)};
    NT_RETURN_IF_NTSTATUS_FAILED(WdfIoTargetFormatRequestForIoctl(m_target.get(),
                                                                  request,
                                                                  IOCTL_THERMAL_READ_TEMPERATURE,
                                                                  input,
                                                                  &input_offset,
                                                                  output,
                                                                  &output_offset));
    WdfRequestSetCompletionRoutine(request, on_read_complete, nullptr);
    if (!WdfRequestSend(request, m_target.get(), nullptr))
    {
        NT_RETURN_NTSTATUS(WdfRequestGetStatus(request));
    }

    return STATUS_PENDING;
}

_Use_decl_annotations_ VOID
AcpiHidTemperatureSensorContext::on_ioctl(WDFQUEUE queue, WDFREQUEST request, size_t output_length, size_t input_length, ULONG code)
{
    UNREFERENCED_PARAMETER(output_length);
    UNREFERENCED_PARAMETER(input_length);
    auto *context = GetAcpiHidTemperatureSensorContext(WdfIoQueueGetDevice(queue));
    if (code != IOCTL_THERMAL_READ_TEMPERATURE)
    {
        LOG_IF_NTSTATUS_FAILED(STATUS_INVALID_DEVICE_REQUEST);
        WdfRequestComplete(request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }

    const auto status = context->forward_read(request);
    if (status != STATUS_PENDING)
    {
        WdfRequestComplete(request, status);
    }
}

_Use_decl_annotations_ VOID
AcpiHidTemperatureSensorContext::on_read_complete(WDFREQUEST request,
                                                  WDFIOTARGET target,
                                                  PWDF_REQUEST_COMPLETION_PARAMS completion,
                                                  WDFCONTEXT context)
{
    UNREFERENCED_PARAMETER(target);
    UNREFERENCED_PARAMETER(context);
    auto status = completion->IoStatus.Status;
    if (NT_SUCCESS(status) && completion->IoStatus.Information != sizeof(ULONG))
    {
        status = STATUS_DEVICE_DATA_ERROR;
    }

    LOG_IF_NTSTATUS_FAILED(status);

    WdfRequestCompleteWithInformation(request, status, NT_SUCCESS(status) ? sizeof(ULONG) : 0);
}
