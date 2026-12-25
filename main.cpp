// TopHardwareMonitor - a minimal, single-line Windows hardware overlay.
// AI-generated source. See README.md for data sources and limitations.
// 0x0501 avoids a broken PdhValidatePathExA prototype in very old MinGW-w64
// headers. PdhAddEnglishCounterW (Vista+) is declared manually below.
#define _WIN32_WINNT 0x0501
#define NOMINMAX
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <pdh.h>
#include <powrprof.h>
#include <gdiplus.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cwchar>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#ifndef NAN
#define NAN (std::numeric_limits<double>::quiet_NaN())
#endif

extern "C" PDH_STATUS WINAPI PdhAddEnglishCounterW(PDH_HQUERY, LPCWSTR, DWORD_PTR, PDH_HCOUNTER*);

// PDH status values used below (from pdhmsg.h).
#ifndef PDH_CSTATUS_VALID_DATA
#define PDH_CSTATUS_VALID_DATA ((DWORD)0x00000000)
#endif
#ifndef PDH_CSTATUS_NEW_DATA
#define PDH_CSTATUS_NEW_DATA ((DWORD)0x00000001)
#endif
#ifndef PDH_MORE_DATA
#define PDH_MORE_DATA ((DWORD)0x800007D2)
#endif

// ---------------------------------------------------------------------------
// Shared state
// ---------------------------------------------------------------------------
static const UINT WM_TRAY = WM_APP + 1;
static const UINT WM_SAMPLE = WM_APP + 2;
static const UINT_PTR ID_EXIT = 1001;
static const double GB = 1073741824.0; // 1 GiB, shown as "GB"
static const double MB = 1000000.0;    // 1 MB/s = 1,000,000 bytes/s

// A NaN field means "not available" and is always rendered as N/A.
struct Sample {
    double cpu = NAN, cpuTemp = NAN, cpuMhz = NAN;
    double memUsed = NAN, memTotal = NAN, memPct = NAN;
    double gpu = NAN, gpuTemp = NAN, vramUsed = NAN, vramTotal = NAN;
    double power = NAN, gpuMhz = NAN;
    double diskR = NAN, diskW = NAN;
    double fps = NAN; // NaN = source missing, 0 = source present but no tracked game
};

static std::mutex g_mutex;
static Sample g_sample;
static std::atomic<bool> g_running(true);
static std::thread g_worker;
static HWND g_hwnd = nullptr;
static HINSTANCE g_instance = nullptr;
static NOTIFYICONDATAW g_nid;
static UINT g_taskbarMessage = 0;

// ---------------------------------------------------------------------------
// Small formatting helpers
// ---------------------------------------------------------------------------
static int formatW(wchar_t* buf, size_t count, const wchar_t* fmt, ...) {
    va_list args;
    va_start(args, fmt);
#ifdef _MSC_VER
    int result = _vsnwprintf_s(buf, count, _TRUNCATE, fmt, args);
#else
    int result = vswprintf(buf, count, fmt, args);
#endif
    va_end(args);
    return result;
}

static std::wstring val(const wchar_t* fmt, double v) {
    if (std::isnan(v)) return L"N/A";
    wchar_t buf[64];
    formatW(buf, 64, fmt, v);
    return buf;
}

static std::wstring pairVal(const wchar_t* fmt, double a, double b) {
    if (std::isnan(a) || std::isnan(b)) return L"N/A";
    wchar_t buf[96];
    formatW(buf, 96, fmt, a, b);
    return buf;
}

static std::wstring makeLine(const Sample& s) {
    std::wstring t = L"CPU ";
    t += val(L"%.0f%%", s.cpu) + L" " + val(L"%.0f℃", s.cpuTemp) + L" " + val(L"%.0fMHz", s.cpuMhz);
    t += L" | 内存 " + pairVal(L"%.1f/%.1fGB", s.memUsed, s.memTotal) + L" " + val(L"%.0f%%", s.memPct);
    t += L" | GPU " + val(L"%.0f%%", s.gpu) + L" " + val(L"%.0f℃", s.gpuTemp) + L" 显存 "
         + pairVal(L"%.1f/%.1fGB", s.vramUsed, s.vramTotal) + L" " + val(L"%.0fW", s.power) + L" "
         + val(L"%.0fMHz", s.gpuMhz);
    t += L" | SSD 读 " + val(L"%.1fMB/s", s.diskR) + L" 写 " + val(L"%.1fMB/s", s.diskW);
    t += L" | FPS " + val(L"%.0f", s.fps);
    return t;
}

