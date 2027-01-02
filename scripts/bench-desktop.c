// Isolated private-desktop benchmark for WinBlood candidate binaries.
// Never switches the interactive input desktop or touches live user windows.
// Measures cold window-ready latency (median of 3 runs), private commit,
// working set, handles, threads, and settled idle CPU over a 5-second window.
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "user32.lib")

static WCHAR g_desktop[80];
static double g_qpc_freq_ms = 0.0;
static DWORD g_num_cpus = 1;

static double qpc_ms(LARGE_INTEGER t0, LARGE_INTEGER t1) {
    return (double)(t1.QuadPart - t0.QuadPart) / g_qpc_freq_ms;
}

static ULONGLONG ft_to_100ns(FILETIME ft) {
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return u.QuadPart;
}

static DWORD count_threads(DWORD pid) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    THREADENTRY32 te = { .dwSize = sizeof(te) };
    DWORD n = 0;
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID == pid) n++;
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    return n;
}

static HWND find_visible_class(const WCHAR *cls, DWORD pid) {
    HWND h = NULL;
    while ((h = FindWindowExW(NULL, h, cls, NULL))) {
        DWORD wpid = 0;
        GetWindowThreadProcessId(h, &wpid);
        if (wpid == pid && IsWindowVisible(h)) return h;
    }
    return NULL;
}

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a, db = *(const double *)b;
    return (da > db) - (da < db);
}

typedef struct {
    double launch_ms;
    double priv_mib;
    double ws_mib;
    DWORD handles;
    DWORD threads;
    double cpu_ms;
    double cpu_pct;
    int ok;
} BenchResult;

static HANDLE make_job(void) {
    HANDLE job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim = {0};
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job && !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof(lim))) {
        CloseHandle(job);
        return NULL;
    }
    return job;
}

static BenchResult bench_app(const WCHAR *exe, const WCHAR *args, const WCHAR *wnd_class,
                             int is_bar, int is_hidden, int runs, DWORD settle_ms, DWORD sample_ms) {
    BenchResult out = {0};
    double times[8] = {0};
    if (runs > 8) runs = 8;

    for (int r = 0; r < runs; r++) {
        HANDLE job = make_job();
        if (!job) return out;
        WCHAR ready_key[128] = {0};
        HANDLE ready_ev = NULL;
        WCHAR cmd[2048] = {0};
        if (is_bar) {
            DWORD self_pid = GetCurrentProcessId();
            swprintf(ready_key, 128, L"Local\\WinBloodDesktopReady_%lu", self_pid);
            ready_ev = CreateEventW(NULL, FALSE, FALSE, ready_key);
            swprintf(cmd, 2048, L"\"%ls\" --host %lu 5", exe, self_pid);
        } else if (args && *args) {
            swprintf(cmd, 2048, L"\"%ls\" %ls", exe, args);
        } else {
            swprintf(cmd, 2048, L"\"%ls\"", exe);
        }

        STARTUPINFOW si = { .cb = sizeof(si), .lpDesktop = g_desktop };
        PROCESS_INFORMATION pi = {0};
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, CREATE_SUSPENDED, NULL, NULL, &si, &pi)) {
            if (ready_ev) CloseHandle(ready_ev);
            CloseHandle(job);
            return out;
        }
        AssignProcessToJobObject(job, pi.hProcess);
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);

        int ready = 0;
        HWND hwnd = NULL;
        if (is_bar) {
            HANDLE waits[2] = { ready_ev, pi.hProcess };
            if (WaitForMultipleObjects(2, waits, FALSE, 15000) == WAIT_OBJECT_0) ready = 1;
        } else if (is_hidden) {
            Sleep(500);
            ready = (WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT);
        } else {
            ULONGLONG lim = GetTickCount64() + 12000;
            while (GetTickCount64() < lim) {
                if (WaitForSingleObject(pi.hProcess, 0) != WAIT_TIMEOUT) break;
                hwnd = find_visible_class(wnd_class, pi.dwProcessId);
                if (hwnd) { ready = 1; break; }
                Sleep(4);
            }
        }
        QueryPerformanceCounter(&t1);
        times[r] = qpc_ms(t0, t1);

        if (!ready) {
            if (ready_ev) CloseHandle(ready_ev);
            CloseHandle(pi.hProcess);
            CloseHandle(job);
            return out;
        }

        if (r == runs - 1) {
            // Settle, then measure idle CPU and steady-state memory/handles/threads.
            Sleep(settle_ms);
            FILETIME c0, e0, k0, u0, c1, e1, k1, u1;
            GetProcessTimes(pi.hProcess, &c0, &e0, &k0, &u0);
            LARGE_INTEGER s0, s1;
            QueryPerformanceCounter(&s0);
            Sleep(sample_ms);
            QueryPerformanceCounter(&s1);
            GetProcessTimes(pi.hProcess, &c1, &e1, &k1, &u1);

            PROCESS_MEMORY_COUNTERS_EX pmc = { .cb = sizeof(pmc) };
            GetProcessMemoryInfo(pi.hProcess, (PROCESS_MEMORY_COUNTERS *)&pmc, sizeof(pmc));
            DWORD hcnt = 0;
            GetProcessHandleCount(pi.hProcess, &hcnt);
            DWORD thcnt = count_threads(pi.dwProcessId);

            double wall_ms = qpc_ms(s0, s1);
            double cpu_ms = (double)((ft_to_100ns(k1) - ft_to_100ns(k0)) +
                                     (ft_to_100ns(u1) - ft_to_100ns(u0))) / 10000.0;
            out.priv_mib = (double)pmc.PrivateUsage / (1024.0 * 1024.0);
            out.ws_mib = (double)pmc.WorkingSetSize / (1024.0 * 1024.0);
            out.handles = hcnt;
            out.threads = thcnt;
            out.cpu_ms = cpu_ms;
            out.cpu_pct = (cpu_ms / (wall_ms * (double)g_num_cpus)) * 100.0;
            out.ok = 1;
        }

        if (hwnd) PostMessageW(hwnd, WM_CLOSE, 0, 0);
        if (is_bar) {
            HWND ctrl = FindWindowW(L"WinBloodControl", NULL);
            if (ctrl) PostMessageW(ctrl, WM_HOTKEY, 1, 0);
        }
        WaitForSingleObject(pi.hProcess, 2000);
        if (ready_ev) CloseHandle(ready_ev);
        CloseHandle(pi.hProcess);
        CloseHandle(job); // Guarantees zero stray children.
        Sleep(150);
    }

    qsort(times, (size_t)runs, sizeof(double), cmp_double);
    out.launch_ms = times[runs / 2];
    return out;
}

