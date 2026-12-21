#define UNICODE
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0a00
#define PSAPI_VERSION 2
#include <windows.h>
#include <windowsx.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <stdlib.h>

static const WCHAR name[] = L"BackMemBoost";
static const WCHAR runKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const WCHAR settings[] = L"Software\\BackMemBoost";
enum { REFRESH = 1, RESTORE, STARTUP, QUIT, DRAG, VERIFY };
enum { FLOATING = -1, GRIP = 8 };
static int edge = FLOATING;
static BOOL folded, menuOpen;

static DWORD ownerPid(HWND window) {
    DWORD pid = 0;
    if (window) GetWindowThreadProcessId(window, &pid);
    return pid;
}

static BOOL logonId(HANDLE process, LUID *id) {
    TOKEN_STATISTICS stats;
    HANDLE token;
    DWORD size;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return FALSE;
    BOOL ok = GetTokenInformation(token, TokenStatistics, &stats, sizeof stats, &size);
    CloseHandle(token);
    if (ok) *id = stats.AuthenticationId;
    return ok;
}

enum { SKIP, IDLE_ONLY, NORMAL_TRIM };
enum { SAMPLE_MS = 180, MIN_AGE_SEC = 30 };

// The process graph, activity samples and paths live only for the duration of a click.
typedef struct App {
    struct App *next, *parent, *anchor;
    DWORD pid, ppid;
    HWND main, tray;
    BOOL visible, eligible, blocked;
    BOOL hasWindow, gui, windowless, system, web, sampled;
    int plan;
    ULONG64 cycles, transfers;
    FILETIME born;
    WCHAR *path;
} App;
static App *apps;
static HANDLE scanHeap;
static DWORD foreground, shell;
static FILETIME scanStart;
static LUID user;
static ULONGLONG sampleTime;

static App *findApp(DWORD pid) {
    for (App *a = apps; a; a = a->next)
        if (a->pid == pid) return a;
    return NULL;
}

static BOOL shown(HWND w) {
    if (!IsWindowVisible(w) || IsIconic(w)) return FALSE;
    RECT r;
    DWORD cloak;
    if (GetWindowRect(w, &r) && IsRectEmpty(&r)) return FALSE;
    return FAILED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloak, sizeof cloak)) || !cloak;
}

static BOOL inBackground(HWND w) {
    if (GetWindow(w, GW_OWNER) || (GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOOLWINDOW))
        return FALSE;
    if (IsIconic(w)) return TRUE;
    if (IsWindowVisible(w) || (GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_NOACTIVATE)) return FALSE;
    DWORD style = GetWindowLongW(w, GWL_STYLE);
    if ((style & WS_CHILD) || !(style & WS_MINIMIZEBOX)) return FALSE;
    RECT r;
    if (!GetWindowRect(w, &r) || IsRectEmpty(&r)) return FALSE;
    const DWORD frame = WS_CAPTION | WS_SYSMENU;
    if ((style & frame) == frame) return TRUE;
    // Some tray apps keep a sizable, frameless window instead of a caption.
    return (style & WS_THICKFRAME) && r.right - r.left >= 120 && r.bottom - r.top >= 60;
}

static BOOL CALLBACK collect(HWND w, LPARAM recheck) {
    DWORD pid = ownerPid(w);
    App *a = findApp(pid);
    BOOL visible = pid == foreground || shown(w);
    // Do not use a stale protection list if another app appeared during the scan.
    if (recheck) return !visible || (a && a->visible);
    if (!a) return TRUE;
    a->hasWindow = TRUE;
    if (visible) a->visible = TRUE;
    else if (!a->main && inBackground(w)) a->main = w;
    else if (!a->tray && !IsWindowVisible(w) && !GetWindow(w, GW_OWNER)) {
        RECT r;
        if (GetWindowRect(w, &r) && r.right - r.left >= 64 && r.bottom - r.top >= 32)
            a->tray = w;
    }
    return TRUE;
}

static BOOL created(HANDLE p, FILETIME *time) {
    FILETIME exitTime, kernel, cpu;
    return GetProcessTimes(p, time, &exitTime, &kernel, &cpu);
}

// PROCESS_MEMORY_COUNTERS_EX2 layout, also usable with older Win32 headers.
typedef struct {
    PROCESS_MEMORY_COUNTERS_EX base;
    SIZE_T privateWS;
    ULONG64 sharedCommit;
} MemoryCounters;

static BOOL sameImage(const WCHAR *a, const WCHAR *b) {
    return CompareStringOrdinal(a, -1, b, -1, TRUE) == CSTR_EQUAL;
}