// ---------------------------------------------------------------------------
// CPU and memory: GetSystemTimes / NtPowerInformation / GlobalMemoryStatusEx
// ---------------------------------------------------------------------------
struct CpuTimes {
    ULONGLONG idle = 0, kernel = 0, user = 0;
    bool primed = false;
};

static ULONGLONG fileTimeValue(const FILETIME& f) {
    return (static_cast<ULONGLONG>(f.dwHighDateTime) << 32) | f.dwLowDateTime;
}

static bool readCpuUsage(CpuTimes& prev, double& out) {
    FILETIME fi, fk, fu;
    if (!GetSystemTimes(&fi, &fk, &fu)) return false;
    ULONGLONG idle = fileTimeValue(fi), kernel = fileTimeValue(fk), user = fileTimeValue(fu);
    if (!prev.primed) {
        prev.idle = idle; prev.kernel = kernel; prev.user = user; prev.primed = true;
        return false; // needs two samples
    }
    ULONGLONG di = idle - prev.idle;
    ULONGLONG dt = (kernel - prev.kernel) + (user - prev.user);
    prev.idle = idle; prev.kernel = kernel; prev.user = user;
    if (dt == 0) return false;
    out = 100.0 * (1.0 - static_cast<double>(di) / static_cast<double>(dt));
    out = std::max(0.0, std::min(100.0, out));
    return true;
}

struct CpuPowerInfo {
    ULONG Number, MaxMhz, CurrentMhz, MhzLimit, MaxIdleState, CurrentIdleState;
};

static bool readCpuMhz(double& out) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    if (si.dwNumberOfProcessors == 0) return false;
    std::vector<CpuPowerInfo> info(si.dwNumberOfProcessors);
    NTSTATUS st = CallNtPowerInformation(ProcessorInformation, nullptr, 0, info.data(),
        static_cast<ULONG>(info.size() * sizeof(CpuPowerInfo)));
    if (st != 0) return false;
    double sum = 0.0;
    int count = 0;
    for (const CpuPowerInfo& p : info) {
        if (p.CurrentMhz > 0 && p.CurrentMhz < 100000) {
            sum += p.CurrentMhz;
            ++count;
        }
    }
    if (count == 0) return false;
    out = sum / count;
    return true;
}

static bool readMemory(Sample& s) {
    MEMORYSTATUSEX m = {};
    m.dwLength = sizeof(m);
    if (!GlobalMemoryStatusEx(&m) || m.ullTotalPhys == 0) return false;
    ULONGLONG used = m.ullTotalPhys - std::min(m.ullTotalPhys, m.ullAvailPhys);
    s.memTotal = m.ullTotalPhys / GB;
    s.memUsed = used / GB;
    s.memPct = 100.0 * static_cast<double>(used) / static_cast<double>(m.ullTotalPhys);
    return true;
}

// ---------------------------------------------------------------------------
// Disk and temperature: PDH counters
//   Disk:        \PhysicalDisk(_Total)\Disk Read/Write Bytes/sec
//   Temperature: \Thermal Zone Information(*)\Temperature (ACPI, Kelvin)
// ---------------------------------------------------------------------------
static bool pdhOk(PDH_STATUS st) {
    return st == ERROR_SUCCESS || st == PDH_CSTATUS_NEW_DATA;
}

struct PdhSampler {
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER readCounter = nullptr;
    PDH_HCOUNTER writeCounter = nullptr;
    PDH_HCOUNTER thermalCounter = nullptr;

