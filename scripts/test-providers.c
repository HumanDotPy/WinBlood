#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <evntrace.h>
#include <assert.h>

static ULONG disk_error, net_error;
static unsigned disk_calls, net_calls, captures;
static ULONG mock_enable(TRACEHANDLE session, LPCGUID id, ULONG action, UCHAR level,
                         ULONGLONG any, ULONGLONG all, ULONG timeout, PENABLE_TRACE_PARAMETERS params);
#define EnableTraceEx2 mock_enable
#include "../zrq_gov_core/c/etw_ionet.c"

static ULONG mock_enable(TRACEHANDLE session, LPCGUID id, ULONG action, UCHAR level,
                         ULONGLONG any, ULONGLONG all, ULONG timeout, PENABLE_TRACE_PARAMETERS params) {
    assert(session == 42 && params->FilterDescCount == 1);
    if (id == &ZRQ_GUID_STORDIAG) {
        assert(action == EVENT_CONTROL_CODE_ENABLE_PROVIDER);
        disk_calls++;
        return disk_error;
    }
    assert(id == &ZRQ_GUID_TCPIP);
    if (action == EVENT_CONTROL_CODE_CAPTURE_STATE) {
        captures++;
        return ERROR_SUCCESS;
    }
    net_calls++;
    return net_error;
}

int main(void) {
    g_h_session = 42;
    net_error = ERROR_BUSY;
    assert(enable_missing(42, 100) == ERROR_BUSY && providers == 1);
    retry_missing(30099);
    assert(net_calls == 1 && captures == 0);
    retry_missing(30100);
    assert(net_calls == 2 && g_etw_last_err == ERROR_BUSY);
    net_error = 0;
    retry_missing(60100);
    retry_missing(90100);
    assert(providers == 3 && !g_etw_last_err && disk_calls == 1 && net_calls == 3 && captures == 1);
    providers = 0;
    disk_error = ERROR_ACCESS_DENIED;
    assert(enable_missing(42, 100000) == ERROR_ACCESS_DENIED && providers == 2);
    disk_error = 0;
    retry_missing(130000);
    assert(providers == 3 && disk_calls == 3 && net_calls == 4 && captures == 2);
    puts("Independent disk/network provider retries and connection rundown passed.");
    return 0;
}
