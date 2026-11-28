# 废品机械师 DX Feature Level 修复指南

> 修复游戏启动报错："DirectX feature level 10.1 or higher is required"
> 以及渲染设备创建失败：`D3D11CreateDeviceAndSwapChain failed. Error code: 0x887a0004`
>
> 当前版本：**v1.2**

## 问题说明

如果你的显卡硬件支持 DirectX 11（如 GTX 750 Ti / GTX 950M / 11_0），但游戏仍报错要求
10.1 或更高版本、或在创建渲染设备时返回 `0x887A0004`（`DXGI_ERROR_UNSUPPORTED`），
说明问题出在**软件层面的检测与调用参数**，而不是硬件没有 DX11 能力。

**本工具通过代理 DLL 强制提升特性级别到 11.0，并在设备/交换链创建失败时自动逐级降级重试。**

---

## 使用方法（推荐）

### 步骤 1：下载代理 DLL

从本项目的 `bin` 目录获取已编译好的 `d3d11.dll`。

如果你需要自行编译，请参考 [README.md](README.md) 中的构建说明。

### 步骤 2：复制到游戏目录

将 `d3d11.dll` 复制到游戏的 `Release` 目录：

```
~\common\Scrap Mechanic\Release\
```

即与 `ScrapMechanic.exe` 同目录。

> 注意：该目录原本没有 `d3d11.dll`，无需备份任何文件。
> 如果该目录里有 DXVK 之类的转发层（`dxgi.dll` / `d3d10core.dll` / `d3d9.dll`），
> 请先删掉它们，不要和本代理混用。

### 步骤 3：启动游戏

通过 Steam 正常启动游戏。

如果修复成功，游戏将直接进入主菜单，不再报 DX 错误，且 `Release` 目录下会生成 `dxhook.log`。

---

## 让用户反馈什么

只让对方提供两个文件即可定位问题：

1. `Release\dxhook.log`（本代理产出的日志，必需）
2. `Logs\game-*.log`（游戏自身日志，最新一份，可选）

`dxhook.log` 里最关键的是这两类行：

```
===== proxy d3d11.dll v1.2 loaded: pid=1234 =====     <- 有这行才说明代理真的被加载了
...
  RESULT: ok via caller-params, level=11_0            <- 结论行，正常
  RESULT: ok via WARP(software), level=11_0           <- 退化到软件渲染
  RESULT: FAILED on every path (...)                  <- 所有路径都失败
```

---

## 故障排查

### 问题：复制 DLL 后仍然报 0x887a0004 / Feature level unsupported

按下面顺序看 `dxhook.log`：

1. **完全没有 `===== proxy d3d11.dll v1.2 loaded`** → 代理没被加载，继续看"问题：代理没有被加载"。
2. **有加载标记，且出现 `RESULT: ok via ...`** → 代理已经成功创建设备，问题在别处
   （把 `dxhook.log` 和游戏 `Logs\game-*.log` 一起发出来）。
3. **出现 `RESULT: ok via WARP(software)`** → 显卡路径全部不可用，游戏会以软件渲染运行（很卡）。
   这种情况通常是驱动异常或游戏没在独显上运行，继续看下面两条。
4. **出现 `WARNING: local copy shadows system DLL`** → 游戏目录残留 `dxgi.dll` / `d3d10core.dll`
   等转发层文件，删掉它们后重试。
5. **出现 `WARNING: caller adapter is not a system DXGI object`** → 同上，代理已自动忽略该适配器。
6. **出现 `RESULT: FAILED on every path`** → 把日志整份发出来，日志里已有每一级尝试的
   适配器与交换链参数、错误码。

### 问题：代理没有被加载（没有 dxhook.log）

1. **确认文件位置正确**：必须放在 `Release` 目录（与 `ScrapMechanic.exe` 同级），而不是游戏根目录
2. **确认文件名正确**：必须为 `d3d11.dll`（全部小写）
3. **确认位数匹配**：游戏是 64 位，`d3d11.dll` 也必须是 x64
4. **确认没有被 Steam 校验删除**：每次"验证文件完整性"后都要重新复制
5. **确认依赖干净**：v1.1 起为静态 CRT，v1.2 起连 `dxgi.dll` 都不依赖，
   `dumpbin /dependents d3d11.dll` 应只看到 `KERNEL32.dll`
