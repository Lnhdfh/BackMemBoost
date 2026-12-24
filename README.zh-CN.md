<h1 align="center">BackMemBoost</h1>

<p align="center">
  <a href="README.md">English</a> · <strong>简体中文</strong>
</p>

<p align="center">
  Windows 11 桌面内存浮窗，单文件仅 <strong>99.5 KiB</strong>，支持一键清理后台应用内存。<br>
  <strong>空闲时独占物理内存约 1 MiB</strong> · <strong>无需管理员权限</strong> · <strong>零第三方运行依赖</strong>
</p>

<p align="center">
  <img src="docs/preview.svg" width="456" alt="显示示例，内存使用率 42%、已用内存减少 256 MiB、贴边收起后的细条">
</p>

<p align="center">
  <a href="https://github.com/Lnhdfh/BackMemBoost/releases/latest/download/BackMemBoost.exe"><strong>下载 Windows x64 版</strong></a>
  · <a href="https://github.com/Lnhdfh/BackMemBoost/releases/latest/download/SHA256SUMS.txt">SHA-256 校验文件</a>
  · <a href="https://github.com/Lnhdfh/BackMemBoost/releases">版本记录</a>
  · <a href="LICENSE">MIT 许可证</a>
</p>

BackMemBoost 在桌面上显示全机物理内存使用率。**只有左键单击才会执行清理。** 清理后，浮窗会原位显示已用内存变化量，3 秒后恢复百分比。平时可以把浮窗收在屏幕边缘，游戏或视频全屏时它会自动隐藏。

## 快速开始

1. 下载 `BackMemBoost.exe`，放到准备长期使用的文件夹。
2. 以普通用户身份双击运行，首次启动时浮窗位于主屏右下角。
3. 按住左键拖动到合适的位置。先最小化希望清理的应用，再单击浮窗。每次单击都会检查**所有符合条件的后台应用**。