static int directoryLength(const WCHAR *path) {
    int n = lstrlenW(path);
    while (n && path[n - 1] != L'\\') --n;
    return n;
}

static BOOL starts(const WCHAR *path, const WCHAR *prefix, int len) {
    return CompareStringOrdinal(path, len, prefix, len, TRUE) == CSTR_EQUAL;
}

static int sizeClass(HANDLE p) {
    MemoryCounters m;
    m.privateWS = 0;
    if (!GetProcessMemoryInfo(p, (PROCESS_MEMORY_COUNTERS *)&m, sizeof m)) return SKIP;
    if (m.privateWS >= (8u << 20) || m.base.WorkingSetSize >= (64u << 20)) return NORMAL_TRIM;
    return m.privateWS >= (2u << 20) || m.base.WorkingSetSize >= (24u << 20) ? IDLE_ONLY : SKIP;
}

static BOOL activity(HANDLE p, ULONG64 *cycles, ULONG64 *transfers) {
    IO_COUNTERS io;
    if (!QueryProcessCycleTime(p, cycles) || !GetProcessIoCounters(p, &io)) return FALSE;
    *transfers = io.ReadOperationCount + io.WriteOperationCount;
    return TRUE;
}

static BOOL oldEnough(FILETIME born) {
    ULARGE_INTEGER t, start;
    t.LowPart = born.dwLowDateTime;
    t.HighPart = born.dwHighDateTime;
    start.LowPart = scanStart.dwLowDateTime;
    start.HighPart = scanStart.dwHighDateTime;
    return start.QuadPart >= t.QuadPart + MIN_AGE_SEC * 10000000ULL;
}

// All activity checks use limited query rights. Unknown targets stay ineligible.
static BOOL identify(App *a, const WCHAR *windows, int winLen) {
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, a->pid);
    if (!p) return TRUE;
    WCHAR path[MAX_PATH];
    DWORD n = ARRAYSIZE(path);
    BOOL ok = TRUE;
    if (created(p, &a->born) && CompareFileTime(&a->born, &scanStart) <= 0 &&
        QueryFullProcessImageNameW(p, 0, path, &n)) {
        BOOL critical;
        LUID id;
        a->eligible = a->pid != GetCurrentProcessId() && a->pid != shell &&
            IsProcessCritical(p, &critical) && !critical && logonId(p, &id) &&
            id.LowPart == user.LowPart && id.HighPart == user.HighPart;
        if (a->eligible || a->visible) {
            a->path = HeapAlloc(scanHeap, 0, (n + 1) * sizeof(WCHAR));
            if (a->path) lstrcpyW(a->path, path);
            else ok = FALSE;
        }
        if (a->eligible) {
            a->system = (int)n > winLen && path[winLen] == L'\\' && starts(path, windows, winLen);
            a->web = sameImage(path + directoryLength(path), L"msedgewebview2.exe");
            a->gui = GetGuiResources(p, GR_USEROBJECTS) != 0;
            a->windowless = !a->hasWindow && a->gui && GetGuiResources(p, GR_GDIOBJECTS) != 0;
            a->plan = sizeClass(p);
            DWORD priority = GetPriorityClass(p);
            a->sampled = oldEnough(a->born) &&
                (priority == NORMAL_PRIORITY_CLASS || priority == BELOW_NORMAL_PRIORITY_CLASS ||
                 priority == IDLE_PRIORITY_CLASS) && activity(p, &a->cycles, &a->transfers);
        }
    }
    CloseHandle(p);
    return ok;
}

static App *rootOf(App *a) {
    while (a->parent) a = a->parent;
    return a;
}

static BOOL groupApps(void) {
    WCHAR windows[MAX_PATH];
    UINT n = GetWindowsDirectoryW(windows, ARRAYSIZE(windows));
    if (!n || n >= ARRAYSIZE(windows)) return FALSE;
    for (App *a = apps; a; a = a->next)
        if (!identify(a, windows, n)) return FALSE;
    App *front = findApp(foreground);
    if (!front || !front->visible || !front->path) return FALSE;

    // Protection spans directories. Permission to trim an app follows narrower rules.
    for (App *a = apps; a; a = a->next) {
        if (!a->ppid || a->pid == shell || (!a->eligible && !a->visible)) continue;
        App *p = findApp(a->ppid);
        if (!p || !p->eligible || rootOf(p) == a) continue;
        if (!a->path) p->blocked = TRUE;
        else if (CompareFileTime(&a->born, &p->born) >= 0) a->parent = p;
    }
    for (App *v = apps; v; v = v->next) {
        if (v->blocked || v->visible) rootOf(v)->blocked = TRUE;
        if (v->visible && v->path)
            for (App *a = apps; a; a = a->next)
                if (a->path && sameImage(a->path, v->path)) rootOf(a)->blocked = TRUE;
    }
    // A shared WebView2 runtime can serve more than one host.
    for (App *v = apps; v; v = v->next)
        if (v->web && rootOf(v)->blocked)
            for (App *a = apps; a; a = a->next)
                if (a->web && sameImage(v->path, a->path)) a->blocked = TRUE;
    return TRUE;
}

