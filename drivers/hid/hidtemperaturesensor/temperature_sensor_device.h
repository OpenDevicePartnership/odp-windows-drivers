#pragma once

#include <windows.h>

#include <wdf.h>

#include <mutex>
#include <optional>
#include <poclass.h>

#include "..\thermal_common\hid_device.h"
#include "temperature_sensor_values.h"

class TemperatureSensorContext final
{
  public:
    static NTSTATUS
    create(WDFDRIVER driver, PWDFDEVICE_INIT device_init);

  private:
    struct HardwareState
    {
        ThermalHidDevice hid;
        thermal_hid::HidValueField minimum_temperature{};
        thermal_hid::HidValueField maximum_temperature{};
        thermal_hid::HidValueField read_timeout{};
        wil::unique_wdf_any<WDFREQUEST> read_request{};
        wil::unique_wdf_memory read_memory{};
        bool read_pending = false;
        std::optional<thermal_hid::SensorReadPolicy> armed_policy;
        ULONGLONG arm_started = 0;
    };

    struct ReadCompletion
    {
        NTSTATUS status = STATUS_SUCCESS;
        ULONG_PTR length = 0;
        ULONGLONG received_timestamp = 0; // QueryInterruptTime (100ns) units
    };

    static EVT_WDF_OBJECT_CONTEXT_DESTROY on_destroy;
    static EVT_WDF_DEVICE_PREPARE_HARDWARE on_prepare_hardware;
    static EVT_WDF_DEVICE_RELEASE_HARDWARE on_release_hardware;
    static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL on_ioctl;
    static EVT_WDF_IO_QUEUE_IO_CANCELED_ON_QUEUE on_wait_cancelled;
    static EVT_WDF_TIMER on_thermal_timer;
    static EVT_WDF_WORKITEM on_thermal_work_item;
    static EVT_WDF_REQUEST_COMPLETION_ROUTINE on_temperature_read;

    NTSTATUS
    read_temperature(WDFREQUEST request) noexcept;

    NTSTATUS
    process_thermal_waits(std::optional<thermal_hid::TemperatureSample> sample,
                          std::optional<thermal_hid::SensorReadPolicy> &remaining_policy) noexcept;

    NTSTATUS
    arm_temperature_read(const std::optional<thermal_hid::SensorReadPolicy> &policy) noexcept;

    NTSTATUS
    post_temperature_read() noexcept;

    NTSTATUS
    configure_reporting(const thermal_hid::SensorReadPolicy &policy) noexcept;

  private:
    std::mutex m_device_lock;
    std::optional<HardwareState> m_hardware;

    // These are parented to the WDFDEVICE and do not need explicit cleanup.
    WDFQUEUE m_thermal_queue{};
    WDFWORKITEM m_thermal_work_item{};
    WDFTIMER m_thermal_timer{};

    // Separate from m_device_lock because a read can complete inline while that lock is held.
    std::mutex m_read_completion_lock;
    std::optional<ReadCompletion> m_read_completion;
    bool m_thermal_stopping = true;
};

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(TemperatureSensorContext, GetTemperatureSensorContext)