static void print_row(const char *label, BenchResult r, int has_launch) {
    if (!r.ok) {
        printf("%-34s | FAILED\n", label);
        return;
    }
    if (has_launch) {
        printf("%-34s | %7.1f ms | %6.2f MiB | %6.2f MiB | %4lu | %3lu | %6.1f ms | %5.3f%%\n",
            label, r.launch_ms, r.priv_mib, r.ws_mib, r.handles, r.threads, r.cpu_ms, r.cpu_pct);
    } else {
        printf("%-34s | %10s | %6.2f MiB | %6.2f MiB | %4lu | %3lu | %6.1f ms | %5.3f%%\n",
            label, "n/a", r.priv_mib, r.ws_mib, r.handles, r.threads, r.cpu_ms, r.cpu_pct);
    }
}

int wmain(int argc, WCHAR **argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc < 2) {
        fwprintf(stderr, L"Usage: bench-desktop.exe <payload-dir>\n");
        return 1;
    }
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    g_qpc_freq_ms = (double)freq.QuadPart / 1000.0;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    g_num_cpus = si.dwNumberOfProcessors ? si.dwNumberOfProcessors : 1;

    DWORD pid = GetCurrentProcessId();
    swprintf(g_desktop, 80, L"WinBloodShellTest_%lu", pid);
    HDESK d = CreateDesktopW(g_desktop, NULL, NULL, 0, GENERIC_ALL, NULL);
    if (!d || !SetThreadDesktop(d)) {
        fprintf(stderr, "Failed to create private desktop (%lu)\n", GetLastError());
        return 2;
    }

    WCHAR dir[MAX_PATH];
    if (!GetFullPathNameW(argv[1], MAX_PATH, dir, NULL)) return 3;

    printf("WinBlood Pass-2 Candidate Private-Desktop Benchmark (%lu logical CPUs, 5.0 s settled window)\n", g_num_cpus);
    printf("%-34s | %10s | %10s | %10s | %4s | %3s | %9s | %6s\n",
        "Component", "Cold Ready", "PrivCommit", "WorkingSet", "Hnds", "Thr", "CPU/5s", "CPU %");
    printf("-----------------------------------+------------+------------+------------+------+-----+-----------+-------\n");

    int bar_only = (argc > 2 && !_wcsicmp(argv[2], L"--bar-only"));
    WCHAR p[MAX_PATH * 2];
    swprintf(p, ARRAYSIZE(p), L"%ls\\wb-bar.exe", dir);
    print_row("wb-bar (3-mon shell+tray+Start)", bench_app(p, NULL, L"WinBloodControl", 1, 0, 3, 2000, 5000), 1);
    if (bar_only) { CloseDesktop(d); return 0; }

    swprintf(p, ARRAYSIZE(p), L"%ls\\wb-files.exe", dir);
    print_row("wb-files (File Explorer)", bench_app(p, NULL, L"WinBloodFilesClass", 0, 0, 3, 1500, 5000), 1);

    swprintf(p, ARRAYSIZE(p), L"%ls\\wb-disk.exe", dir);
    print_row("wb-disk (Disk Analyzer, settled)", bench_app(p, dir, L"WinBloodDiskClass", 0, 0, 3, 1500, 5000), 1);

    swprintf(p, ARRAYSIZE(p), L"%ls\\wb-setup.exe", dir);
    print_row("wb-setup (--personalize)", bench_app(p, L"--personalize", L"WinBloodAppearance", 0, 0, 3, 1000, 5000), 1);

    swprintf(p, ARRAYSIZE(p), L"%ls\\zrq-ui.exe", dir);
    print_row("zrq-ui (Search popup, settled)", bench_app(p, L"--preview", L"ZrqFindPopupClass", 0, 0, 3, 3500, 5000), 1);

    swprintf(p, ARRAYSIZE(p), L"%ls\\zrq-gov-tray.exe", dir);
    print_row("zrq-gov-tray (TM visible 1000ms)", bench_app(p, L"--show --no-tray --instance pass2bench", L"ZrqTaskManagerWndClassV2", 0, 0, 3, 1500, 5000), 1);

    print_row("zrq-gov-tray (TM hidden 2000ms)", bench_app(p, L"--no-tray --instance pass2hidden", NULL, 0, 1, 1, 1500, 5000), 0);

    CloseDesktop(d);
    return 0;
}
