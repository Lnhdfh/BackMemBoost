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
enum { REFRESH = 1, RESTORE, STARTUP, QUIT, DRAG };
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

// Only keep the window list and executable paths during a user-requested scan.
typedef struct App {
    struct App *next;
    DWORD pid;
    BOOL visible;
    HWND main;
    FILETIME born;
    WCHAR path[MAX_PATH];
} App;
static App *apps;
static DWORD foreground;
static FILETIME scanStart;
static LUID user;

static App *findApp(DWORD pid) {
    for (App *a = apps; a; a = a->next)
        if (a->pid == pid) return a;
    return NULL;
}

static BOOL inBackground(HWND w) {
    if (IsIconic(w)) return TRUE;
    if (IsWindowVisible(w)) return FALSE;
    const DWORD frame = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    return (GetWindowLongW(w, GWL_STYLE) & (frame | WS_CHILD)) == frame;
}

static BOOL created(HANDLE p, FILETIME *time) {
    FILETIME exitTime, kernel, cpu;
    return GetProcessTimes(p, time, &exitTime, &kernel, &cpu);
}

static BOOL allowed(HANDLE p, DWORD pid) {
    BOOL critical;
    LUID id;
    return pid != foreground && pid != GetCurrentProcessId() && pid != ownerPid(GetShellWindow()) &&
           IsProcessCritical(p, &critical) && !critical && logonId(p, &id) &&
           id.LowPart == user.LowPart && id.HighPart == user.HighPart;
}

static BOOL sameImage(const WCHAR *a, const WCHAR *b) {
    return CompareStringOrdinal(a, -1, b, -1, TRUE) == CSTR_EQUAL;
}

static BOOL CALLBACK collect(HWND w, LPARAM unused) {
    (void)unused;
    DWORD pid = ownerPid(w);
    BOOL visible = pid == foreground || (IsWindowVisible(w) && !IsIconic(w));
    if (!pid || (!visible && (!inBackground(w) || GetWindow(w, GW_OWNER) ||
                              (GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)))) return TRUE;
    App *a = findApp(pid);
    if (!a) {
        a = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *a);
        if (!a) return FALSE;
        a->next = apps;
        apps = a;
        a->pid = pid;
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (p) {
            DWORD size = ARRAYSIZE(a->path);
            if (!QueryFullProcessImageNameW(p, 0, a->path, &size)) a->path[0] = 0;
            if (!visible && a->path[0] && allowed(p, pid) && created(p, &a->born)) a->main = w;
            CloseHandle(p);
        }
    }
    if (visible) a->visible = TRUE;
    return TRUE;
}

// PROCESS_MEMORY_COUNTERS_EX2 layout, also usable with older Win32 headers.
typedef struct {
    PROCESS_MEMORY_COUNTERS_EX base;
    SIZE_T privateWS;
    ULONG64 sharedCommit;
} MemoryCounters;

static BOOL trim(DWORD pid, const App *root) {
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return FALSE;
    MemoryCounters m;
    m.privateWS = 0;
    FILETIME born, check;
    BOOL ok = created(p, &born) && CompareFileTime(&born, &scanStart) <= 0 &&
              GetProcessMemoryInfo(p, (PROCESS_MEMORY_COUNTERS *)&m, sizeof m) &&
              m.privateWS >= 8u * 1024 * 1024;
    if (ok && pid == root->pid) {
        ok = CompareFileTime(&born, &root->born) == 0;
    } else if (ok) {
        WCHAR path[MAX_PATH];
        DWORD size = ARRAYSIZE(path);
        ok = CompareFileTime(&born, &root->born) >= 0 && allowed(p, pid) &&
             QueryFullProcessImageNameW(p, 0, path, &size) && sameImage(root->path, path);
    }
    CloseHandle(p);
    if (!ok) return FALSE;

    // Ask for quota rights only after the private working set passes the threshold.
    p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_QUOTA, FALSE, pid);
    if (!p) return FALSE;
    ok = created(p, &check) && CompareFileTime(&born, &check) == 0 &&
         ownerPid(root->main) == root->pid && inBackground(root->main) &&
         ownerPid(GetForegroundWindow()) == foreground && EmptyWorkingSet(p);
    CloseHandle(p);
    return ok;
}

static int clean(void) {
    GetSystemTimePreciseAsFileTime(&scanStart);
    foreground = ownerPid(GetForegroundWindow());
    if (!foreground || !logonId(GetCurrentProcess(), &user)) return -1;
    int done = -1;
    if (!EnumWindows(collect, 0)) goto finish;
    App *active = findApp(foreground);
    if (!active || !active->path[0]) goto finish;
    done = 0;
    BOOL candidates = FALSE;
    for (App *a = apps; a; a = a->next) {
        if (!a->main) continue;
        // Protect the entire executable, including helpers with their own hidden windows.
        for (App *v = apps; v; v = v->next)
            if (v->visible && (v == a || sameImage(a->path, v->path))) {
                a->main = NULL;
                break;
            }
        if (!a->main) continue;
        candidates = TRUE;
        done += trim(a->pid, a);
    }
    // A small or untrimmable parent can still have a large background helper.
    if (candidates) {
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W item;
            item.dwSize = sizeof item;
            if (Process32FirstW(snapshot, &item)) do {
                App *root = findApp(item.th32ParentProcessID);
                if (root && root->main && !findApp(item.th32ProcessID))
                    done += trim(item.th32ProcessID, root);
            } while (Process32NextW(snapshot, &item));
            CloseHandle(snapshot);
        }
    }
finish:
    while (apps) {
        App *next = apps->next;
        HeapFree(GetProcessHeap(), 0, apps);
        apps = next;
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

static void onClick(HWND w) {
    if (reporting) return;
    reporting = TRUE;
    MEMORYSTATUSEX before, after;
    before.dwLength = after.dwLength = sizeof before;
    accent = WHITE;
    int done;
    if (!GlobalMemoryStatusEx(&before)) lstrcpyW(label, L"读取失败");
    else if ((done = clean()) < 0) lstrcpyW(label, L"检查失败");
    else if (!done) lstrcpyW(label, L"无可清理项");
    else if (!GlobalMemoryStatusEx(&after)) lstrcpyW(label, L"读取失败");
    else formatDelta(&before, &after);
    InvalidateRect(w, NULL, FALSE);
    if (!SetTimer(w, RESTORE, 3000, NULL)) refresh(w);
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
        if (wp == RESTORE) {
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
    case WM_DESTROY: PostQuitMessage(0); return 0;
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