static BOOL helperFolder(const WCHAR *dir) {
    static const WCHAR *const names[] = {
        L"bin\\", L"helpers\\", L"resources\\", L"cef\\", L"lib\\", L"runtime\\", L"x64\\"
    };
    int n = directoryLength(dir);
    for (UINT i = 0; i < ARRAYSIZE(names); ++i) {
        int len = lstrlenW(names[i]);
        if (n == len && starts(dir, names[i], len)) return TRUE;
    }
    return FALSE;
}

// Require an installed runtime and a verified host, not just an executable name.
static BOOL webRuntime(const WCHAR *path) {
    static const WCHAR component[] = L"\\EdgeWebView\\Application\\";
    int len = directoryLength(path) - (int)ARRAYSIZE(component);
    for (int i = 2; i <= len; ++i)
        if (path[i] == L'\\' && starts(path + i, component, ARRAYSIZE(component) - 1)) return TRUE;
    return FALSE;
}

// Find the window or GUI host that anchors this process.
static App *selectHost(App *a) {
    if (!a->eligible || !a->plan || a->blocked || rootOf(a)->blocked) return NULL;
    if (a->web) {
        App *browser = a;
        while (browser->parent && sameImage(browser->path, browser->parent->path))
            browser = browser->parent;
        App *host = browser->parent;
        if (!host || host->web || !host->gui || a->system || !webRuntime(a->path) ||
            (host->hasWindow && !host->main && !host->tray)) return NULL;
        a->plan = IDLE_ONLY;
        return host;
    }
    BOOL switched = FALSE;
    App *fallback = NULL;
    for (App *p = a; p; p = p->parent) {
        if (p->main) return p;
        if (!fallback && !p->system && !p->web && p->gui &&
            (p->tray || (p->windowless && !p->parent &&
                         (p->ppid == shell || !p->ppid || !findApp(p->ppid)))))
            fallback = p;
        App *parent = p->parent;
        if (!parent || parent->web) break;
        if (sameImage(p->path, parent->path)) continue;
        if (switched) return NULL;
        if (parent->system || p->system) break;
        switched = TRUE;
        int len = directoryLength(parent->path);
        if (len <= 3 || directoryLength(p->path) < len || !starts(p->path, parent->path, len)) break;
        if (len != directoryLength(p->path)) {
            if (!helperFolder(p->path + len)) break;
            a->plan = IDLE_ONLY;
        }
    }
    a->plan = IDLE_ONLY;
    return fallback;
}

static BOOL sameProcess(HANDLE p, const App *a) {
    FILETIME time;
    return created(p, &time) && CompareFileTime(&time, &a->born) == 0;
}

static BOOL quiet(const App *a) {
    if (!a->sampled) return FALSE;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, a->pid);
    if (!p) return FALSE;
    ULONG64 cycles, transfers;
    BOOL ok = sameProcess(p, a) && activity(p, &cycles, &transfers) &&
              cycles == a->cycles && transfers == a->transfers;
    CloseHandle(p);
    return ok;
}

static BOOL trim(const App *a) {
    for (const App *p = a; p; p = p->parent) {
        if (p->main && (ownerPid(p->main) != p->pid || !inBackground(p->main))) return FALSE;
        if (a->plan == IDLE_ONLY && !quiet(p)) return FALSE;
        if (p == a->anchor) break;
    }
    if (a->anchor->tray && !a->anchor->main &&
        (ownerPid(a->anchor->tray) != a->anchor->pid || IsWindowVisible(a->anchor->tray))) return FALSE;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, a->pid);
    if (!p) return FALSE;
    BOOL ok = sameProcess(p, a) && sizeClass(p) >= a->plan;
    CloseHandle(p);
    if (!ok) return FALSE;

    p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_QUOTA, FALSE, a->pid);
    if (!p) return FALSE;
    ok = sameProcess(p, a) && ownerPid(GetForegroundWindow()) == foreground && EmptyWorkingSet(p);
    CloseHandle(p);
    return ok;
}

