<h1 align="center">BackMemBoost</h1>

<p align="center">
  <strong>English</strong> · <a href="README.zh-CN.md">简体中文</a>
</p>

<p align="center">
  A <strong>99.5 KiB</strong> floating RAM meter for Windows 11 with one-click working set trimming.<br>
  <strong>About 1 MiB of private RAM at idle</strong> · <strong>No admin rights</strong> · <strong>Zero third-party runtime dependencies</strong>
</p>

<p align="center">
  <img src="docs/preview.svg" width="456" alt="Example displays showing 42% RAM usage, a 256 MiB decrease, and the collapsed edge grip">
</p>

<p align="center">
  <a href="https://github.com/Lnhdfh/BackMemBoost/releases/latest/download/BackMemBoost.exe"><strong>Download for Windows x64</strong></a>
  · <a href="https://github.com/Lnhdfh/BackMemBoost/releases/latest/download/SHA256SUMS.txt">SHA-256</a>
  · <a href="https://github.com/Lnhdfh/BackMemBoost/releases">Release notes</a>
  · <a href="LICENSE">MIT license</a>
</p>

BackMemBoost shows how much physical memory your PC is using. **Only a left-click triggers a trim.** The widget then shows the change in system-wide RAM use for three seconds. You can tuck it against any screen edge, and it disappears during full-screen games and videos.

## Quick start

1. Download `BackMemBoost.exe` and put it in a folder you plan to keep.
2. Double-click it as a standard user. On first launch, the meter appears near the bottom-right corner of your primary display.
3. Drag it into place. Minimize the apps you want to include, then click the meter. One click checks **all eligible background apps**.