**升级到 [v1.1.1](https://github.com/Lnhdfh/BackMemBoost/releases/tag/v1.1.1)** 时，右键单击浮窗并选择**退出**，在原目录替换 EXE 后重新运行。已保存的位置和开机自启设置会保留。

**系统要求**为 Windows 11 x64。清理功能使用的[私有工作集计数器](https://learn.microsoft.com/windows/win32/api/psapi/ns-psapi-process_memory_counters_ex2)需要 Windows 11 22H2 安装 2023 年 9 月累积更新或更新版本。无法读取进程内存计数时，程序会跳过对应进程。

发行版只有一个未签名的 EXE 文件。如需校验下载内容，在文件所在目录用 PowerShell 运行以下命令，将输出与同一版本的 [SHA256SUMS.txt](https://github.com/Lnhdfh/BackMemBoost/releases/latest/download/SHA256SUMS.txt) 对照。

```powershell
Get-FileHash .\BackMemBoost.exe -Algorithm SHA256
```

## 操作说明

| 操作 | 效果 |
| --- | --- |
| 左键单击 | 清理一次符合条件的后台进程。检查期间及显示结果的 3 秒内，重复单击不会再次清理或延长显示时间。 |
| 按住左键拖动 | 在显示器之间移动，自动避开任务栏。松手时记住位置，拖动不会清理。 |
| 拖到边缘松手 | 吸附到最近的一条边，鼠标移开后收成细条。悬停展开，拖离边缘可取消自动隐藏。 |
| 右键 → **开机自启** | 切换当前用户登录时自动启动，默认关闭。 |
| 右键 → **退出** | 关闭浮窗并结束进程。 |

正常显示时每 2 秒采样一次，数值不变时不重绘。全屏检测共用同一个计时器。浮窗所在屏幕进入全屏时，连同贴边细条一起隐藏，退出全屏后恢复原位置和贴边状态。普通最大化窗口或仅在另一块屏幕上全屏不会触发隐藏。

在 100% 缩放下，距离工作区边缘 8 像素以内松手就会吸附，收起后保留 8 像素宽或高的细条。尺寸随屏幕缩放调整。鼠标悬停、打开菜单和显示清理结果时会暂时展开，手动启动或开机自启时仍会恢复先前的贴边状态。

### 看懂清理结果

| 显示示例 | 含义 |
| --- | --- |
| 绿色 `−256.0 MiB` | 全机已用内存减少了 256 MiB。 |
| 黄色 `+32.0 MiB` | 全机已用内存增加了 32 MiB。 |
| 白色 `0 KiB` | 已用内存没有净变化。 |
| `检查中…` | 正在检查额外候选进程是否空闲。 |
| `无可清理项` | 没有进程成功收缩工作集。 |
| `检查失败` / `读取失败` | 无法完成进程检查或读取内存数据。 |

程序在清理前后分别读取[全机物理内存](https://learn.microsoft.com/windows/win32/api/sysinfoapi/nf-sysinfoapi-globalmemorystatusex)，用总量减去可用量得到已用量。浮窗显示清理后的已用量减去清理前的已用量。其他程序在这段时间内的活动也会影响结果。

## 清理范围

BackMemBoost 调用 Windows 的 [EmptyWorkingSet](https://learn.microsoft.com/windows/win32/api/psapi/nf-psapi-emptyworkingset) 请求收缩符合条件的进程工作集。应用继续运行，再次访问相关内存页时可能短暂变慢，内存占用也可能回升。

| 筛选范围 | 私有工作集 | 总工作集 |
| --- | ---: | ---: |
| 已最小化的应用、可识别的托盘主窗口及其同目录助手 | ≥ 8 MiB | ≥ 64 MiB |
| 通过额外空闲检查的进程 | ≥ 2 MiB | ≥ 24 MiB |

每个进程独立判断，达到所在行的**任一门槛**即可。主进程占用小也不会阻止符合条件的子进程参与清理。总工作集含共享内存页，浮窗始终显示全机实际变化。

额外检查覆盖其余没有可见窗口的后台进程，包括小型进程、无窗口助手、已挂起的 UWP 应用、WebView2 进程和 Windows 自带的后台组件。新增对象须已运行至少 30 秒，优先级不高于普通。程序间隔约 180 毫秒读取两次 [CPU 周期](https://learn.microsoft.com/windows/win32/api/realtimeapiset/nf-realtimeapiset-queryprocesscycletime)和[读写次数](https://learn.microsoft.com/windows/win32/api/winbase/nf-winbase-getprocessiocounters)，仅允许约 0.4% 的单核 CPU 时间和最多 4 次读写，超出即跳过该进程。短时采样可能漏掉间歇性任务。所有候选共用一次观察期，仅在单击后执行。

每次扫描都核对进程创建时间和登录会话。前台窗口及可见且未最小化的窗口会保护跨目录的关联进程、同一路径的其他 EXE 实例和嵌入窗口内的其他进程。前台进程变化时停止清理。程序跳过浮窗自身、桌面外壳、Windows 输入法、系统关键进程和无法核实的目标，通过检查后才申请收缩工作集所需的权限。程序不提权，也不清空系统缓存。

## 资源占用与隐私

[程序代码](BackMemBoost.c)仅调用 Windows 系统库。EXE 内置八种尺寸的[应用图标](docs/BackMemBoost.ico)，适配 Windows 不同显示缩放比例。免安装，无服务、驱动、联网代码或遥测。

| v1.1.1 在 Windows Server 2022 x64 上的测试项 | 实测值 |
| --- | ---: |
| 单文件大小 | 99.5 KiB（101,888 字节） |
| 空闲私有工作集 | 148–156 KiB |
| 含共享页的总工作集 | 404–424 KiB |

以上数据来自一台测试电脑，测量时浮窗处于展开空闲状态，且已收缩自身工作集，操作浮窗时占用会上升。实际占用会随系统环境、显示设置和使用状态变化。每次清理结束后都会释放临时进程列表。启动后和清理结果消失时，浮窗也会收缩自身工作集。

<details>
<summary>本地设置与卸载</summary>

拖动结束时，程序在 `HKEY_CURRENT_USER\Software\BackMemBoost` 下写入 16 字节的 `Placement` 值，保存相对位置及吸附边。原屏幕所在位置已无显示器时，浮窗会回到主屏。开启自启后，程序在 `HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run` 下添加 `BackMemBoost` 值。

移动或删除程序前，先取消勾选**开机自启**，再选择**退出**，即可移动或删除 EXE。如需清除位置记忆，可删除上述 `Placement` 值。

</details>

## 从源码构建

解压 [Zig 0.14.1 Windows x64 版](https://ziglang.org/download/0.14.1/zig-x86_64-windows-0.14.1.zip)，将 `zig.exe` 所在目录加入 `PATH`。如果浮窗正从构建目录运行，请先退出，然后在仓库根目录用 PowerShell 运行以下命令。

```powershell
.\build.cmd
```

脚本在仓库根目录生成 `BackMemBoost.exe`，中间文件保存在 `.build\`。构建脚本不下载依赖，运行成品无需 Zig。

### 验证清理策略

构建后可在同一目录运行[集成测试](tests/trim.c)。测试自行创建进程、模拟前台窗口变化，仅对测试进程执行真实清理，分别输出全机可用内存变化、测试进程工作集变化和重新读取内存页的耗时。

```powershell
zig cc -target x86_64-windows-gnu -std=c11 -Oz -Wall -Wextra -Werror tests/trim.c -luser32 -lgdi32 -ladvapi32 -ldwmapi -lshell32 -o .build/trim.exe
.\.build\trim.exe
```

## 许可证

[MIT](LICENSE) © 2026 Lnhdfh
