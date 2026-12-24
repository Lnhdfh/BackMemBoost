// Windows x64 integration test. All real trims are confined to our own workers.
#define UNICODE
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0a00
#define PSAPI_VERSION 2
#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s (Win32 %lu)\n", __LINE__, #x, GetLastError()); \
    exit(2); \
} } while (0)

enum { ROOT, CHILD, GRAND, HELPER, TOOL, MAPPED, OUTSIDE, FRONT,
       SMALL, TRAY, RENDERER, BUSY, COUNT };
static const struct { int parent; const WCHAR *file; const char *role; } cases[] = {
    {-1,    L"app\\Demo.exe",   "small root"},
    {ROOT,  L"app\\Demo.exe",   "child"},
    {CHILD, L"app\\Demo.exe",   "grandchild"},
    {ROOT,  L"app\\Helper.exe", "helper"},
    {HELPER,L"app\\Tool.exe",   "second hop"},
    {-1,    L"Viewer.exe",     "mapped tray"},
    {ROOT,  L"Other.exe",       "outside"},
    {-1,    L"Focus.exe",       "foreground"},
    {ROOT,  L"app\\Demo.exe",   "small child"},
    {-1,    L"tray\\Idle.exe",  "idle tray"},
    {ROOT,  L"app\\bin\\Renderer.exe", "bin helper"},
    {-1,    L"tray\\Busy.exe",  "busy tray"}
};
typedef struct {
    WCHAR dir[MAX_PATH];
    HANDLE controller, ready, wake[COUNT], process[COUNT];
    DWORD pid[COUNT];
    HWND window[COUNT];
    double revisit[COUNT];
} Fixture;
static Fixture *fixture;
static int phase, hits[3][COUNT];
static BOOL changeWindows, appeared, newborn, switched, embedded, embedding;
static BOOL buttonTest;
static int selections;

// Simulate a later click without changing the system clock or sample interval.
static void fixtureTime(FILETIME *now) {
    GetSystemTimePreciseAsFileTime(now);
    if (newborn) return;
    ULARGE_INTEGER t;
    t.LowPart = now->dwLowDateTime;
    t.HighPart = now->dwHighDateTime;
    t.QuadPart += 60ull * 10000000;
    now->dwLowDateTime = t.LowPart;
    now->dwHighDateTime = t.HighPart;
}

// Keep the real process snapshot, but never open a process outside the fixture.
static int workerIndex(DWORD pid) {
    for (int i = 0; i < COUNT; i++) {
        HANDLE worker = fixture->process[i];
        if (pid == fixture->pid[i] && worker && GetProcessId(worker) == pid &&
            WaitForSingleObject(worker, 0) == WAIT_TIMEOUT)
            return i;
    }
    return -1;
}

static HANDLE fixtureOpen(DWORD access, BOOL inherit, DWORD pid) {
    if (workerIndex(pid) >= 0) return OpenProcess(access, inherit, pid);
    SetLastError(ERROR_ACCESS_DENIED);
    return NULL;
}

// No desktop interaction. Only the synthetic foreground and visibility change.
static BOOL fixtureWindows(WNDENUMPROC callback, LPARAM arg) {
    if (changeWindows && arg) appeared = TRUE;
    for (int i = 0; i < COUNT; i++)
        if (fixture->window[i] && !callback(fixture->window[i], arg)) return FALSE;
    return TRUE;
}

// Expose an existing process inside the foreground window, not as a top-level window.
static BOOL fixtureChildren(HWND w, WNDENUMPROC callback, LPARAM arg) {
    if (!embedded || w != fixture->window[FRONT]) return FALSE;
    embedding = TRUE;
    BOOL ok = callback(fixture->window[MAPPED], arg);
    embedding = FALSE;
    return ok;
}

static BOOL fixtureTrim(HANDLE p) {
    int i = workerIndex(GetProcessId(p));
    CHECK(i >= 0 && !changeWindows);
    if (buttonTest) {
        selections++;
        return TRUE;
    }
    if (newborn) {
        CHECK(i == CHILD || i == GRAND || i == HELPER || i == MAPPED);
        return TRUE;
    }
    hits[phase][i]++;
    // Count selections in the protection checks without disturbing the benchmark.
    return phase < 2 || EmptyWorkingSet(p);
}