    PdhSampler() {
        if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS) return;
        PdhAddEnglishCounterW(query, L"\\PhysicalDisk(_Total)\\Disk Read Bytes/sec", 0, &readCounter);
        PdhAddEnglishCounterW(query, L"\\PhysicalDisk(_Total)\\Disk Write Bytes/sec", 0, &writeCounter);
        PdhAddEnglishCounterW(query, L"\\Thermal Zone Information(*)\\Temperature", 0, &thermalCounter);
        PdhCollectQueryData(query);
    }

    ~PdhSampler() {
        if (query) PdhCloseQuery(query);
    }

    static bool getCounterValue(PDH_HCOUNTER counter, double& out) {
        if (!counter) return false;
        PDH_FMT_COUNTERVALUE value = {};
        if (!pdhOk(PdhGetFormattedCounterValue(counter, PDH_FMT_DOUBLE, nullptr, &value))) return false;
        if (value.CStatus != PDH_CSTATUS_VALID_DATA && value.CStatus != PDH_CSTATUS_NEW_DATA) return false;
        if (!std::isfinite(value.doubleValue) || value.doubleValue < 0.0) return false;
        out = value.doubleValue;
        return true;
    }

    static bool getThermalValue(PDH_HCOUNTER counter, double& out) {
        if (!counter) return false;
        DWORD size = 0, count = 0;
        PDH_STATUS st = PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &count, nullptr);
        if (st != PDH_MORE_DATA || size == 0 || count == 0) return false;
        std::vector<BYTE> buffer(size);
        auto items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data());
        st = PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &count, items);
        if (!pdhOk(st)) return false;
        double hottest = NAN;
        for (DWORD i = 0; i < count; ++i) {
            const PDH_FMT_COUNTERVALUE& v = items[i].FmtValue;
            if (v.CStatus != PDH_CSTATUS_VALID_DATA && v.CStatus != PDH_CSTATUS_NEW_DATA) continue;
            double celsius = v.doubleValue - 273.15;
            // Plausibility filter; reject sensor placeholders such as 0 K.
            if (celsius > -20.0 && celsius < 150.0 && (std::isnan(hottest) || celsius > hottest))
                hottest = celsius;
        }
        if (std::isnan(hottest)) return false;
        out = hottest;
        return true;
    }

    void read(Sample& s) {
        if (!query) return;
        if (PdhCollectQueryData(query) != ERROR_SUCCESS) return;
        double v;
        if (getCounterValue(readCounter, v)) s.diskR = v / MB;
        if (getCounterValue(writeCounter, v)) s.diskW = v / MB;
        if (getThermalValue(thermalCounter, v)) s.cpuTemp = v;
    }
};

// ---------------------------------------------------------------------------
// GPU: NVIDIA NVML loaded dynamically, so there is no hard dependency.
// ---------------------------------------------------------------------------
struct NvmlSampler {
    struct Utilization { unsigned int gpu; unsigned int memory; };
    struct Memory { unsigned long long total; unsigned long long free; unsigned long long used; };

    typedef int (*InitFn)();
    typedef int (*ShutdownFn)();
    typedef int (*GetHandleFn)(unsigned int, void**);
    typedef int (*UtilFn)(void*, Utilization*);
    typedef int (*TempFn)(void*, int, unsigned int*);
    typedef int (*MemoryFn)(void*, Memory*);
    typedef int (*PowerFn)(void*, unsigned int*);
    typedef int (*ClockFn)(void*, int, unsigned int*);

    HMODULE dll = nullptr;
    void* device = nullptr;
    bool inited = false;
    ShutdownFn shutdown = nullptr;
    UtilFn util = nullptr;
    TempFn temp = nullptr;
    MemoryFn memory = nullptr;
    PowerFn power = nullptr;
    ClockFn clock = nullptr;

