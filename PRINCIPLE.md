# 废品机械师 DX Feature Level 修复 — 技术原理

本文档详细说明代理 DLL 修复 "DirectX feature level 10.1 or higher is required" 错误的技术原理。

---

## 问题背景

### 现象

Scrap Mechanic（AppID 387990）更新后，启动时可能报错：

```
DirectX feature level 10.1 or higher is required
```

### 根本原因

游戏在创建 D3D11 设备时，对返回的 `D3D_FEATURE_LEVEL` 进行了严格检查：

```cpp
// 游戏代码（推测）
D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3 };
D3D11CreateDevice(..., levels, 2, ..., &returnedLevel, ...);

if (returnedLevel < D3D_FEATURE_LEVEL_10_1) {
    // 报错退出
}
```

问题在于：
1. **GTX 750 Ti 硬件支持 11_0**，完全满足要求
2. 但游戏请求的级别数组 `{10_0, 9_3}` 不包含 `10_1` 或 `11_0`
3. D3D11 运行时返回数组中**最高且硬件支持**的级别（即 `10_0`）
4. 游戏检查返回值 `< 10_1`，报错退出

这是一个**软件层面的检测逻辑问题**，而非硬件不支持。

---

## 解决方案：代理 DLL + API Hook

### 核心思路

在游戏调用 `D3D11CreateDevice` 时，**拦截并修改请求的 feature level 数组**，确保包含 `{11_0, 10_1, 10_0, ...}`，从而让 D3D11 运行时返回 `11_0`（如果硬件支持）。

### 技术手段

1. **DLL 搜索顺序劫持**：利用 Windows 加载器的 DLL 搜索规则
2. **导出函数转发**：将非目标函数转发到系统真实实现
3. **API Hook**：对 `D3D11CreateDevice` 和 `D3D11CreateDeviceAndSwapChain` 进行拦截

---

## 技术实现

### 1. DLL 搜索顺序劫持

Windows 加载器按以下顺序搜索 DLL：

```
1. 应用程序目录（游戏 Release 目录）
2. 系统目录（System32）
3. Windows 目录
4. 当前工作目录
5. PATH 环境变量
```

**关键点**：游戏目录优先于 System32。

操作：
- 将我们的 `d3d11.dll` 放入游戏 `Release` 目录
- 游戏启动时，会加载我们的代理而非系统真实 `d3d11.dll`

### 2. 加载真实 DLL

代理在 `DllMain` 或首次调用时，**使用完整路径**加载系统真实 `d3d11.dll`：

```cpp
wchar_t sysDir[MAX_PATH];
GetSystemDirectoryW(sysDir, MAX_PATH);
wchar_t realPath[MAX_PATH];
swprintf_s(realPath, MAX_PATH, L"%s\\d3d11.dll", sysDir);
HMODULE real = LoadLibraryExW(realPath, nullptr, 0);
```

**为什么用完整路径？**
- 如果用裸文件名 `LoadLibrary(L"d3d11.dll")`，加载器会按基名搜索，找到**已加载的我们自身**，导致递归调用栈溢出。
- 同理，`dxgi.dll` 也按完整路径加载 `System32\dxgi.dll`（v1.2 起），
  否则游戏目录里 DXVK 的 `dxgi.dll` 会顶掉系统实现，我们就会枚举到 DXVK 的适配器，
  再把这种外部对象喂给系统 `d3d11` —— 典型结果是 `DXGI_ERROR_UNSUPPORTED` 或直接崩溃。
- 由于改用 `LoadLibrary + GetProcAddress` 取 `CreateDXGIFactory1`，v1.2 的产物**不再有 `dxgi.dll` 导入**，
  `dumpbin /dependents d3d11.dll` 只剩 `KERNEL32.dll`。

### 3. 导出函数转发

System32 的 `d3d11.dll` 有 51 个命名导出（通过 `dumpbin /exports` 可查）：

```
D3D11CreateDevice
D3D11CreateDeviceAndSwapChain
D3D11CoreCreateDevice
D3DKMTCreateDevice
CreateDirect3D11DeviceFromDXGIDevice
...（共 51 个）
```

我们只需要 Hook 前两个，其余 49 个通过转发桩调用真实实现：

```cpp
// x64 统一调用约定：前 4 参数在寄存器，其余入栈
// 通用转发桩（10 参数位覆盖所有实际情况）
extern "C" void *D3D11CoreCreateDevice(void *a1, void *a2, ..., void *a10)
{
    static FARPROC real = GetProcAddress(g_realD3D11, "D3D11CoreCreateDevice");
    return ((void *(*)(void *, ...))real)(a1, a2, ..., a10);
}
```

### 4. Hook 实现

#### 4.1 Feature Level 数组合并

```cpp
static void MergeFeatureLevels(const D3D_FEATURE_LEVEL *req, UINT reqCount,
                               D3D_FEATURE_LEVEL *out, UINT *outCount)
{
    static const D3D_FEATURE_LEVEL ladder[] = {
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
        D3D_FEATURE_LEVEL_9_3,
        D3D_FEATURE_LEVEL_9_2,
        D3D_FEATURE_LEVEL_9_1
    };
    
    // 合并去重，降序排列
    // 结果保证包含 11_0/10_1/10_0
}
```

