#pragma once

#include "..\thermal_common\hid_device.h"

#include <mutex>
#include <optional>

class FanDeviceContext final
{
  public:
    static NTSTATUS
    create(WDFDRIVER driver, PWDFDEVICE_INIT device_init) noexcept;

  private:
    static EVT_WDF_OBJECT_CONTEXT_DESTROY on_destroy;
    static EVT_WDF_DEVICE_PREPARE_HARDWARE on_prepare_hardware;
    static EVT_WDF_DEVICE_RELEASE_HARDWARE on_release_hardware;
    static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL on_ioctl;

    std::mutex m_device_lock;
    std::optional<ThermalHidDevice> m_hardware;
};

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(FanDeviceContext, GetFanDeviceContext)