    NvmlSampler() {
        dll = LoadLibraryW(L"nvml.dll");
        if (!dll) dll = LoadLibraryW(L"C:\\Program Files\\NVIDIA Corporation\\NVSMI\\nvml.dll");
        if (!dll) return;
        InitFn init = reinterpret_cast<InitFn>(GetProcAddress(dll, "nvmlInit_v2"));
        if (!init) init = reinterpret_cast<InitFn>(GetProcAddress(dll, "nvmlInit"));
        shutdown = reinterpret_cast<ShutdownFn>(GetProcAddress(dll, "nvmlShutdown"));
        GetHandleFn getHandle = reinterpret_cast<GetHandleFn>(GetProcAddress(dll, "nvmlDeviceGetHandleByIndex_v2"));
        util = reinterpret_cast<UtilFn>(GetProcAddress(dll, "nvmlDeviceGetUtilizationRates"));
        temp = reinterpret_cast<TempFn>(GetProcAddress(dll, "nvmlDeviceGetTemperature"));
        memory = reinterpret_cast<MemoryFn>(GetProcAddress(dll, "nvmlDeviceGetMemoryInfo"));
        power = reinterpret_cast<PowerFn>(GetProcAddress(dll, "nvmlDeviceGetPowerUsage"));
        clock = reinterpret_cast<ClockFn>(GetProcAddress(dll, "nvmlDeviceGetClockInfo"));
        if (!init || init() != 0) return;
        inited = true;
        if (!getHandle || getHandle(0, &device) != 0) device = nullptr;
    }

    ~NvmlSampler() {
        if (inited && shutdown) shutdown();
        if (dll) FreeLibrary(dll);
    }

    void read(Sample& s) {
        if (!inited || !device) return;
        Utilization u = {};
        if (util && util(device, &u) == 0 && u.gpu <= 100) s.gpu = u.gpu;

        unsigned int value = 0;
        if (temp && temp(device, 0 /* NVML_TEMPERATURE_GPU */, &value) == 0 && value < 150)
            s.gpuTemp = value;

        Memory m = {};
        if (memory && memory(device, &m) == 0 && m.total > 0 && m.used <= m.total) {
            s.vramUsed = static_cast<double>(m.used) / GB;
            s.vramTotal = static_cast<double>(m.total) / GB;
        }

        if (power && power(device, &value) == 0 && value <= 2000000) // milliwatts -> watts
            s.power = value / 1000.0;

        value = 0;
        if (clock && clock(device, 0 /* NVML_CLOCK_GRAPHICS */, &value) == 0 && value < 100000)
            s.gpuMhz = value;
    }
};

// ---------------------------------------------------------------------------
// FPS: optional RivaTuner Statistics Server shared memory.
// RTSS shares its mapping as "RTSSSharedMemoryV2". The header and app-entry
// prefix below follow the public SDK layout; the array stride is read from
// the header, so newer RTSS versions with larger entries remain compatible.
// ---------------------------------------------------------------------------
static bool readFps(double& out) {
    HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, L"RTSSSharedMemoryV2");
    if (!mapping) return false;
    const BYTE* view = static_cast<const BYTE*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
    bool sourceAvailable = false;
    if (view) {
        struct Header { DWORD signature, version, entrySize, arrOffset, arrSize; };
        struct AppPrefix {
            DWORD pid;
            char name[MAX_PATH];
            DWORD flags, time0, time1, frames;
        };
        Header h = {};
        memcpy(&h, view, sizeof(h));
        if (h.signature == 0x53535452 && (h.version >> 16) == 2 && h.entrySize >= sizeof(AppPrefix) &&
            h.arrSize > 0 && h.arrSize <= 4096) {
            unsigned long long needed = static_cast<unsigned long long>(h.arrOffset) +
                static_cast<unsigned long long>(h.entrySize) * h.arrSize;
            if (needed <= 64ULL * 1024 * 1024) {
                sourceAvailable = true;
                out = 0.0; // RTSS is running; no FPS for the foreground app means 0.
                HWND foreground = GetForegroundWindow();
                DWORD pid = 0;
                if (foreground) GetWindowThreadProcessId(foreground, &pid);
                for (DWORD i = 0; pid && i < h.arrSize; ++i) {
                    AppPrefix app;
                    memcpy(&app, view + h.arrOffset + static_cast<size_t>(i) * h.entrySize, sizeof(app));
                    if (app.pid != pid) continue;
                    if (app.time0 != 0 && app.time1 > app.time0 && app.frames > 0) {
                        double fps = 1000.0 * app.frames / static_cast<double>(app.time1 - app.time0);
                        if (std::isfinite(fps) && fps >= 0.0 && fps < 100000.0)
                            out = std::floor(fps + 0.5);
                    }
                    break;
                }
            }
        }
        UnmapViewOfFile(view);
    }
    CloseHandle(mapping);
    return sourceAvailable;
}