#### 4.2 D3D11CreateDevice Hook

```cpp
HRESULT WINAPI D3D11CreateDevice(...)
{
    // 1. 合并 feature level 数组
    MergeFeatureLevels(pFeatureLevels, FeatureLevels, merged, &mergedCount);
    
    // 2. 调用真实函数
    HRESULT hr = g_realCreateDevice(..., merged, mergedCount, ...);
    
    // 3. 如果返回级别 < 10_1，枚举最佳适配器重试
    if (FAILED(hr) || *pFeatureLevel < D3D_FEATURE_LEVEL_10_1) {
        IDXGIAdapter *best = FindBestAdapter(merged, mergedCount);
        if (best) {
            hr = g_realCreateDevice(best, D3D_DRIVER_TYPE_UNKNOWN, ...);
            best->Release();
        }
    }
    
    // 4. 仍失败则回退 WARP（Win10+ WARP 支持 11_0）
    if (FAILED(hr)) {
        hr = g_realCreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, ...);
    }
    
    return hr;
}
```

#### 4.3 适配器枚举重试

当默认适配器返回级别过低时，枚举所有 DXGI 适配器，选择能返回最高级别的适配器：

```cpp
IDXGIAdapter *FindBestAdapter(const D3D_FEATURE_LEVEL *levels, UINT count)
{
    IDXGIFactory1 *factory;
    CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&factory);
    
    IDXGIAdapter *best = nullptr;
    D3D_FEATURE_LEVEL bestLevel = D3D_FEATURE_LEVEL_9_1;
    
    for (UINT i = 0; ; i++) {
        IDXGIAdapter1 *adapter;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND)
            break;
        
        // 探测此适配器能达到的 feature level
        D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, ..., &level, ...);
        
        if (level > bestLevel) {
            best = adapter;
            bestLevel = level;
        }
    }
    
    return best; // 已 AddRef
}
```

#### 4.4 交换链参数降级（v1.2）

`D3D11CreateDeviceAndSwapChain` 返回 `0x887A0004` 并不一定是 feature level 的问题，
也可能是交换链描述本身不受支持。v1.2 会保留原描述再构造一份"降级描述"：

```cpp
if (d->SampleDesc.Count != 1 || d->SampleDesc.Quality != 0) { /* 采样降为 1/0 */ }
if ((UINT)d->SwapEffect >= 3) { d->SwapEffect = DXGI_SWAP_EFFECT_DISCARD; } // FLIP -> Blt
if (d->BufferCount < 1) { d->BufferCount = 1; }
if (!d->Windowed) { d->Windowed = TRUE; }                 // 先建窗口化，避免独占全屏模式不支持
if (d->BufferDesc.Format == DXGI_FORMAT_UNKNOWN) { /* B8G8R8A8_UNORM */ }
d->Flags &= ~DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
```

#### 4.5 回退阶梯（v1.2）

`D3D11CreateDeviceAndSwapChain` 的尝试顺序（每一步都写日志，成功即返回）：

| 顺序 | tag | 适配器 | 交换链描述 |
|---|---|---|---|
| 1 | `caller-params` | 调用方传入 | 调用方原始 |
| 2 | `best-adapter` | 系统枚举最佳 | 调用方原始 |
| 3 | `best-adapter+degraded-desc` | 系统枚举最佳 | 降级后 |
| 4 | `default-hardware+degraded-desc` | 默认硬件 | 降级后 |
| 5 | `warp` | WARP（软件） | 降级后 |

`D3D11CreateDevice` 同理，只是没有交换链描述：`caller-params` → `best-adapter`
→ `default-hardware` → `warp`。

#### 4.6 外部适配器防护（v1.2）

调用方传进来的 `IDXGIAdapter*` 可能来自被劫持的 `dxgi.dll`。在把它转发给系统 `d3d11` 之前：

1. 用 SEH 包住 `GetDesc`，对象非法时不会崩溃；
2. 比对返回的 `AdapterLuid` 是否出现在系统适配器列表中。

任一检查失败即判定为"外部对象"，丢弃它并改用系统枚举的适配器，同时在日志里打 `WARNING`。

---

## 为什么不修改游戏本身

1. **合法性**：修改游戏可执行文件可能违反 EULA
2. **稳定性**：游戏更新后需要重新逆向和修改
3. **通用性**：代理 DLL 方案可复用于其他类似问题

---

## 风险与限制

### 技术风险

1. **兼容性**：仅适用于 x64 Windows（游戏为 64 位）
2. **版本依赖**：如果游戏改用不同 API 创建设备（如 D3D12），方案失效
3. **安全软件误报**：某些杀毒软件可能将 DLL 注入行为标记为可疑

### 已修复的问题

开发过程中遇到两个关键问题：

#### 问题 1：编译错误（中文注释）