**Upgrading to [v1.1.1](https://github.com/Lnhdfh/BackMemBoost/releases/tag/v1.1.1)?** Right-click the widget, choose **退出** (Exit), replace the EXE in the same folder and run it again. Your saved position and sign-in setting carry over.

**Requirements** — Windows 11 x64. Trimming uses a [private working set counter](https://learn.microsoft.com/windows/win32/api/psapi/ns-psapi-process_memory_counters_ex2) available in Windows 11 22H2 with the September 2023 cumulative update or later. BackMemBoost skips a process if it cannot read its memory counters.

The release is a single unsigned executable. To check your download, run the following command in PowerShell and compare the hash with the entry in [SHA256SUMS.txt](https://github.com/Lnhdfh/BackMemBoost/releases/latest/download/SHA256SUMS.txt) for the same release.

```powershell
Get-FileHash .\BackMemBoost.exe -Algorithm SHA256
```

## Using the widget

The menu and status messages are in Simplified Chinese.

| Action | What happens |
| --- | --- |
| Left-click | Trim eligible background processes once. Further clicks are ignored during the check and for three seconds after it finishes. |
| Drag | Move the widget across displays. It stays clear of the taskbar and remembers its position. |
| Drop near an edge | The widget docks and collapses to a thin grip when the pointer leaves. Hover to expand. Drag away to undock. |
| Right-click → **开机自启** | Toggle launch at sign-in for the current user. Off by default. |
| Right-click → **退出** | Exit the application. |

The meter normally refreshes every two seconds and redraws only when the reading changes. The same timer checks for full-screen windows on the widget's display. Even the edge grip hides during full-screen playback. The widget returns to its previous position and docking state when you leave full screen.

At 100% scaling, dropping the widget within 8 pixels of a work area edge leaves an 8-pixel grip. Both distances scale with the display. The widget stays expanded while you hover, use the menu or read a result. It remembers where it was docked across restarts, including launch at sign-in.

### Reading the result

| Example | Meaning |
| --- | --- |
| `−256.0 MiB` | The system was using 256 MiB less RAM after the trim. |
| `+32.0 MiB` | The system was using 32 MiB more RAM after the trim. |
| `0 KiB` | No net change was measured. |
| `检查中…` | Checking activity before including additional processes. |
| `无可清理项` | No process was successfully trimmed. |
| `检查失败` / `读取失败` | The process check or memory reading failed. |

BackMemBoost samples [physical memory](https://learn.microsoft.com/windows/win32/api/sysinfoapi/nf-sysinfoapi-globalmemorystatusex) before and after each trim. Used RAM equals total RAM minus available RAM. Other programs can change the result while the trim runs.

## What gets trimmed

BackMemBoost asks Windows to [trim the working set](https://learn.microsoft.com/windows/win32/api/psapi/nf-psapi-emptyworkingset) of eligible processes. Apps keep running. They may briefly slow down when they next need those pages, and memory use can rise again.

| Selection rule | Private working set | Total working set |
| --- | ---: | ---: |
| Minimized apps, recognized tray windows and helpers in the same folder | ≥ 8 MiB | ≥ 64 MiB |
| Additional candidates that pass an idle check | ≥ 2 MiB | ≥ 24 MiB |

Each process must meet **either** size threshold in its row. A small parent can have a large child that qualifies. The total includes shared pages, so the widget measures the actual system-wide change.

The extra check covers every other background process without a visible window, including smaller processes, windowless helpers, suspended UWP apps, WebView2 processes and background components that ship with Windows. For these candidates, BackMemBoost requires a process age of at least 30 seconds and normal or lower priority. It checks [CPU cycles](https://learn.microsoft.com/windows/win32/api/realtimeapiset/nf-realtimeapiset-queryprocesscycletime) and [read and write counts](https://learn.microsoft.com/windows/win32/api/winbase/nf-winbase-getprocessiocounters) twice, about 180 ms apart. A candidate that uses more than about 0.4% of one core or makes more than four transfers is skipped. This brief sample can miss intermittent work. All candidates share one interval, triggered only by a click.

Each scan checks creation times and sign-in identity. Foreground and visible, unminimized windows protect related processes across directories, other instances of the same executable and processes embedded in those windows. A foreground switch stops the scan. BackMemBoost skips itself, the desktop shell, Windows input methods, critical processes and targets it cannot verify. It requests permission to trim only after the checks and never clears system-wide caches.

## Footprint and privacy

The [C application](BackMemBoost.c) calls only Windows system libraries. The executable includes an [icon](docs/BackMemBoost.ico) in eight sizes for Windows display scaling. There is no installer, service, driver, network access or telemetry.

| v1.1.1 on Windows Server 2022 x64 | Measured size |
| --- | ---: |
| Portable executable | 99.5 KiB (101,888 bytes) |
| Idle private working set | 148–156 KiB |
| Total working set including shared pages | 404–424 KiB |

These measurements come from one machine with the widget expanded and idle, after it had trimmed its own working set. Usage rises while you interact with it. Memory use varies with Windows, display settings and activity. The temporary process list is discarded after each click. The widget also trims its own working set after startup and when a result clears.

<details>
<summary>Local settings and removal</summary>

The widget saves its relative position and docked edge in a 16-byte `Placement` value under `HKEY_CURRENT_USER\Software\BackMemBoost` when you finish dragging. If no display covers the saved monitor location, the widget returns to the primary display. If enabled, launch at sign-in adds a `BackMemBoost` entry under `HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run`.

To move or remove the app, turn off **开机自启** if checked, choose **退出**, then move or delete the EXE. Delete the `Placement` value if you also want to forget the saved position.

</details>

## Build from source

Extract [Zig 0.14.1 for Windows x64](https://ziglang.org/download/0.14.1/zig-x86_64-windows-0.14.1.zip) and add the directory containing `zig.exe` to `PATH`. Exit the widget if it is running from the build directory. From the repository root, run the following command in PowerShell.

```powershell
.\build.cmd
```

The script writes `BackMemBoost.exe` in the repository root and intermediate files in `.build\`. It downloads nothing. Zig is only needed to build the executable.

### Test process selection

After building, run the [integration test](tests/trim.c) on Windows from the same directory. It creates its own workers, simulates foreground changes and limits all real trims to those workers. It reports the system-wide change, the workers' memory use and the time to read their pages again.

```powershell
zig cc -target x86_64-windows-gnu -std=c11 -Oz -Wall -Wextra -Werror tests/trim.c -luser32 -lgdi32 -ladvapi32 -ldwmapi -lshell32 -o .build/trim.exe
.\.build\trim.exe
```

## License

[MIT](LICENSE) © 2026 Lnhdfh