static BOOL snapshot(void) {
    DWORD session;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return FALSE;
    HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (list == INVALID_HANDLE_VALUE) return FALSE;
    PROCESSENTRY32W item;
    item.dwSize = sizeof item;
    BOOL ok = FALSE;
    if (Process32FirstW(list, &item)) {
        do {
            DWORD other;
            if (!ProcessIdToSessionId(item.th32ProcessID, &other) || other != session) continue;
            App *a = HeapAlloc(scanHeap, HEAP_ZERO_MEMORY, sizeof *a);
            if (!a) goto finish;
            a->next = apps;
            apps = a;
            a->pid = item.th32ProcessID;
            a->ppid = item.th32ParentProcessID;
        } while (Process32NextW(list, &item));
        ok = GetLastError() == ERROR_NO_MORE_FILES;
    }
finish:
    CloseHandle(list);
    return ok;
}

static void endScan(void) {
    if (scanHeap) HeapDestroy(scanHeap);
    scanHeap = NULL;
    apps = NULL;
}

// One observation interval for all extra candidates, with no idle polling.
static int prepare(void) {
    GetSystemTimePreciseAsFileTime(&scanStart);
    foreground = ownerPid(GetForegroundWindow());
    shell = ownerPid(GetShellWindow());
    if (!foreground || !shell || !logonId(GetCurrentProcess(), &user)) return -1;
    scanHeap = HeapCreate(HEAP_NO_SERIALIZE, 0, 0);
    if (!scanHeap) return -1;
    if (!snapshot() || !EnumWindows(collect, 0) || !groupApps()) {
        endScan();
        return -1;
    }
    BOOL wait = FALSE;
    for (App *a = apps; a; a = a->next) {
        a->anchor = selectHost(a);
        if (a->anchor && a->plan == IDLE_ONLY) {
            if (!a->sampled || a->system || !a->anchor->sampled) a->anchor = NULL;
            else wait = TRUE;
        }
    }
    sampleTime = GetTickCount64();
    return wait;
}

// Release the temporary heap only after both system memory readings.
static int trimCandidates(void) {
    int done = -1;
    ULONGLONG elapsed = GetTickCount64() - sampleTime;
    if (scanHeap && elapsed < 1500 && ownerPid(GetForegroundWindow()) == foreground &&
        EnumWindows(collect, 1)) {
        done = 0;
        for (App *a = apps; a; a = a->next) {
            if (!a->anchor || (a->plan == IDLE_ONLY && elapsed + 16 < SAMPLE_MS)) continue;
            if (ownerPid(GetForegroundWindow()) != foreground) break;
            done += trim(a);
        }
    }
    return done;
}

static void menu(HWND w) {
    WCHAR path[MAX_PATH + 1], current[ARRAYSIZE(path)];
    DWORD n = GetModuleFileNameW(NULL, path + 1, MAX_PATH);
    BOOL valid = n && n <= MAX_PATH - 2;
    if (valid) {
        path[0] = path[n + 1] = L'"';
        path[n + 2] = 0;
    }
    DWORD bytes = sizeof current;
    LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, runKey, name, RRF_RT_REG_SZ,
                                  NULL, current, &bytes);
    BOOL enabled = valid && status == ERROR_SUCCESS && !lstrcmpiW(path, current);
    HMENU popup = CreatePopupMenu();
    if (!popup) return;
    AppendMenuW(popup, enabled ? MF_CHECKED : MF_STRING, STARTUP, L"开机自启");
    AppendMenuW(popup, MF_STRING, QUIT, L"退出");
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(w);
    UINT command = TrackPopupMenu(popup, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                  pt.x, pt.y, 0, w, NULL);
    DestroyMenu(popup);
    if (command == QUIT) DestroyWindow(w);
    if (command != STARTUP) return;
    if (enabled)
        status = RegDeleteKeyValueW(HKEY_CURRENT_USER, runKey, name);
    else if (valid)
        status = RegSetKeyValueW(HKEY_CURRENT_USER, runKey, name, REG_SZ, path,
                                 (n + 3) * sizeof(WCHAR));
    else status = ERROR_FILENAME_EXCED_RANGE;
    if (status != ERROR_SUCCESS)
        MessageBoxW(w, L"无法更改开机自启。请检查程序路径长度和当前用户的注册表权限。", name, MB_ICONWARNING);
}

static DWORD load = 101;
static WCHAR label[32];
static COLORREF accent;
static BOOL reporting;
#define MINT RGB(79, 224, 193)
#define GOLD RGB(255, 194, 104)
#define WHITE RGB(245, 247, 251)