#undef EmptyWorkingSet
#define EmptyWorkingSet fixtureTrim
#define OpenProcess fixtureOpen
#define GetSystemTimePreciseAsFileTime fixtureTime
#define EnumWindows fixtureWindows
#define EnumChildWindows fixtureChildren
#define GetForegroundWindow() (fixture->window[phase == 0 || switched ? HELPER : FRONT])
#define IsWindowVisible(w) (embedding || (w) == fixture->window[FRONT] || \
    ((phase < 2 || appeared) && (w) == fixture->window[HELPER]) || \
    (phase < 2 && ((w) == fixture->window[MAPPED] || (w) == fixture->window[TRAY] || \
                   (w) == fixture->window[BUSY])))
#include "../BackMemBoost.c"
#undef OpenProcess
#undef GetSystemTimePreciseAsFileTime

static int beginScan(void) {
#ifdef PREVIOUS
    return 0;
#else
    int pending = prepare();
    if (pending > 0) Sleep(SAMPLE_MS);
    return pending;
#endif
}

static int dryScan(void) {
    if (beginScan() < 0) return -1;
#ifdef PREVIOUS
    return clean();
#else
    int done = trimCandidates();
    endScan();
    return done;
#endif
}

#ifndef PREVIOUS
// Exercise the actual timer messages without showing a window or trimming twice.
static void checkButton(void) {
    HWND w = CreateWindowW(L"STATIC", NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    CHECK(w);
    buttonTest = TRUE;
    onClick(w);
    HANDLE heap = scanHeap;
    CHECK(heap && reporting && !selections);
    onClick(w);
    CHECK(scanHeap == heap && !selections);
    MSG msg;
    CHECK(GetMessageW(&msg, w, WM_TIMER, WM_TIMER) > 0 && msg.wParam == VERIFY);
    windowProc(w, msg.message, msg.wParam, msg.lParam);
    CHECK(reporting && !scanHeap && selections == 9);
    ULONGLONG start = GetTickCount64();
    onClick(w);
    CHECK(!scanHeap && selections == 9);
    CHECK(GetMessageW(&msg, w, WM_TIMER, WM_TIMER) > 0 && msg.wParam == RESTORE);
    windowProc(w, msg.message, msg.wParam, msg.lParam);
    CHECK(!reporting && GetTickCount64() - start >= 2950);
    CHECK(DestroyWindow(w));
    buttonTest = FALSE;
    puts("Click, deferred sampling, duplicate suppression and 3s reset passed.");
}

static void checkPolicy(void) {
    const WCHAR windows[] = L"C:\\Windows";
    CHECK(inputMethod(L"C:\\Windows\\System32\\InputMethod\\CHS\\ChsIME.exe", windows, 10));
    CHECK(inputMethod(L"C:\\Windows\\SystemApps\\CBS\\TextInputHost.exe", windows, 10));
    CHECK(!inputMethod(L"C:\\Windows\\System32\\RuntimeBroker.exe", windows, 10));
    CHECK(!inputMethod(L"C:\\App\\App.exe", windows, 10));
    App host = {.eligible = TRUE, .plan = NORMAL_TRIM, .path = L"C:\\App\\Host.exe"};
    App helper = {.eligible = TRUE, .plan = NORMAL_TRIM, .parent = &host,
                  .path = L"C:\\App\\Helper.exe"};
    App runtime = {.eligible = TRUE, .web = TRUE, .plan = NORMAL_TRIM, .parent = &host,
                   .path = L"C:\\Microsoft\\EdgeWebView\\Application\\1\\msedgewebview2.exe"};
    CHECK(selectHost(&runtime) == &runtime && runtime.plan == IDLE_ONLY);
    CHECK(selectHost(&host) == &host && host.plan == IDLE_ONLY);
    host.main = (HWND)1;
    host.plan = NORMAL_TRIM;
    CHECK(selectHost(&host) == &host && host.plan == NORMAL_TRIM);
    CHECK(selectHost(&helper) == &host && helper.plan == NORMAL_TRIM);
    helper.path = L"C:\\App\\bin\\Helper.exe";
    CHECK(selectHost(&helper) == &helper && helper.plan == IDLE_ONLY);
    host.blocked = TRUE;
    CHECK(!selectHost(&helper) && !selectHost(&runtime));

    CHECK(prepare() == 1);
    switched = TRUE;
    CHECK(trimCandidates() == -1);
    endScan();
    CHECK(!scanHeap && !apps);
    switched = FALSE;
    CHECK(prepare() == 1);
    embedded = TRUE;
    CHECK(trimCandidates() == -1);
    endScan();
    CHECK(prepare() == 1);
    App *viewer = findApp(fixture->pid[MAPPED]);
    CHECK(viewer && viewer->visible && !viewer->anchor);
    endScan();
    embedded = FALSE;
    CHECK(prepare() == 1);
    App *idle = findApp(fixture->pid[TRAY]);
    CHECK(idle && idle->anchor == idle && idle->sampled);
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, idle->pid);
    CHECK(p);
    ULONG64 cycles = idle->cycles, transfers = idle->transfers;
    Sleep(SAMPLE_MS);
    CHECK(quiet(p, idle));
    ULONG64 sampledAt = idle->sampledAt;
    idle->cycles = cycles - ((1ull << 32) >> (IDLE_CPU_SHIFT + 1));
    idle->sampledAt = sampledAt - (1ull << 32);
    CHECK(quiet(p, idle));
    idle->sampledAt = sampledAt;
    idle->cycles = cycles;
    idle->transfers = transfers - IDLE_TRANSFERS - 1;
    CHECK(!quiet(p, idle));
    idle->transfers = transfers;
    idle->cycles = cycles - ((__rdtsc() - idle->sampledAt) >> (IDLE_CPU_SHIFT - 2));
    CHECK(!quiet(p, idle));
    CloseHandle(p);
    endScan();
}
#endif

