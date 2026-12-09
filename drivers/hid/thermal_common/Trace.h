#pragma once

#include <windows.h>

#include <wdf.h>

#include <TraceLoggingProvider.h>
#include <winmeta.h>

#include <wil/nt_result_macros.h>
#include <wil/result.h>

TRACELOGGING_DECLARE_PROVIDER(g_hTraceProvider);

namespace thermal_hid
{
void
initialize_logging() noexcept;
}

#define CATCH_RETURN_NTSTATUS()                                                                                                    \
    catch (std::bad_alloc &)                                                                                                       \
    {                                                                                                                              \
        NT_RETURN_NTSTATUS(STATUS_INSUFFICIENT_RESOURCES);                                                                         \
    }                                                                                                                              \
    catch (...)                                                                                                                    \
    {                                                                                                                              \
        NT_RETURN_NTSTATUS(STATUS_UNSUCCESSFUL);                                                                                   \
    }