static void refresh(HWND w) {
    MEMORYSTATUSEX m;
    m.dwLength = sizeof m;
    DWORD value = GlobalMemoryStatusEx(&m) ? m.dwMemoryLoad : 101;
    if (!reporting && value == load && label[0]) return;
    reporting = FALSE;
    load = value;
    accent = load < 80 ? MINT : load < 90 ? GOLD : RGB(255, 125, 128);
    if (load <= 100) wsprintfW(label, L"%lu%%", load);
    else lstrcpyW(label, L"—");
    InvalidateRect(w, NULL, FALSE);
}

static void formatDelta(const MEMORYSTATUSEX *before, const MEMORYSTATUSEX *after) {
    LONGLONG usedBefore = (LONGLONG)(before->ullTotalPhys - before->ullAvailPhys);
    LONGLONG usedAfter = (LONGLONG)(after->ullTotalPhys - after->ullAvailPhys);
    LONGLONG bytes = usedAfter - usedBefore;
    WCHAR sign = bytes < 0 ? L'−' : L'+';
    ULONGLONG n = bytes < 0 ? -bytes : bytes;
    accent = bytes < 0 ? MINT : bytes > 0 ? GOLD : WHITE;
    if (!n) lstrcpyW(label, L"0 KiB");
    else if (n < 1 << 20) wsprintfW(label, L"%c%lu KiB", sign, (DWORD)(n >> 10));
    else {
        BOOL gb = n >= 1ULL << 30;
        DWORD unit = gb ? 1 << 30 : 1 << 20;
        DWORD scale = gb ? 100 : 10;
        DWORD value = (DWORD)((n * scale + unit / 2) / unit);
        wsprintfW(label, gb ? L"%c%lu.%02lu GiB" : L"%c%lu.%lu MiB",
                  sign, value / scale, value % scale);
    }
}

static void finishClick(HWND w) {
    MEMORYSTATUSEX before, after;
    before.dwLength = after.dwLength = sizeof before;
    accent = WHITE;
    int done;
    if (!scanHeap) lstrcpyW(label, L"检查失败");
    else if (!GlobalMemoryStatusEx(&before)) lstrcpyW(label, L"读取失败");
    else if ((done = trimCandidates()) < 0) lstrcpyW(label, L"检查失败");
    else if (!done) lstrcpyW(label, L"无可清理项");
    else if (!GlobalMemoryStatusEx(&after)) lstrcpyW(label, L"读取失败");
    else formatDelta(&before, &after);
    endScan();
    InvalidateRect(w, NULL, FALSE);
    if (!SetTimer(w, RESTORE, 3000, NULL)) refresh(w);
}

static void onClick(HWND w) {
    if (reporting) return;
    reporting = TRUE;
    if (prepare() > 0 && SetTimer(w, VERIFY, SAMPLE_MS, NULL)) {
        accent = WHITE;
        lstrcpyW(label, L"检查中…");
        InvalidateRect(w, NULL, FALSE);
    } else finishClick(w);
}

static void paint(HWND w) {
    PAINTSTRUCT ps;
    HDC screen = BeginPaint(w, &ps);
    RECT r;
    GetClientRect(w, &r);
    if (folded) {
        BOOL vertical = r.right < r.bottom;
        int pad = min(r.right, r.bottom) / 4;
        SetDCBrushColor(screen, RGB(22, 29, 40));
        FillRect(screen, &r, GetStockObject(DC_BRUSH));
        InflateRect(&r, vertical ? -pad : -r.right / 4, vertical ? -r.bottom / 4 : -pad);
        SetDCBrushColor(screen, accent);
        FillRect(screen, &r, GetStockObject(DC_BRUSH));
        EndPaint(w, &ps);
        return;
    }
    // Draw the dial and type at 3x for smooth edges, only when the display changes.
    int width = r.right * 3, height = r.bottom * 3;
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, width, height);
    HGDIOBJ old = SelectObject(dc, bmp);
    RECT box = {0, 0, width, height};
    SetDCBrushColor(dc, RGB(22, 29, 40));
    FillRect(dc, &box, GetStockObject(DC_BRUSH));
    if (!reporting) {
        int c = height / 2, radius = height / 4;
        for (int i = 0; i < 2; ++i) {
            HPEN pen = CreatePen(PS_SOLID, height / 13, i ? accent : RGB(54, 67, 82));
            HGDIOBJ saved = SelectObject(dc, pen);
            MoveToEx(dc, c + height / 10, c - radius, NULL);
            AngleArc(dc, c + height / 10, c, radius, 90, i ? -3.6f * (load <= 100 ? load : 0) : 360);
            SelectObject(dc, saved);
            DeleteObject(pen);
        }
        box.left = height * 9 / 10;
        box.right -= height / 6;
    }
    int size = load < 100 ? 21 : 19;
    if (reporting) {
        int len = lstrlenW(label);
        size = len > 10 ? 15 : (len == 10 || label[0] > 0x3000) ? 16 : 18;
    }
    HFONT font = CreateFontW(-MulDiv(height, size, 40), 0, 0, 0, FW_SEMIBOLD,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    HGDIOBJ saved = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, reporting ? accent : WHITE);
    DrawTextW(dc, label, -1, &box, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SetStretchBltMode(screen, HALFTONE);
    StretchBlt(screen, 0, 0, r.right, r.bottom, dc, 0, 0, width, height, SRCCOPY);
    SelectObject(dc, saved);
    DeleteObject(font);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(w, &ps);
}

