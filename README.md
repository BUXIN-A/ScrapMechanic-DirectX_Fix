# Scrap Mechanic DX Feature Level 修复（d3d11.dll 代理）

通过 C++ **代理 DLL + API Hook** 修复 Scrap Mechanic 启动报错
`DirectX feature level 10.1 or higher is required`（GTX 750 Ti 硬件支持 11_0/10_1 却被拒绝）。

## 原理

- 将编译出的 `d3d11.dll` 放入游戏 `Release` 目录，游戏启动时（Windows DLL 搜索顺序）优先加载它。
- 代理 Hook 了 `D3D11CreateDevice` 与 `D3D11CreateDeviceAndSwapChain`：
  将请求的 feature level 数组合并保证包含 `{11_0, 10_1, 10_0, 9_3, 9_2, 9_1}`；
  若返回级别 < 10_1，自动枚举 DXGI 适配器选取最佳适配器重试；仍失败回退 WARP。
- 其余 49 个导出（D3DKMT*、D3D11Core* 等）转发到系统真实 `C:\Windows\System32\d3d11.dll`。

## 构建

环境：Visual Studio（2022 或 2026，含 C++ 桌面开发组件）+ CMake 3.20+。

```powershell
# VS 2026（本机）：
cmake -S . -B build -G "Visual Studio 18 2026" -A x64
# VS 2022 则改为：
# cmake -S . -B build -G "Visual Studio 17 2022" -A x64

cmake --build build --config Release
```

产物输出到 `bin/`：

- `bin/d3d11.dll` —— 代理 DLL（部署用）
- `bin/dxhook_test.exe` —— 自检工具

两个产物均**静态链接 CRT（`/MT`）**，因此不依赖目标机上是否安装 Visual C++ 运行库
（`VCRUNTIME140.dll` / `MSVCP140.dll`）。可用 `dumpbin /dependents bin\d3d11.dll` 自查，
正常只会看到 `KERNEL32.dll` 与 `DXGI.dll`。

## 自检

```powershell
.\bin\dxhook_test.exe
```

预期输出（全部 PASS、退出码 0）：先打印一行 `reference:` 对照——这是**系统真实 d3d11.dll**
在同样 `{10_0, 9_3}` 请求下返回的原始级别；随后 `proxy:` 行显示代理把级别提升到 `11_0`。
`NULL` 级别直通正常，`D3D11CreateDeviceAndSwapChain` 同样被升级。
若 `proxy:` 与 `reference:` 级别相同且低于 `10_1`，说明本机显卡本身最高只到 `10_0`，工具无能为力。

## 部署

1. 关闭游戏。
2. 复制 `bin\d3d11.dll` 到游戏目录：
   `H:\SteamLibrary\steamapps\common\Scrap Mechanic\Release\`
   （与 `ScrapMechanic.exe` 同目录；该目录原本没有 `d3d11.dll`，无需备份）。
3. 通过 Steam 启动游戏。


## 卸载 / 还原

- 直接删除游戏 `Release` 目录下的 `d3d11.dll` 即可还原，不影响游戏文件。
- 注意：在 Steam 中执行“验证游戏文件完整性”会移除这个非官方文件（属正常现象），
  重新复制即可。

## 导出清单校验

```powershell
powershell -ExecutionPolicy Bypass -File scripts\verify_exports.ps1
```

对比代理 DLL 与 System32 真实 d3d11.dll 的命名导出集合（应为 51/51 无缺失）。