**现象**：MSVC 按 GBK 解析 UTF-8 源码，中文注释破坏语法。

**解决**：加 `/utf-8` 编译选项：
```cmake
target_compile_options(d3d11 PRIVATE /utf-8)
```

#### 问题 2：栈溢出（递归调用）

**现象**：`LoadLibrary(L"d3d11.dll")` 用裸文件名，加载器按基名找到已加载的代理自身，导致无限递归。

**解决**：使用 System32 完整路径：
```cpp
GetSystemDirectoryW(sysDir, MAX_PATH);
swprintf_s(realPath, L"%s\\d3d11.dll", sysDir);
LoadLibraryExW(realPath, nullptr, 0);
```

#### 问题 3：0x887A0004 仍然失败（v1.2）

**现象**：用户反馈装上代理后仍然报
`D3D11CreateDeviceAndSwapChain failed. Error code: 0x887a0004`。

**排查结论**：v1.1 只改了 feature level 数组，日志也只记合并后的数组，
所以既无法判断代理是否被加载，也无法判断失败发生在适配器、交换链描述还是 feature level 上。

**解决**：
1. `DllMain` 写加载标记，区分"没加载"与"加载了但失败"；
2. 日志补全原始级别请求、适配器清单/调用方适配器描述、交换链参数、每步 `HRESULT`；
3. 增加交换链参数降级重试与 WARP 兜底；
4. 解除 `dxgi.dll` 依赖并检测 DXVK 等转发层残留，
   对非系统 DXGI 适配器对象自动丢弃（混合栈会让系统 `d3d11` 直接返回 `DXGI_ERROR_UNSUPPORTED`）。

---

## 验证方法

### 1. 导出清单一致性

使用 `dumpbin /exports` 对比代理与 System32 的 `d3d11.dll`：

```powershell
scripts\verify_exports.ps1
```

预期：51/51 命名导出覆盖，无缺失。

### 2. 功能测试

运行测试工具 `dxhook_test.exe`：

```powershell
.\bin\dxhook_test.exe
```

输出先打印环境报告（生效的 `d3d11.dll` / `dxgi.dll` 路径、被劫持的同名文件、每个适配器的最高级别），
再执行用例：

- 以 `{10_0, 9_3}` 请求 → 返回 `11_0`（证明 Hook 升级生效）
- 以 `NULL` 级别请求 → 正常返回（证明默认行为保留）
- `D3D11CreateDeviceAndSwapChain` 同样生效
- 模拟游戏调用（自带适配器 + `D3D_DRIVER_TYPE_UNKNOWN` + 含 `11_1` 的数组）成功

### 3. 实际游戏日志

游戏启动后，检查 `dxhook.log`：

```
[2026-11-28 17:23:29] ===== proxy d3d11.dll v1.2 loaded: pid=34136 =====
[2026-11-28 17:23:29]   loaded dxgi.dll    : C:\WINDOWS\SYSTEM32\dxgi.dll
[2026-11-28 17:23:29]   [0] 'NVIDIA GeForce ...' vendor=0x10DE device=0x1380 ...
[2026-11-28 17:23:31] D3D11CreateDeviceAndSwapChain(adapter=..., driver=0, flags=0x0, sdk=7)
[2026-11-28 17:23:31]   caller levels: [11_1,11_0,10_1,10_0,9_3,9_2,9_1]
[2026-11-28 17:23:31]   merged levels: [11_1,11_0,10_1,10_0,9_3,9_2,9_1]
[2026-11-28 17:23:31]   swapchain: fmt=87 size=320x200 count=1 usage=0x20 effect=0 sample=1/0 ...
[2026-11-28 17:23:31]   [caller-params] adapter=... driver=0 -> hr=0x00000000(S_OK) level=11_0
[2026-11-28 17:23:31]   RESULT: ok via caller-params, level=11_0
```

---

## 扩展应用

本方案可复用于其他因 feature level 检测过严而报错的游戏，步骤：

1. 用 `dumpbin /imports game.exe` 查看游戏从 `d3d11.dll` 导入的函数
2. 用 `dumpbin /exports C:\Windows\System32\d3d11.dll` 查看系统导出清单
3. 编写代理 DLL，Hook 相关函数（通常是 `D3D11CreateDevice*`）
4. 测试验证

---

## 参考资料

- [Microsoft Docs - D3D11CreateDevice function](https://docs.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-d3d11createdevice)
- [Microsoft Docs - Dynamic-Link Library Search Order](https://docs.microsoft.com/en-us/windows/win32/dlls/dynamic-link-library-search-order)
- [Microsoft Docs - DXGI Adapter Enumeration](https://docs.microsoft.com/en-us/windows/win32/direct3ddxgi/d3d10-graphics-programming-guide_dxgi)

---

## 总结

代理 DLL 方案通过**拦截和修改 D3D11 设备创建请求**，在不修改游戏本身的前提下，强制提升 feature level 到硬件实际支持的最高级别，成功绕过了 Scrap Mechanic 的过严检测逻辑。