6. 若以上都正常，则说明该机显卡最高只支持 DirectX 10.0（低于 10.1），工具无法帮助

### 问题：笔记本 / 双显卡（Optimus）机器

GTX 950M 这类笔记本独显可能存在"游戏跑在核显或驱动异常"的情况，建议先做这两步再回来看日志：

1. Windows 设置 → 系统 → 显示 → 图形设置 → 添加 `ScrapMechanic.exe` → 选择 **高性能**
2. 显卡驱动用 NVIDIA 官方最新版（老卡可选 472.12 这类最后支持版本）重新安装，
   安装时勾选"执行清洁安装"

### 问题：游戏启动后黑屏/闪退

1. 删除游戏目录下的 `d3d11.dll` 还原
2. 检查游戏日志（`Logs\game-*.log`）中是否有其他错误
3. 尝试验证游戏文件完整性（Steam → 右键游戏 → 属性 → 本地文件 → 验证）

### 问题：Steam 验证文件后 DLL 消失

这是正常现象 — Steam 会移除非官方文件。重新复制 `d3d11.dll` 即可。

---

## 卸载/还原

**删除游戏 `Release` 目录下的 `d3d11.dll` 即可完全还原。**

游戏不会留下任何残留，因为：
- 原始游戏目录中没有 `d3d11.dll`
- 代理 DLL 不会修改任何游戏文件
- 日志文件 `dxhook.log` 可以保留或删除（不影响游戏）

---

## 注意事项

1. **仅通过 Steam 启动**：不要直接运行 `ScrapMechanic.exe`，否则会触发防盗版检测
2. **每次游戏更新后**：如果 Steam 验证文件完整性，需要重新复制 DLL
3. **不要叠加转发层**：本代理与 DXVK 等转发层不能混用（v1.2 会检测并在日志里报警）
4. **安全提示**：本 DLL 仅作为转发层，不修改任何游戏逻辑，不涉及作弊功能
5. **仅适用于 64 位 Windows**：本工具为 x64 编译，不支持 32 位系统

---

## 技术原理（简要）

代理 DLL 利用 Windows 的 DLL 搜索顺序：
- 游戏启动时，会优先从自身目录加载 `d3d11.dll`
- 我们的代理拦截 `D3D11CreateDevice` / `D3D11CreateDeviceAndSwapChain` 调用，
  将请求的 feature level 数组升级为 `{11_0, 10_1, 10_0, ...}`
- 失败时依次尝试：调用方参数 → 最佳适配器 → 降级交换链参数 → 默认硬件设备 → WARP
- 其余函数转发到系统真实 `C:\Windows\System32\d3d11.dll`

详见 [README.md](README.md) 与 [PRINCIPLE.md](PRINCIPLE.md)。

---

## 适用环境

- 操作系统：Windows 10/11（64 位）
- 显卡：支持 DirectX 11 的 NVIDIA / AMD / Intel 显卡
- 游戏版本：1.0.7a（最新版，截至 2026 年）

---

## 常见问题

**Q: 这会封号吗？**
A: 本工具仅修复 DX 特性级别检测，不修改任何游戏逻辑或网络通信，不涉及作弊。

**Q: 每次启动都要复制吗？**
A: 只要文件在游戏目录，每次启动都会生效。只有 Steam "验证文件完整性" 会移除它。

**Q: 我的显卡不支持 DX11，能用吗？**
A: 不能。本工具仅解决检测与调用参数问题，硬件必须实际支持 DX11。

**Q: 日志里出现 `ok via WARP(software)` 怎么办？**
A: 说明硬件路径全部失败，已退化为软件渲染。先按"笔记本 / 双显卡"一节处理，
再看新生成的 `dxhook.log` 中 `[caller-params]` 与 `[best-adapter]` 两行的错误码。

**Q: 可以用于其他游戏吗？**
A: 理论上可以用于任何因 feature level 检测过严而报错的游戏，但需要针对具体游戏测试。

---

## 反馈

如有问题或改进建议，请在项目中提出 Issue，并附上 `dxhook.log`。
