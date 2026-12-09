#pragma once

#include <windows.h>

#include <wdf.h>

#include <cfgmgr32.h>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>
#include <wil/resource.h>

#include "hid_acpi_binding.h"

class AcpiHidTemperatureSensorContext final
{
  public:
    static NTSTATUS
    create(PWDFDEVICE_INIT device_init);

  private:
    static EVT_WDF_OBJECT_CONTEXT_CLEANUP on_cleanup;
    static EVT_WDF_OBJECT_CONTEXT_DESTROY on_destroy;
    static EVT_WDF_DEVICE_PREPARE_HARDWARE on_prepare_hardware;
    static EVT_WDF_DEVICE_RELEASE_HARDWARE on_release_hardware;
    static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL on_ioctl;
    static EVT_WDF_WORKITEM on_discovery;
    static EVT_WDF_REQUEST_COMPLETION_ROUTINE on_read_complete;

    static DWORD CALLBACK
    on_notification(
        HCMNOTIFICATION notification, PVOID context, CM_NOTIFY_ACTION action, PCM_NOTIFY_EVENT_DATA event, DWORD event_size);

    NTSTATUS
    start() noexcept;

    NTSTATUS
    stop() noexcept;

    NTSTATUS
    evaluate_dsm(ULONG function, std::vector<uint8_t> &output) noexcept;

    NTSTATUS
    refresh_target() noexcept;

    NTSTATUS
    forward_read(WDFREQUEST request) noexcept;

    void
    close_target() noexcept;

    WDFDEVICE m_device{};
    WDFWORKITEM m_discovery{};
    HCMNOTIFICATION m_notification{};

    std::mutex m_lock;
    acpi_hid_thermal::HidAcpiBinding m_binding;
    wil::unique_wdf_any<WDFIOTARGET> m_target;
    std::wstring m_target_path;
    NTSTATUS m_discovery_status = STATUS_DEVICE_NOT_CONNECTED;
    bool m_stopping = true;

    // indicates if we've discovered multiple devices with the same ID string;
    // if this happens, the EC is not upholding the contract
    bool m_ambiguous = false;
};

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AcpiHidTemperatureSensorContext, GetAcpiHidTemperatureSensorContext)
