<h1 align="center">BackMemBoost</h1>

<p align="center">
  <a href="README.md">English</a> · <strong>简体中文</strong>
</p>

<p align="center">
  Windows 11 桌面内存浮窗，单文件仅 <strong>16.5 KiB</strong>，支持一键清理后台应用内存。<br>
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

**系统要求**为 Windows 11 x64。清理功能需要 Windows 11 22H2 安装 2023 年 9 月累积更新或更新版本，以读取[私有工作集](https://learn.microsoft.com/windows/win32/api/psapi/ns-psapi-process_memory_counters_ex2)。无法读取该数据时，程序会跳过对应进程。

发行版只有一个未签名的 EXE 文件。如需校验下载内容，在文件所在目录用 PowerShell 运行以下命令，将输出与同一版本的 [SHA256SUMS.txt](https://github.com/Lnhdfh/BackMemBoost/releases/latest/download/SHA256SUMS.txt) 对照。

```powershell
Get-FileHash .\BackMemBoost.exe -Algorithm SHA256
```

## 操作说明

| 操作 | 效果 |
| --- | --- |
| 左键单击 | 清理一次符合条件的后台进程。显示结果的 3 秒内，重复单击不会再次清理或延长显示时间。 |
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
| `无可清理项` | 没有进程成功收缩工作集。 |
| `检查失败` / `读取失败` | 无法完成进程检查或读取内存数据。 |

程序在清理前后分别读取[全机物理内存](https://learn.microsoft.com/windows/win32/api/sysinfoapi/nf-sysinfoapi-globalmemorystatusex)，用总量减去可用量得到已用量。浮窗显示清理后的已用量减去清理前的已用量。其他程序在这段时间内的活动也会影响结果。

## 清理范围

BackMemBoost 调用 Windows 的 [EmptyWorkingSet](https://learn.microsoft.com/windows/win32/api/psapi/nf-psapi-emptyworkingset) 请求收缩符合条件的进程工作集。应用继续运行，再次访问相关内存页时可能短暂变慢，内存占用也可能回升。

- **保护前台应用**。仅考虑当前登录会话中已最小化的桌面应用和部分收起到托盘的应用。同一路径的 EXE 只要有前台窗口或可见且未最小化的窗口，整组都会跳过。
- **每个进程独立判断**。私有工作集至少达到 8 MiB 才会尝试清理。主进程和使用同一 EXE 的直接子进程分别判断，小主进程不会阻止符合条件的大子进程参与清理。
- **按需申请权限**。跳过浮窗自身、桌面外壳、系统关键进程、扫描开始后才创建的进程，以及无法确认身份、权限或内存读数的目标。清理前再次核对进程身份和前台状态。程序不提权，也不清空系统缓存。

## 资源占用与隐私

整个程序只有一个 [C 源文件](BackMemBoost.c)，仅调用 Windows 系统库。免安装，无服务、驱动、联网代码或遥测。

| v1.0.0 在 Windows 11 x64 上的测试项 | 实测值 |
| --- | ---: |
| 单文件大小 | 16.5 KiB（16,896 字节） |
| 空闲私有工作集 | 908 KiB |
| 含共享页的总工作集 | 约 7.5 MiB |

以上数据来自一台测试电脑，测量时浮窗已贴边收起。实际占用会随系统环境、显示设置和使用状态变化。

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

## 许可证

[MIT](LICENSE) © 2026 Lnhdfh
