# 更新日志

本项目的所有重要变更都记录在此文件。

格式参考 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)，
版本号沿用仓库发布使用的 `vX.Y` 命名（GitHub Release 标签为递增数字）。

## [1.2] - 2026-11-28

本次针对反馈"装上代理后仍报 `D3D11CreateDeviceAndSwapChain failed. Error code: 0x887a0004`"做的诊断与硬化。

### 新增

- **加载标记**：`DllMain` 在 DLL 被进程加载时写入 `===== proxy d3d11.dll v1.2 loaded =====`，
  用于区分"代理没被加载"和"加载了但创建失败"。
- **环境诊断**：首次 API 调用时记录实际生效的 `d3d11.dll` / `dxgi.dll` 模块路径、
  全部系统 DXGI 适配器（名称、厂商 ID、设备 ID、显存、输出数量、LUID），
  以及游戏目录里残留的 `dxgi.dll` / `d3d10core.dll` / `d3d9.dll` / `d3d12.dll`。
- **调用参数全量记录**：调用方原始 feature level 请求与合并后的数组、交换链描述
  （格式、分辨率、`BufferCount`、`SwapEffect`、采样、窗口化、标志、窗口句柄）、
  调用方适配器描述，以及每一次尝试的 `HRESULT` 与结论行 `RESULT:`。
- **交换链参数降级重试**：采样降为 `1/0`、`FLIP_*` 退回 Blt 模型、`BufferCount` 兜底、
  强制窗口化、去掉 `ALLOW_MODE_SWITCH`、`DXGI_FORMAT_UNKNOWN` 兜底为 `B8G8R8A8_UNORM`。
- **外部适配器防护**：调用方传入的 `IDXGIAdapter*` 先用 SEH 包住 `GetDesc` 并比对
  `AdapterLuid` 是否属于系统适配器；判定为外部对象时丢弃并改用系统适配器。
- **自检工具环境报告**：`dxhook_test.exe` 新增 `== environment ==` 段，
  打印模块来源、劫持文件、每个适配器的最高可达 feature level，
  并新增"模拟游戏调用"（自带适配器 + `D3D_DRIVER_TYPE_UNKNOWN` + 含 `11_1` 的数组）用例。

### 变更

- 设备创建回退链由"调用方参数 → 最佳适配器 → WARP"扩展为
  "调用方参数 → 最佳适配器 → 最佳适配器+降级交换链 → 默认硬件+降级交换链 → WARP"。
- `dxhook.log` 内容改为纯 ASCII，避免在非中文系统上出现编码乱码。

### 修复

- 修复调用方 `DriverType` 已经是 WARP 时代理仍重复创建一次设备的问题。
- 修复失败路径上最终返回值不明确的问题，统一返回最后一次尝试的 `HRESULT`。

### 移除

- 移除代理对 `dxgi.dll` 的静态导入，改为全路径加载 `System32\dxgi.dll` 并用
  `GetProcAddress` 取 `CreateDXGIFactory1`；产物依赖只剩 `KERNEL32.dll`。

## [1.1] - 2026-09-30

### 新增

- 所有编译目标改为静态链接 CRT（`/MT`），产物不再依赖目标机的
  `VCRUNTIME140.dll` / `MSVCP140.dll` / `ucrtbase.dll`。
- CMake 增加 MinGW 支持：UTF-8 源码编码、`-static-libgcc -static-libstdc++`、去掉 `lib` 前缀。
- 自检工具增加系统原生 `d3d11.dll` 的特性级别对照组（`reference:` 行），
  可区分"代理失效"与"显卡最高只到 10_0、工具无能为力"。
- 文档补充 64 位架构要求、运行库依赖说明与常见错误排查步骤。

### 修复

- 修复部分用户安装后游戏反而报 `Unable to find a suitable graphics adapter` 的问题（运行库依赖导致 DLL 加载失败）。
- 修复 `_snprintf_s` 的缓冲区溢出隐患。
- 为原生函数指针的解析加上线程安全保护，消除首次并发调用的竞争。
- 修复调用方传 `NULL` 级别时代理会误释放已创建成功的设备并重复创建的问题。
- 修复适配器重试路径上设备 / 交换链对象未释放造成的资源泄漏。

## [1.0] - 2026-08-05

### 新增

- 首个版本：代理 `d3d11.dll`，Hook `D3D11CreateDevice` 与 `D3D11CreateDeviceAndSwapChain`，
  把 feature level 请求合并为 `{11_0, 10_1, 10_0, 9_3, 9_2, 9_1}` 超集。
- 返回级别低于 `10_1` 时枚举 DXGI 适配器重试，仍失败回退 WARP。
- 其余 49 个导出（`D3DKMT*`、`D3D11Core*` 等）转发到系统真实 `d3d11.dll`。
- 提供 `dxhook_test.exe` 自检工具与 `scripts\verify_exports.ps1` 导出清单校验。
