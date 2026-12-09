#include "Trace.h"

#include <array>

namespace
{
void
log_failure(const wil::FailureInfo &failure) noexcept
{
    std::array<wchar_t, 1024> buffer{};
    if (SUCCEEDED(wil::GetFailureLogString(buffer.data(), buffer.size(), failure)))
    {
        TraceLoggingWrite(g_hTraceProvider,
                          "OperationFailed",
                          TraceLoggingLevel(WINEVENT_LEVEL_ERROR),
                          TraceLoggingValue(buffer.data(), "ErrorMessage"));
    }
    else
    {
        TraceLoggingWrite(g_hTraceProvider,
                          "OperationFailedDetailsUnavailable",
                          TraceLoggingLevel(WINEVENT_LEVEL_ERROR),
                          TraceLoggingValue(buffer.data(), "ErrorMessage"));
    }
}
} // namespace

void
thermal_hid::initialize_logging() noexcept
{
    wil::SetResultLoggingCallback(log_failure);
}