static void sampleLoop() {
    CpuTimes cpuTimes;
    PdhSampler pdh;
    NvmlSampler nvml;
    while (g_running.load()) {
        Sleep(1000);
        if (!g_running.load()) break;

        Sample s;
        double v;
        if (readCpuUsage(cpuTimes, v)) s.cpu = v;
        if (readCpuMhz(v)) s.cpuMhz = v;
        readMemory(s);
        pdh.read(s);
        nvml.read(s);
        if (readFps(v)) s.fps = v;

        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_sample = s;
        }
        if (g_hwnd) PostMessageW(g_hwnd, WM_SAMPLE, 0, 0);
    }
}

// ---------------------------------------------------------------------------
// Overlay rendering (GDI+, per-pixel alpha through UpdateLayeredWindow)
// ---------------------------------------------------------------------------
static void paint() {
    Sample s;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        s = g_sample;
    }
    std::wstring text = makeLine(s);

    std::unique_ptr<Gdiplus::FontFamily> family;
    const wchar_t* fonts[] = { L"Microsoft YaHei UI", L"Microsoft YaHei", L"Segoe UI", L"Arial" };
    for (const wchar_t* name : fonts) {
        Gdiplus::FontFamily candidate(name);
        if (candidate.GetLastStatus() == Gdiplus::Ok) {
            family.reset(new Gdiplus::FontFamily(name));
            break;
        }
    }
    if (!family) return;

    Gdiplus::StringFormat format;
    format.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap | Gdiplus::StringFormatFlagsNoClip);
    Gdiplus::GraphicsPath path;
    Gdiplus::RectF bounds;
    float fontSize = 21.0f; // pixels; 20 px is the hard minimum
    int screenWidth = GetSystemMetrics(SM_CXSCREEN);
    if (screenWidth <= 0) screenWidth = 1920;
    for (;;) {
        path.Reset();
        if (path.AddString(text.c_str(), static_cast<INT>(text.size()), family.get(), Gdiplus::FontStyleRegular,
                fontSize, Gdiplus::PointF(0.0f, 0.0f), &format) != Gdiplus::Ok)
            return;
        path.GetBounds(&bounds);
        if (bounds.Width + 16.0f <= screenWidth - 8 || fontSize <= 20.0f) break;
        fontSize -= 1.0f;
    }

    const float pad = 8.0f;
    int width = static_cast<int>(std::ceil(bounds.Width + 2.0f * pad));
    int height = static_cast<int>(std::ceil(bounds.Height + 2.0f * pad));
    if (width < 1 || height < 1) return;
    Gdiplus::Matrix move;
    move.Translate(pad - bounds.X, pad - bounds.Y);
    path.Transform(&move);

    int left = 0, top = 0, monitorWidth = screenWidth;
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    HMONITOR monitor = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    if (monitor && GetMonitorInfoW(monitor, &mi)) {
        left = mi.rcMonitor.left;
        top = mi.rcMonitor.top;
        monitorWidth = mi.rcMonitor.right - mi.rcMonitor.left;
    }
    int x = left + (monitorWidth - width) / 2;

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC screen = GetDC(nullptr);
    HDC mem = screen ? CreateCompatibleDC(screen) : nullptr;
    void* bits = nullptr;
    HBITMAP bitmap = mem ? CreateDIBSection(mem, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    if (screen && mem && bitmap && bits) {
        HGDIOBJ old = SelectObject(mem, bitmap);
        {
            // Wrapping the DIB as PARGB makes GDI+ write premultiplied alpha,
            // which is exactly what UpdateLayeredWindow expects.
            Gdiplus::Bitmap surface(width, height, width * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(bits));
            Gdiplus::Graphics g(&surface);
            if (g.GetLastStatus() == Gdiplus::Ok) {
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
                g.Clear(Gdiplus::Color(0, 0, 0, 0));
                Gdiplus::Pen outline(Gdiplus::Color(235, 0, 0, 0), 5.0f);
                outline.SetLineJoin(Gdiplus::LineJoinRound);
                Gdiplus::SolidBrush fill(Gdiplus::Color(255, 255, 255, 255));
                g.DrawPath(&outline, &path);
                g.FillPath(&fill, &path);
            }
        }
        BLENDFUNCTION blend = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        POINT destination = { x, top };
        SIZE size = { width, height };
        POINT source = { 0, 0 };
        UpdateLayeredWindow(g_hwnd, screen, &destination, &size, mem, &source, 0, &blend, ULW_ALPHA);
        SelectObject(mem, old);
    }
    if (bitmap) DeleteObject(bitmap);
    if (mem) DeleteDC(mem);
    if (screen) ReleaseDC(nullptr, screen);

    // Re-assert topmost in case another topmost window took the top slot.
    SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

// ---------------------------------------------------------------------------
// Tray icon and window procedure
// ---------------------------------------------------------------------------
static bool addTrayIcon() {
    ZeroMemory(&g_nid, sizeof(g_nid));
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = LoadIconW(g_instance, MAKEINTRESOURCEW(101));
    if (!g_nid.hIcon) g_nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    lstrcpynW(g_nid.szTip, L"顶部性能监控", ARRAYSIZE(g_nid.szTip));
    return Shell_NotifyIconW(NIM_ADD, &g_nid) != FALSE;
}

static void showTrayMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, ID_EXIT, L"退出");
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_hwnd);
    int command = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
        pt.x, pt.y, 0, g_hwnd, nullptr);
    PostMessageW(g_hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
    if (command == static_cast<int>(ID_EXIT)) DestroyWindow(g_hwnd);
}

static LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_taskbarMessage && msg == g_taskbarMessage) {
        addTrayIcon(); // Explorer restarted: re-create the tray icon.
        return 0;
    }
    switch (msg) {
    case WM_TRAY:
        if (LOWORD(lParam) == WM_RBUTTONUP || LOWORD(lParam) == WM_CONTEXTMENU || LOWORD(lParam) == WM_LBUTTONUP)
            showTrayMenu();
        return 0;
    case WM_SAMPLE:
        paint();
        return 0;
    case WM_DISPLAYCHANGE:
        paint();
        return 0;
    case WM_COMMAND:
        if (LOWORD(wParam) == ID_EXIT) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        g_running.store(false);
        if (g_worker.joinable()) g_worker.join();
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\TopHardwareMonitor.SingleInstance");
    if (!mutex) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return 0;
    }

    g_instance = instance;
    Gdiplus::GdiplusStartupInput gdiInput;
    ULONG_PTR gdiToken = 0;
    if (Gdiplus::GdiplusStartup(&gdiToken, &gdiInput, nullptr) != Gdiplus::Ok) {
        CloseHandle(mutex);
        return 1;
    }

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = windowProc;
    wc.hInstance = instance;
    wc.lpszClassName = L"TopHardwareMonitorOverlay";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    wc.hIconSm = wc.hIcon;
    if (!wc.hIcon) wc.hIcon = wc.hIconSm = LoadIconW(nullptr, IDI_APPLICATION);
    if (!RegisterClassExW(&wc)) {
        Gdiplus::GdiplusShutdown(gdiToken);
        CloseHandle(mutex);
        return 1;
    }

    g_taskbarMessage = RegisterWindowMessageW(L"TaskbarCreated");
    g_hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        wc.lpszClassName, L"TopHardwareMonitor", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, nullptr);
    if (!g_hwnd) {
        Gdiplus::GdiplusShutdown(gdiToken);
        CloseHandle(mutex);
        return 1;
    }

    addTrayIcon();
    paint(); // first frame shows N/A until the sampler has real values
    ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
    g_worker = std::thread(sampleLoop);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    Gdiplus::GdiplusShutdown(gdiToken);
    CloseHandle(mutex);
    return static_cast<int>(msg.wParam);
}