static HMONITOR cachedMonitor;
static RECT workArea(HMONITOR monitor) {
    static RECT area;
    if (monitor == cachedMonitor) return area;
    MONITORINFO info;
    info.cbSize = sizeof info;
    if (!GetMonitorInfoW(monitor, &info)) {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
        cachedMonitor = NULL;
        return area;
    }
    cachedMonitor = monitor;
    area = info.rcWork;
    // An auto-hidden taskbar can leave nearly the entire monitor in rcWork.
    APPBARDATA bar = {.cbSize = sizeof bar};
    for (UINT side = ABE_LEFT; side <= ABE_BOTTOM; ++side) {
        bar.rc = info.rcMonitor;
        bar.uEdge = side;
        HWND taskbar = (HWND)SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &bar);
        RECT t, m = info.rcMonitor;
        if (!taskbar || !GetWindowRect(taskbar, &t)) continue;
        int width = t.right - t.left, height = t.bottom - t.top;
        if (side == ABE_LEFT)   area.left   = max(area.left, m.left + width);
        if (side == ABE_RIGHT)  area.right  = min(area.right, m.right - width);
        if (side == ABE_TOP)    area.top    = max(area.top, m.top + height);
        if (side == ABE_BOTTOM) area.bottom = min(area.bottom, m.bottom - height);
    }
    return area;
}

// Constrain the expanded footprint first. Only the grip shrinks at the edge.
static RECT layout(RECT area, int x, int y, int dpi, BOOL snap) {
    int width = MulDiv(100, dpi, 96), height = MulDiv(40, dpi, 96);
    int grip = MulDiv(GRIP, dpi, 96);
    int right = area.right - width, bottom = area.bottom - height;
    x = max(area.left, min(x, right));
    y = max(area.top, min(y, bottom));
    if (snap) {
        int distance[] = {x - area.left, y - area.top, right - x, bottom - y};
        edge = FLOATING;
        for (int i = ABE_LEFT; i <= ABE_BOTTOM; ++i)
            if (distance[i] <= grip && (edge == FLOATING || distance[i] < distance[edge])) edge = i;
    }
    if (folded) {
        if (edge == ABE_LEFT || edge == ABE_RIGHT) width = grip;
        else height = grip;
    }
    if (edge == ABE_LEFT) x = area.left;
    if (edge == ABE_TOP) y = area.top;
    if (edge == ABE_RIGHT) x = area.right - width;
    if (edge == ABE_BOTTOM) y = area.bottom - height;
    return (RECT){x, y, x + width, y + height};
}

static void position(HWND w, RECT area, int x, int y, int dpi, BOOL snap) {
    RECT r = layout(area, x, y, dpi, snap), old;
    if (GetWindowRect(w, &old) && EqualRect(&old, &r)) return;
    SetWindowPos(w, NULL, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOACTIVATE | SWP_NOZORDER);
}

static void refit(HWND w, BOOL snap) {
    RECT r;
    GetWindowRect(w, &r);
    RECT area = workArea(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST));
    position(w, area, r.left, r.top, GetDpiForWindow(w), snap);
}

// Store a point on the monitor and fractions of the expanded window's travel.
typedef struct { POINT screen; WORD x, y; int side; } Placement;

static void savePlacement(HWND w) {
    RECT r;
    if (!GetWindowRect(w, &r)) return;
    RECT a = workArea(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST));
    int dx = (a.right - a.left) - (r.right - r.left);
    int dy = (a.bottom - a.top) - (r.bottom - r.top);
    Placement p = {
        {(a.left + a.right) / 2, (a.top + a.bottom) / 2},
        (WORD)MulDiv(r.left - a.left, 65535, max(1, dx)),
        (WORD)MulDiv(r.top - a.top, 65535, max(1, dy)), edge
    };
    RegSetKeyValueW(HKEY_CURRENT_USER, settings, L"Placement", REG_BINARY, &p, sizeof p);
}

