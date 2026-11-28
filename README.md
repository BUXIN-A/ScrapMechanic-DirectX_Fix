<div align="center">

# Scrap Mechanic DirectX Feature Level Fix

[![Release](https://img.shields.io/github/v/release/BUXIN-A/ScrapMechanic-DirectX_Fix?label=release)](https://github.com/BUXIN-A/ScrapMechanic-DirectX_Fix/releases)
[![Platform](https://img.shields.io/badge/platform-Windows%20x64-0078D6)](https://github.com/BUXIN-A/ScrapMechanic-DirectX_Fix/releases)
[![Version](https://img.shields.io/badge/dll-v1.2-brightgreen)](CHANGELOG.md)
[![Game](https://img.shields.io/badge/game-Scrap%20Mechanic%201.0.7a-orange)](https://store.steampowered.com/app/387990/)

**一个随游戏加载的代理 `d3d11.dll`：把 feature level 请求补成超集、失败时逐级降级重试，让 GTX 750 Ti / GTX 950M 这类老显卡不再被 `DirectX feature level 10.1 or higher is required` 挡在门外。**

</div>

<!-- 预览图占位：有截图或 GIF 时取消注释并替换路径
<p align="center"><img src="docs/preview.gif" width="720" alt="启动流程与日志示例"></p>
-->

## 目录

- [这是什么](#这是什么)
- [功能](#功能)
- [快速开始](#快速开始)
- [判读 dxhook.log](#判读-dxhooklog)
- [常见问题](#常见问题)
- [技术栈](#技术栈)
- [更新日志](#更新日志)
- [参与贡献](#参与贡献)
- [许可与免责](#许可与免责)

## 这是什么

> 游戏从自身目录加载 `d3d11.dll`，代理借此拦截 `D3D11CreateDevice` / `D3D11CreateDeviceAndSwapChain`：
> 把调用方请求的 feature level 数组合并成包含 `{11_0, 10_1, 10_0, ...}` 的超集，
> 失败时按"调用方参数 → 最佳适配器 → 降级交换链 → 默认硬件 → WARP"逐级重试，其余 49 个导出原样转发给系统实现。

不改游戏文件、不注入进程、不修改任何游戏逻辑，删除一个 DLL 即可完全还原。

## 功能

| 功能 | 说明 |
|---|---|
| Feature level 强制升级 | 无论游戏请求 `{10_0, 9_3}` 还是别的组合，都会补齐 `11_0 / 10_1 / 10_0`，让 D3D11 返回更高的实际级别 |
| 适配器回退 | 默认适配器不可用时，枚举所有系统适配器并挑出能达到最高 feature level 的那个重试 |
| 交换链参数降级 | 针对 `0x887A0004 (DXGI_ERROR_UNSUPPORTED)`：采样降为 `1/0`、`FLIP_*` 退回 Blt、强制窗口化、去 `ALLOW_MODE_SWITCH` |
| WARP 兜底 | 硬件路径全部失败时退到软件渲染，至少让游戏能起来（帧率会很低） |
| 转发层冲突防护 | 全路径加载 `System32\dxgi.dll`；检测游戏目录残留的 `dxgi.dll` / `d3d10core.dll` / `d3d9.dll` / `d3d12.dll`，并丢弃来路不明的适配器对象 |
| 可交付的诊断日志 | `dxhook.log` 记录加载标记、适配器清单、原始/合并的级别、交换链参数、每步 `HRESULT` 与结论行 |
| 完整导出面 | 与系统 `d3d11.dll` 的 51 个命名导出逐一对应（49 个转发 + 2 个 Hook） |
| 零运行库依赖 | 静态 CRT，产物只依赖 `KERNEL32.dll`，老机器不需要装 VC++ 运行库 |

## 快速开始

### 方式一：用预编译 DLL（推荐）

1. 打开 [Releases](https://github.com/BUXIN-A/ScrapMechanic-DirectX_Fix/releases/latest) 下载 `d3d11.dll`。
2. 关闭游戏，把它复制到游戏的 `Release` 目录（与 `ScrapMechanic.exe` 同级）：

```text
...\steamapps\common\Scrap Mechanic\Release\d3d11.dll
```

3. 通过 Steam 正常启动游戏。

**预期结果**：不再弹出 DX 报错，直接进入主菜单；`Release` 目录下生成 `dxhook.log`，
其中能看到成功结论：

```text
===== proxy d3d11.dll v1.2 loaded: pid=1234 =====
  [caller-params] adapter=000001C7FD1353C0 driver=0 -> hr=0x00000000(S_OK) level=11_0
  RESULT: ok via caller-params, level=11_0
```

> 该目录原本没有 `d3d11.dll`，无需备份任何游戏文件。若目录里已有 DXVK 之类的
> `dxgi.dll` / `d3d10core.dll` / `d3d9.dll`，请先删除，不要与本代理混用。

### 方式二：自行编译

环境：Visual Studio 2022 / 2026（含 C++ 桌面开发组件）+ CMake 3.20+。

```powershell
cmake -S . -B build -G "Visual Studio 18 2026" -A x64   # VS 2022 用 "Visual Studio 17 2022"
cmake --build build --config Release
```

产物在 `bin/`：`d3d11.dll`（部署用）、`dxhook_test.exe`（自检）。

```powershell
.\bin\dxhook_test.exe                                    # 期望最后一行 ALL PASS，退出码 0
powershell -ExecutionPolicy Bypass -File scripts\verify_exports.ps1   # 期望 51/51 无缺失
dumpbin /dependents bin\d3d11.dll                        # 期望只列出 KERNEL32.dll
```

`dxhook_test.exe` 的输出分两段，先给环境报告再给用例结论：

```text
== environment ==
loaded d3d11.dll: E:\...\bin\d3d11.dll
loaded dxgi.dll : C:\WINDOWS\SYSTEM32\dxgi.dll
adapters     :
  [0] NVIDIA GeForce GTX 750 Ti | vendor=0x10DE device=0x1380 vram=1999MB maxLevel=11_0
== checks ==
reference: real d3d11.dll levels={10_0,9_3} -> hr=0x00000000 featureLevel=10_0
proxy:     D3D11CreateDevice(levels={10_0,9_3}) -> hr=0x00000000 featureLevel=11_0
[PASS] level forced to >= 10_1
ALL PASS
```

## 判读 dxhook.log

排查问题时只需要这一个文件（可选再加游戏自身的 `Logs\game-*.log`）。

| 日志特征 | 含义 | 下一步 |
|---|---|---|
| 没有 `===== proxy d3d11.dll ... loaded` | 代理没被游戏加载 | 检查是否放对 `Release` 目录、是否 x64、是否被 Steam 校验删除 |
| `RESULT: ok via caller-params` | 一切正常，走的是原参数 | 无需处理 |
| `RESULT: ok via best-adapter / degraded-desc` | 默认适配器或交换链参数不兼容，已被代理救回 | 可正常游戏，建议把日志反馈 |
| `RESULT: ok via WARP(software)` | 硬件路径全部失败，已退到软件渲染 | 按"常见问题 → 双显卡笔记本"处理 |
| `RESULT: FAILED on every path` | 五级回退全部失败 | 整份日志反馈，日志里已有每级错误码与参数 |
| `WARNING: local copy shadows system DLL` | 游戏目录残留转发层（DXVK 等） | 删除该 `dxgi.dll` / `d3d10core.dll` 后重试 |
| `WARNING: caller adapter is not a system DXGI object` | 适配器来自被劫持的 `dxgi.dll` | 同上一行，代理已自动改用系统适配器 |

## 常见问题

<details>
<summary><b>装好后仍然报 0x887A0004 / Feature level unsupported？</b></summary>

按 [判读 dxhook.log](#判读-dxhooklog) 的表逐行对照。三种典型情况：

1. **完全没有加载标记** → 代理没生效，按"代理没被加载"排查。
2. **有 `RESULT: ok via ...`** → 设备已经创建成功，问题在游戏侧其他模块，需同时提供游戏 `Logs\game-*.log`。
3. **有 `RESULT: ok via WARP(software)`** → 独显没被使用或驱动异常，先处理双显卡/驱动问题。
</details>

<details>
<summary><b>代理没有被加载（没有 dxhook.log）？</b></summary>

1. 文件必须在 `Release` 目录，与 `ScrapMechanic.exe` 同级；
2. 文件名必须是全小写 `d3d11.dll`；
3. 必须是 x64（游戏是 64 位）；
4. 每次 Steam"验证文件完整性"都会删掉它，需要重新复制；
5. 运行 `dumpbin /dependents d3d11.dll`，正常只应看到 `KERNEL32.dll`；
6. 若以上都正常，说明该显卡最高只支持 DirectX 10.0，工具无能为力。
</details>

<details>
<summary><b>双显卡笔记本（Optimus）该怎么设置？</b></summary>

GTX 950M 这类独显可能存在"游戏跑在核显上"或"驱动异常"的情况：

1. Windows 设置 → 系统 → 显示 → 图形设置 → 添加 `ScrapMechanic.exe` → 选择**高性能**；
2. 用 NVIDIA 官方驱动执行**清洁安装**（老卡可用 472.12 这类最后支持版本）；
3. 重新启动游戏后看新生成的 `dxhook.log` 里 `[caller-params]` 与 `[best-adapter]` 两行。
</details>

<details>
<summary><b>这会封号吗？会改游戏文件吗？</b></summary>

不会。代理 DLL 只拦截图形 API 的创建调用并转发，不读写游戏数据、不修改游戏文件、
不涉及网络通信。删除 `d3d11.dll` 即完全还原。
</details>

<details>
<summary><b>Steam 验证文件后 DLL 消失？</b></summary>

属正常现象，Steam 会移除非官方文件，重新复制即可。
</details>

## 技术栈

| 项目 | 说明 |
|---|---|
| 语言 | C++17 |
| 构建 | CMake 3.20+，MSVC（`/utf-8`、`/MT` 静态 CRT）或 MinGW |
| 依赖 | 运行时仅 `KERNEL32.dll`；链接期使用 Windows SDK 的 `d3d11.h` / `dxgi.h` |
| 平台 | Windows 10 / 11，x64 |
| 产物 | `d3d11.dll`（代理，51 个命名导出）、`dxhook_test.exe`（自检） |

<details>
<summary>文件结构</summary>

```text
ScrapMechanic/
├─ src/
│  ├─ d3d11_proxy.cpp     # 代理实现：Hook、回退链、诊断日志
│  └─ d3d11.def           # 51 个导出定义
├─ test/
│  └─ dxhook_test.cpp     # 自检 + 环境报告
├─ scripts/
│  └─ verify_exports.ps1  # 导出清单与系统 d3d11.dll 比对
├─ bin/                   # 构建产物（d3d11.dll / dxhook_test.exe）
├─ CMakeLists.txt
├─ README.md
├─ USAGE_GUIDE.md         # 面向玩家的使用与排查指南
├─ PRINCIPLE.md           # 技术原理（Hook、回退阶梯、外部适配器防护）
└─ CHANGELOG.md
```
</details>

## 更新日志

见 [CHANGELOG.md](CHANGELOG.md)。当前版本 **v1.2** 的重点是诊断可交付化与五级回退，
详细内容与历史版本见该文件。

## 参与贡献

1. Fork 本仓库并从 `main` 拉出分支：`git checkout -b fix/your-topic`
2. 修改后在本地跑通三项检查：
   ```powershell
   cmake --build build --config Release
   .\bin\dxhook_test.exe
   powershell -ExecutionPolicy Bypass -File scripts\verify_exports.ps1
   ```
3. 提交（建议 `fix:` / `feat:` / `docs:` 前缀）并发起 PR，说明复现环境与日志片段。
4. 若是新机型的兼容问题，请附上 `dxhook.log` 与游戏 `Logs\game-*.log`。

更多面向玩家的说明见 [USAGE_GUIDE.md](USAGE_GUIDE.md)，实现细节见 [PRINCIPLE.md](PRINCIPLE.md)。

## 许可与免责

本仓库未附带开源许可文件，默认保留所有权利；如需二次分发或用于其他游戏，请先提 Issue 沟通。

本项目仅用于修复图形 API 检测与调用参数问题，不包含任何游戏资源，
与 Axolot Games 无关；使用前请确认符合游戏的最终用户许可协议。
