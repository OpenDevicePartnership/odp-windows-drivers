#pragma once

#include <windows.h>

#include <wdf.h>

#include <hidusage.h>

#include <hidclass.h>
#include <hidpi.h>

#include <optional>
#include <utility>

#include <wil/resource.h>

struct HidPreparsedData
{

  public:
    HidPreparsedData(const HidPreparsedData &) = delete;
    HidPreparsedData &
    operator=(const HidPreparsedData &) = delete;

    HidPreparsedData(HidPreparsedData &&) = default;

    HidPreparsedData &
    operator=(HidPreparsedData &&) = default;

    // Clears the output on failure; only publishes a fully loaded descriptor and capabilities.
    static NTSTATUS
    load_from_device(WDFIOTARGET hid_target, LONGLONG timeout, std::optional<HidPreparsedData> &output) noexcept;

    PHIDP_PREPARSED_DATA
    data() const noexcept
    {
        return m_preparsed_data;
    }

    const HIDP_CAPS &
    caps() const noexcept
    {
        return m_caps;
    }

  private:
    HidPreparsedData(wil::unique_wdf_memory buffer, PHIDP_PREPARSED_DATA preparsed_data, const HIDP_CAPS &caps) noexcept
        : m_buffer(std::move(buffer)), m_preparsed_data(preparsed_data), m_caps(caps)
    {
    }

    wil::unique_wdf_memory m_buffer;
    PHIDP_PREPARSED_DATA m_preparsed_data;
    HIDP_CAPS m_caps;
};