static BOOL loadPlacement(Placement *p, RECT *area) {
    DWORD size = sizeof *p;
    BOOL saved = RegGetValueW(HKEY_CURRENT_USER, settings, L"Placement", RRF_RT_REG_BINARY,
                              NULL, p, &size) == ERROR_SUCCESS && size == sizeof *p &&
                 p->side >= FLOATING && p->side <= ABE_BOTTOM;
    POINT screen = saved ? p->screen : (POINT){0, 0};
    *area = workArea(MonitorFromPoint(screen, MONITOR_DEFAULTTOPRIMARY));
    return saved;
}

static void restorePosition(HWND w, RECT area, const Placement *p) {
    int dpi = GetDpiForWindow(w);
    int x = area.right - MulDiv(120, dpi, 96), y = area.bottom - MulDiv(60, dpi, 96);
    edge = p ? p->side : FLOATING;
    folded = edge != FLOATING && !reporting;
    if (p) {
        x = area.left + MulDiv(p->x, area.right - area.left - MulDiv(100, dpi, 96), 65535);
        y = area.top + MulDiv(p->y, area.bottom - area.top - MulDiv(40, dpi, 96), 65535);
    }
    position(w, area, x, y, dpi, FALSE);
}

// Compare client pixels with the whole monitor, excluding ordinary maximized frames.
static BOOL coversScreen(HWND h, RECT screen) {
    WINDOWINFO info;
    info.cbSize = sizeof info;
    if (!h || h == GetDesktopWindow() || !GetWindowInfo(h, &info)) return FALSE;
    DWORD style = info.dwStyle;
    if (!(style & WS_VISIBLE) || (style & WS_MINIMIZE) ||
        ((style & WS_MAXIMIZE) && (style & (WS_CAPTION | WS_THICKFRAME)))) return FALSE;
    RECT r = info.rcClient;
    return r.left <= screen.left && r.top <= screen.top &&
           r.right >= screen.right && r.bottom >= screen.bottom &&
           ownerPid(h) != ownerPid(GetShellWindow());
}

static BOOL fullscreen(HWND w) {
    HMONITOR monitor = MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info;
    info.cbSize = sizeof info;
    if (!GetMonitorInfoW(monitor, &info)) return FALSE;
    HWND front = GetForegroundWindow();
    RECT s = info.rcMonitor;
    if (coversScreen(front, s)) return TRUE;
    if (MonitorFromWindow(front, MONITOR_DEFAULTTONULL) == monitor) return FALSE;

    // A full-screen video can keep playing here while another monitor has focus.
    POINT pt = {(s.left + s.right) / 2, (s.top + s.bottom) / 2};
    RECT widget;
    if (GetWindowRect(w, &widget) && PtInRect(&widget, pt)) pt.x = (s.left + pt.x) / 2;
    return coversScreen(GetAncestor(WindowFromPoint(pt), GA_ROOT), s);
}

static void syncVisibility(HWND w) {
    if (!menuOpen && GetCapture() != w && fullscreen(w)) {
        if (IsWindowVisible(w)) ShowWindow(w, SW_HIDE);
        return;
    }
    if (!reporting) refresh(w);
    if (!IsWindowVisible(w)) {
        folded = edge != FLOATING && !reporting;
        refit(w, FALSE);
        ShowWindow(w, SW_SHOWNOACTIVATE);
    }
}

static void updateGrip(HWND w, BOOL left) {
    if (edge == FLOATING || menuOpen || reporting || GetCapture() == w || !IsWindowVisible(w)) return;
    RECT r;
    POINT cursor;
    if (!GetWindowRect(w, &r) || !GetCursorPos(&cursor)) return;
    BOOL hide = left || !PtInRect(&r, cursor);
    if (folded != hide) {
        folded = hide;
        refit(w, FALSE);
    }
    if (!folded) {
        TRACKMOUSEEVENT track = {sizeof track, TME_LEAVE, w, 0};
        TrackMouseEvent(&track);
    }
}