static void launch(int parent, HANDLE mapping) {
    for (int i = 0; i < COUNT; i++) {
        if (cases[i].parent != parent) continue;
        WCHAR path[MAX_PATH], args[64];
        wsprintfW(path, L"%s\\%s", fixture->dir, cases[i].file);
        wsprintfW(args, L"worker %d %lu", i, (DWORD)(ULONG_PTR)mapping);
        STARTUPINFOW si = {.cb = sizeof si};
        PROCESS_INFORMATION pi;
        CHECK(CreateProcessW(path, args, NULL, NULL, TRUE, CREATE_NO_WINDOW,
                             NULL, NULL, &si, &pi));
        CHECK(DuplicateHandle(GetCurrentProcess(), pi.hProcess, fixture->controller,
            &fixture->process[i], SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
            FALSE, 0));
        fixture->pid[i] = pi.dwProcessId;
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

static int worker(int i, HANDLE mapping) {
    BOOL tray = i == TRAY || i == BUSY;
    if (i == ROOT || i == HELPER || i == FRONT || i == MAPPED || i == OUTSIDE || tray) {
        DWORD style = i == ROOT ? WS_OVERLAPPEDWINDOW : WS_POPUP;
        if (i == MAPPED) style |= WS_THICKFRAME | WS_MINIMIZEBOX;
        if (i == OUTSIDE) style |= WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        fixture->window[i] = CreateWindowExW(tray ? WS_EX_TOOLWINDOW : 0, L"STATIC", L"fixture",
            style, 0, 0, i == OUTSIDE ? 0 : 200, i == OUTSIDE ? 0 : 100,
            NULL, NULL, GetModuleHandleW(NULL), NULL);
        CHECK(fixture->window[i]);
    }
    const WCHAR *file = i == MAPPED ? L"viewer.bin" : i == TRAY ? L"tray.bin" :
                        i == RENDERER ? L"renderer.bin" : NULL;
    unsigned mib = i == ROOT ? 0 : i == SMALL ? 3 : i == MAPPED ? 72 : file ? 36 : 24;
    unsigned size = mib << 20;
    volatile BYTE *data = NULL;
    if (file) {
        WCHAR path[MAX_PATH];
        wsprintfW(path, L"%s\\%s", fixture->dir, file);
        HANDLE f = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_NEW,
                               FILE_FLAG_DELETE_ON_CLOSE, NULL);
        CHECK(f != INVALID_HANDLE_VALUE);
        HANDLE pages = CreateFileMappingW(f, NULL, PAGE_READWRITE, 0, size, NULL);
        CHECK(pages);
        data = MapViewOfFile(pages, FILE_MAP_READ, 0, 0, size);
        CHECK(data);
        CloseHandle(pages);
        CloseHandle(f);
        for (unsigned k = 0; k < size; k += 4096) CHECK(data[k] == 0);
    } else if (size) {
        data = VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        CHECK(data);
        for (unsigned k = 0; k < size; k += 4096) data[k] = (BYTE)(k >> 12);
    }
    launch(i, mapping);
    CHECK(ReleaseSemaphore(fixture->ready, 1, NULL));
    if (i == BUSY) {
        // Same window style as the idle tray, but regularly active during sampling.
        ULONGLONG deadline = GetTickCount64() + 30000;
        DWORD status;
        while ((status = WaitForSingleObject(fixture->wake[i], 2)) == WAIT_TIMEOUT) {
            CHECK(GetTickCount64() < deadline);
            // Stay well above the idle allowance on fast machines.
            LARGE_INTEGER rate, from, now;
            QueryPerformanceFrequency(&rate);
            QueryPerformanceCounter(&from);
            do {
                for (unsigned k = 0; k < size; k += 4096) (void)data[k];
                QueryPerformanceCounter(&now);
            } while ((now.QuadPart - from.QuadPart) * 1000 < rate.QuadPart);
        }
        CHECK(status == WAIT_OBJECT_0);
    } else CHECK(WaitForSingleObject(fixture->wake[i], 30000) == WAIT_OBJECT_0);
    LARGE_INTEGER hz, a, b;
    QueryPerformanceFrequency(&hz);
    QueryPerformanceCounter(&a);
    for (unsigned k = 0; k < size; k += 4096)
        CHECK(data[k] == (file ? 0 : (BYTE)(k >> 12)));
    QueryPerformanceCounter(&b);
    fixture->revisit[i] = 1000.0 * (b.QuadPart - a.QuadPart) / hz.QuadPart;
    return 0;
}

static double workingMiB(int i, BOOL privateOnly) {
    struct { PROCESS_MEMORY_COUNTERS_EX base; SIZE_T resident; ULONG64 shared; } m = {0};
    CHECK(GetProcessMemoryInfo(fixture->process[i], (PROCESS_MEMORY_COUNTERS *)&m, sizeof m));
    return (privateOnly ? m.resident : m.base.WorkingSetSize) / 1048576.0;
}

int main(int argc, char **argv) {
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
    CHECK(argc == 1 || argc == 3);
    HANDLE mapping = argc == 1 ? CreateFileMappingW(INVALID_HANDLE_VALUE, &inherit,
        PAGE_READWRITE, 0, sizeof(Fixture), NULL) : (HANDLE)(ULONG_PTR)strtoul(argv[2], NULL, 10);
    CHECK(mapping);
    fixture = MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(Fixture));
    CHECK(fixture);
    if (argc == 3) {
        int i = atoi(argv[1]);
        CHECK(i >= 0 && i < COUNT);
        return worker(i, mapping);
    }

    WCHAR temp[MAX_PATH], app[MAX_PATH], bin[MAX_PATH], tray[MAX_PATH], exe[MAX_PATH], path[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, temp);
    CHECK(n && n < MAX_PATH - 64);
    n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    CHECK(n && n < MAX_PATH);
    wsprintfW(fixture->dir, L"%sBackMemBoost-test-%lu", temp, GetCurrentProcessId());
    wsprintfW(app, L"%s\\app", fixture->dir);
    wsprintfW(bin, L"%s\\bin", app);
    wsprintfW(tray, L"%s\\tray", fixture->dir);
    CHECK(CreateDirectoryW(fixture->dir, NULL) && CreateDirectoryW(app, NULL));
    CHECK(CreateDirectoryW(bin, NULL) && CreateDirectoryW(tray, NULL));
    fixture->controller = OpenProcess(PROCESS_DUP_HANDLE, TRUE, GetCurrentProcessId());
    fixture->ready = CreateSemaphoreW(&inherit, 0, COUNT, NULL);
    CHECK(fixture->controller && fixture->ready);
    for (int i = 0; i < COUNT; i++) {
        fixture->wake[i] = CreateEventW(&inherit, FALSE, FALSE, NULL);
        CHECK(fixture->wake[i]);
        if (i == CHILD || i == GRAND || i == SMALL) continue;
        wsprintfW(path, L"%s\\%s", fixture->dir, cases[i].file);
        CHECK(CopyFileW(exe, path, TRUE));
    }
    launch(-1, mapping);
    for (int i = 0; i < COUNT; i++)
        CHECK(WaitForSingleObject(fixture->ready, 15000) == WAIT_OBJECT_0);

    int active = dryScan();
    phase = 1;
    int visible = dryScan();
    phase = 2;
    newborn = TRUE;
    CHECK(dryScan() == 4);
    newborn = FALSE;
    changeWindows = TRUE;
    CHECK(dryScan() == -1 && appeared);
    changeWindows = appeared = FALSE;
#ifdef PREVIOUS
    const int expanded = 0;
#else
    checkPolicy();
    checkButton();
    const int expanded = 1;
#endif
    double before[COUNT], after[COUNT], total = 0, targets = 0;
    CHECK(beginScan() == expanded);
    for (int i = 0; i < COUNT; i++) before[i] = workingMiB(i, TRUE);
    double mapped = workingMiB(MAPPED, FALSE);
    double idleTray = workingMiB(TRAY, FALSE), renderer = workingMiB(RENDERER, FALSE);
    MEMORYSTATUSEX a = {.dwLength = sizeof a}, b = {.dwLength = sizeof b};
    CHECK(GlobalMemoryStatusEx(&a));
#ifdef PREVIOUS
    int done = clean();
#else
    int done = trimCandidates();
#endif
    CHECK(GlobalMemoryStatusEx(&b));
#ifndef PREVIOUS
    endScan();
#endif
    for (int i = 0; i < COUNT; i++) after[i] = workingMiB(i, TRUE);
    double mappedAfter = workingMiB(MAPPED, FALSE);
    double trayAfter = workingMiB(TRAY, FALSE), rendererAfter = workingMiB(RENDERER, FALSE);
    printf("Viewer total working set: %.2f -> %.2f MiB\n", mapped, mappedAfter);
    printf("Idle tray total working set: %.2f -> %.2f MiB\n", idleTray, trayAfter);
    printf("Bin helper total working set: %.2f -> %.2f MiB\n", renderer, rendererAfter);
    printf("System available delta immediately: %+.2f MiB\n",
           ((LONGLONG)b.ullAvailPhys - (LONGLONG)a.ullAvailPhys) / 1048576.0);
    Sleep(300);
    CHECK(GlobalMemoryStatusEx(&b));
    printf("System available delta after 300 ms: %+.2f MiB\n",
           ((LONGLONG)b.ullAvailPhys - (LONGLONG)a.ullAvailPhys) / 1048576.0);
    printf("Selected with helper foreground / visible / hidden: %d / %d / %d\n", active, visible, done);
    int failed = active != 0 || visible != 0 || done != 4 + 5 * expanded || mapped - mappedAfter < 36;
    if (expanded && (idleTray - trayAfter < 18 || renderer - rendererAfter < 18)) failed = 1;
    puts("role         selections  private MiB before -> after    page revisit");
    for (int i = 0; i < COUNT; i++) {
        CHECK(SetEvent(fixture->wake[i]));
        CHECK(WaitForSingleObject(fixture->process[i], 10000) == WAIT_OBJECT_0);
        DWORD status;
        CHECK(GetExitCodeProcess(fixture->process[i], &status) && status == 0);
        BOOL target = i == CHILD || i == GRAND || i == HELPER || i == MAPPED ||
                      (expanded && (i == TOOL || i == OUTSIDE || i == SMALL || i == TRAY || i == RENDERER));
        BOOL file = i == MAPPED || i == TRAY || i == RENDERER;
        BOOL ok = !hits[0][i] && !hits[1][i] && hits[2][i] == target &&
                  (!target || file || before[i] - after[i] >= (i == SMALL ? 1.5 : 12));
        failed |= !ok;
        total += before[i] - after[i];
        if (target) targets += before[i] - after[i];
        printf("%-12s   %d/%d/%d        %6.2f -> %6.2f          %6.2f ms  %s\n",
            cases[i].role, hits[0][i], hits[1][i], hits[2][i],
            before[i], after[i], fixture->revisit[i], ok ? "ok" : "FAIL");
        CloseHandle(fixture->process[i]);
    }
    for (int i = 0; i < COUNT; i++) {
        if (i == CHILD || i == GRAND || i == SMALL) continue;
        wsprintfW(path, L"%s\\%s", fixture->dir, cases[i].file);
        CHECK(DeleteFileW(path));
    }
    CHECK(RemoveDirectoryW(bin) && RemoveDirectoryW(tray));
    CHECK(RemoveDirectoryW(app) && RemoveDirectoryW(fixture->dir));
    printf("Fixture private working set reduction: %.2f MiB\n", total);
    printf("Target private working set reduction: %.2f MiB\n", targets);
    return failed;
}