static LRESULT CALLBACK windowProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    static POINT start, offset;
    static BOOL dragged;
    switch (msg) {
    case WM_PAINT: paint(w); return 0;
    case WM_TIMER:
        if (wp == VERIFY) {
            KillTimer(w, VERIFY);
            if (scanHeap) finishClick(w);
        } else if (wp == RESTORE) {
            KillTimer(w, RESTORE);
            refresh(w);
            updateGrip(w, FALSE);
        } else if (wp == REFRESH) syncVisibility(w);
        else if (wp == DRAG && GetCapture() == w) {
            // A non-activating window can miss mouse messages outside its bounds.
            if (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000)
                SendMessageW(w, WM_MOUSEMOVE, MK_LBUTTON, 0);
            else ReleaseCapture();
        }
        return 0;
    case WM_LBUTTONDOWN: {
        if (folded) { updateGrip(w, FALSE); return 0; }
        start = (POINT){GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        int dpi = GetDpiForWindow(w);
        offset = (POINT){MulDiv(start.x, 96, dpi), MulDiv(start.y, 96, dpi)};
        ClientToScreen(w, &start);
        dragged = FALSE;
        SetCapture(w);
        if (GetCapture() == w) SetTimer(w, DRAG, 32, NULL);
        return 0;
    }
    case WM_MOUSELEAVE: updateGrip(w, TRUE); return 0;
    case WM_MOUSEMOVE:
    case WM_LBUTTONUP: {
        if (GetCapture() != w) {
            if (folded && msg == WM_MOUSEMOVE) updateGrip(w, FALSE);
            return 0;
        }
        POINT pt;
        if (!GetCursorPos(&pt)) { ReleaseCapture(); return 0; }
        if (labs(pt.x - start.x) >= GetSystemMetrics(SM_CXDRAG) ||
            labs(pt.y - start.y) >= GetSystemMetrics(SM_CYDRAG)) dragged = TRUE;
        if (dragged) {
            edge = FLOATING;
            int dpi = GetDpiForWindow(w);
            RECT area = workArea(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST));
            position(w, area, pt.x - MulDiv(offset.x, dpi, 96),
                     pt.y - MulDiv(offset.y, dpi, 96), dpi, FALSE);
        }
        if (msg == WM_LBUTTONUP || !(wp & MK_LBUTTON)) {
            RECT r;
            BOOL click = msg == WM_LBUTTONUP && !dragged && GetWindowRect(w, &r) && PtInRect(&r, pt);
            ReleaseCapture();
            if (click) onClick(w);
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        KillTimer(w, DRAG);
        if (dragged) {
            refit(w, TRUE);
            savePlacement(w);
        }
        dragged = FALSE;
        updateGrip(w, FALSE);
        return 0;
    case WM_RBUTTONUP:
        menuOpen = TRUE;
        menu(w);
        menuOpen = FALSE;
        if (IsWindow(w)) updateGrip(w, FALSE);
        return 0;
    case WM_DPICHANGED: {
        RECT *r = (RECT *)lp;
        cachedMonitor = NULL;
        position(w, workArea(MonitorFromRect(r, MONITOR_DEFAULTTONEAREST)),
                 r->left, r->top, LOWORD(wp), FALSE);
        return 0;
    }
    case WM_DISPLAYCHANGE: {
        // A game can temporarily change resolution. Never persist that adjustment.
        cachedMonitor = NULL;
        if (GetCapture() != w) {
            Placement p;
            RECT area;
            BOOL saved = loadPlacement(&p, &area);
            restorePosition(w, area, saved ? &p : NULL);
            syncVisibility(w);
        }
        return 0;
    }
    case WM_SETTINGCHANGE:
        cachedMonitor = NULL;
        refit(w, FALSE);
        updateGrip(w, FALSE);
        return 0;
    case WM_DESTROY: endScan(); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

void WINAPI entry(void) {
    HANDLE instance = CreateMutexExW(NULL, L"Local\\BackMemBoost", 0, SYNCHRONIZE);
    if (!instance || GetLastError() == ERROR_ALREADY_EXISTS) ExitProcess(0);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    static WNDCLASSW wc;
    wc.lpfnWndProc = windowProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_HAND);
    wc.lpszClassName = name;
    wc.style = CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW;
    if (!RegisterClassW(&wc)) ExitProcess(1);
    Placement p;
    RECT area;
    BOOL saved = loadPlacement(&p, &area);
    // Create on the destination monitor so the first frame uses its DPI.
    HWND w = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
        name, name, WS_POPUP, area.left, area.top, 1, 1, NULL, NULL, wc.hInstance, NULL);
    if (!w || !SetTimer(w, REFRESH, 2000, NULL)) ExitProcess(1);
    DWORD corners = DWMWCP_ROUND, border = RGB(64, 77, 92);
    DwmSetWindowAttribute(w, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof corners);
    DwmSetWindowAttribute(w, DWMWA_BORDER_COLOR, &border, sizeof border);
    restorePosition(w, area, saved ? &p : NULL);
    syncVisibility(w);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) DispatchMessageW(&msg);
    CloseHandle(instance);
    ExitProcess(0);
}
