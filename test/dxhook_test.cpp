// dxhook_test：验证代理 d3d11.dll 的 Hook 生效，并输出可反馈的环境报告
//
// 通过 LoadLibrary 显式加载本目录下的 d3d11.dll（代理）：
//  0) 环境报告：生效的 d3d11/dxgi 模块路径、同名劫持文件、适配器清单与各自最高级别
//  1) 对照组：系统真实 d3d11.dll 在 {10_0,9_3} 请求下返回的原始级别
//  2) 代理把 {10_0,9_3} 升级到 >= 10_1
//  3) NULL 级别沿用 D3D11 默认行为仍成功
//  4) D3D11CreateDeviceAndSwapChain 同样被升级
//  5) 模拟游戏调用：自带适配器 + D3D_DRIVER_TYPE_UNKNOWN + 含 11_1 的级别数组
// 全部通过退出码 0，否则非 0。

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <cstdio>
#include <cwchar>

typedef HRESULT(WINAPI *PFN_CreateDevice)(
    IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
    const D3D_FEATURE_LEVEL *, UINT, UINT,
    ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

typedef HRESULT(WINAPI *PFN_CreateDeviceAndSwapChain)(
    IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
    const D3D_FEATURE_LEVEL *, UINT, UINT,
    const DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **,
    ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

static PFN_CreateDevice g_createDevice = nullptr;
static PFN_CreateDeviceAndSwapChain g_createDeviceAndSwapChain = nullptr;

static const char *LevelName(D3D_FEATURE_LEVEL l)
{
    switch (l)
    {
    case D3D_FEATURE_LEVEL_12_1: return "12_1";
    case D3D_FEATURE_LEVEL_12_0: return "12_0";
    case D3D_FEATURE_LEVEL_11_1: return "11_1";
    case D3D_FEATURE_LEVEL_11_0: return "11_0";
    case D3D_FEATURE_LEVEL_10_1: return "10_1";
    case D3D_FEATURE_LEVEL_10_0: return "10_0";
    case D3D_FEATURE_LEVEL_9_3:  return "9_3";
    case D3D_FEATURE_LEVEL_9_2:  return "9_2";
    case D3D_FEATURE_LEVEL_9_1:  return "9_1";
    default:                      return "?";
    }
}

// 从 System32 加载真实 d3d11.dll 作为对照（不经过代理，避免命中同目录的代理）
static HMODULE LoadRealD3D11()
{
    wchar_t sysDir[MAX_PATH];
    if (GetSystemDirectoryW(sysDir, MAX_PATH) == 0)
        return nullptr;
    wchar_t path[MAX_PATH];
    swprintf_s(path, MAX_PATH, L"%s\\d3d11.dll", sysDir);
    return LoadLibraryExW(path, nullptr, 0);
}

static void WideToAnsi(const wchar_t *src, char *dst, size_t cap)
{
    dst[0] = 0;
    if (!src || !src[0])
        return;
    if (WideCharToMultiByte(CP_ACP, 0, src, -1, dst, (int)cap, nullptr, nullptr) == 0)
        dst[0] = 0;
}

static void PrintLoadedModule(const char *name)
{
    wchar_t wn[64];
    MultiByteToWideChar(CP_ACP, 0, name, -1, wn, 64);
    HMODULE m = GetModuleHandleW(wn);
    if (!m)
    {
        printf("loaded %-9s: (not loaded)\n", name);
        return;
    }
    wchar_t p[MAX_PATH];
    if (GetModuleFileNameW(m, p, MAX_PATH) == 0)
        p[0] = 0;
    char a[MAX_PATH * 2];
    WideToAnsi(p, a, sizeof(a));
    printf("loaded %-9s: %s\n", name, a);
}

// 探测某个适配器能达到的最高 feature level（必须用 D3D11 支持的级别，不能带 12_x）
static D3D_FEATURE_LEVEL ProbeMaxLevel(IDXGIAdapter *adapter)
{
    static const D3D_FEATURE_LEVEL ladder[] = {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_9_2,
        D3D_FEATURE_LEVEL_9_1};
    ID3D11Device *dev = nullptr;
    ID3D11DeviceContext *ctx = nullptr;
    D3D_FEATURE_LEVEL out = D3D_FEATURE_LEVEL_9_1;
    HRESULT hr = g_createDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, ladder,
                                (UINT)(sizeof(ladder) / sizeof(ladder[0])), D3D11_SDK_VERSION,
                                &dev, &out, &ctx);
    if (dev)
        dev->Release();
    if (ctx)
        ctx->Release();
    return SUCCEEDED(hr) ? out : D3D_FEATURE_LEVEL_9_1;
}

static void PrintEnvironment(const wchar_t *exeDir)
{
    wchar_t exe[MAX_PATH];
    if (GetModuleFileNameW(nullptr, exe, MAX_PATH) == 0)
        exe[0] = 0;
    char a[MAX_PATH * 2];
    WideToAnsi(exe, a, sizeof(a));
    printf("== environment ==\n");
    printf("test exe     : %s\n", a);
    PrintLoadedModule("d3d11.dll");
    PrintLoadedModule("dxgi.dll");

    static const wchar_t *kShadows[] = {L"dxgi.dll", L"d3d10core.dll", L"d3d9.dll", L"d3d12.dll"};
    for (const wchar_t *n : kShadows)
    {
        wchar_t p[MAX_PATH];
        swprintf_s(p, MAX_PATH, L"%s\\%s", exeDir, n);
        if (GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES)
            continue;
        char an[MAX_PATH * 2];
        WideToAnsi(p, an, sizeof(an));
        printf("SHADOW       : %s (third-party layer, will hijack the system DLL)\n", an);
    }

    IDXGIFactory1 *factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&factory)) || !factory)
    {
        printf("adapters     : (cannot enumerate DXGI adapters)\n");
        return;
    }
    printf("adapters     :\n");
    for (UINT i = 0;; i++)
    {
        IDXGIAdapter1 *adapter = nullptr;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND || !adapter)
            break;
        DXGI_ADAPTER_DESC1 d = {};
        if (SUCCEEDED(adapter->GetDesc1(&d)))
        {
            char name[256];
            WideToAnsi(d.Description, name, sizeof(name));
            printf("  [%u] %s | vendor=0x%04X device=0x%04X vram=%lluMB flags=0x%X maxLevel=%s\n",
                   i, name, d.VendorId, d.DeviceId,
                   (unsigned long long)(d.DedicatedVideoMemory / (1024 * 1024)), d.Flags,
                   LevelName(ProbeMaxLevel(adapter)));
        }
        adapter->Release();
    }
    factory->Release();
}

static bool RunSwapChainCase(const char *label, IDXGIAdapter *adapter, D3D_DRIVER_TYPE driver,
                             const D3D_FEATURE_LEVEL *levels, UINT levelCount)
{
    HWND wnd = CreateWindowExW(0, L"STATIC", L"dxtest", WS_OVERLAPPED,
                               0, 0, 320, 200, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!wnd)
    {
        printf("[FAIL] cannot create test window (GetLastError=%lu)\n", GetLastError());
        return false;
    }

    DXGI_SWAP_CHAIN_DESC sc = {};
    sc.BufferCount = 1;
    sc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sc.BufferDesc.Width = 320;
    sc.BufferDesc.Height = 200;
    sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc.OutputWindow = wnd;
    sc.SampleDesc.Count = 1;
    sc.Windowed = TRUE;

    D3D_FEATURE_LEVEL outLevel = D3D_FEATURE_LEVEL_9_1;
    ID3D11Device *dev = nullptr;
    ID3D11DeviceContext *ctx = nullptr;
    IDXGISwapChain *swap = nullptr;
    HRESULT hr = g_createDeviceAndSwapChain(adapter, driver, nullptr, 0, levels, levelCount,
                                            D3D11_SDK_VERSION, &sc, &swap, &dev, &outLevel, &ctx);
    bool ok = SUCCEEDED(hr) && outLevel >= D3D_FEATURE_LEVEL_10_1;
    printf("%s -> hr=0x%08X featureLevel=%s\n", label, (UINT)hr,
           SUCCEEDED(hr) ? LevelName(outLevel) : "-");
    printf(ok ? "[PASS] swapchain level >= 10_1\n" : "[FAIL] swapchain case failed\n");

    if (swap)
        swap->Release();
    if (dev)
        dev->Release();
    if (ctx)
        ctx->Release();
    DestroyWindow(wnd);
    return ok;
}

int main()
{
    // 定位本 exe 所在目录下的 d3d11.dll（代理）
    wchar_t dir[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
    {
        printf("[FAIL] cannot locate own module path\n");
        return 1;
    }
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (slash)
        *slash = 0;
    wchar_t dllPath[MAX_PATH];
    swprintf_s(dllPath, MAX_PATH, L"%s\\d3d11.dll", dir);

    HMODULE proxy = LoadLibraryW(dllPath);
    if (!proxy)
    {
        printf("[FAIL] cannot load %ls (GetLastError=%lu)\n", dllPath, GetLastError());
        return 1;
    }
    printf("proxy d3d11.dll loaded: %ls\n", dllPath);

    g_createDevice = (PFN_CreateDevice)GetProcAddress(proxy, "D3D11CreateDevice");
    g_createDeviceAndSwapChain =
        (PFN_CreateDeviceAndSwapChain)GetProcAddress(proxy, "D3D11CreateDeviceAndSwapChain");
    if (!g_createDevice || !g_createDeviceAndSwapChain)
    {
        printf("[FAIL] required exports not found\n");
        return 1;
    }

    PrintEnvironment(dir);
    printf("== checks ==\n");

    D3D_FEATURE_LEVEL requested[] = {D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3};
    bool allPass = true;

    // 1) 对照：真实 d3d11.dll 对同样的 {10_0,9_3} 请求返回什么级别。
    //    用于区分「Hook 失效」与「本机硬件最高只有 10_0、工具无能为力」。
    HMODULE realDll = LoadRealD3D11();
    PFN_CreateDevice realCreateDevice =
        realDll ? (PFN_CreateDevice)GetProcAddress(realDll, "D3D11CreateDevice") : nullptr;
    D3D_FEATURE_LEVEL realLevel = D3D_FEATURE_LEVEL_9_1;
    if (realCreateDevice)
    {
        ID3D11Device *dev = nullptr;
        ID3D11DeviceContext *ctx = nullptr;
        HRESULT hr = realCreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                      requested, 2, D3D11_SDK_VERSION, &dev, &realLevel, &ctx);
        printf("reference: real d3d11.dll levels={10_0,9_3} -> hr=0x%08X featureLevel=%s\n",
               (UINT)hr, SUCCEEDED(hr) ? LevelName(realLevel) : "-");
        if (dev)
            dev->Release();
        if (ctx)
            ctx->Release();
    }
    else
    {
        printf("reference: real d3d11.dll unavailable, skipping comparison\n");
    }

    // 2) Hook 必须把仅请求 {10_0,9_3} 的调用升级到 >= 10_1
    {
        D3D_FEATURE_LEVEL outLevel = D3D_FEATURE_LEVEL_9_1;
        ID3D11Device *dev = nullptr;
        ID3D11DeviceContext *ctx = nullptr;
        HRESULT hr = g_createDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                    requested, 2, D3D11_SDK_VERSION, &dev, &outLevel, &ctx);
        printf("proxy:     D3D11CreateDevice(levels={10_0,9_3}) -> hr=0x%08X featureLevel=%s\n",
               (UINT)hr, SUCCEEDED(hr) ? LevelName(outLevel) : "-");
        bool ok = SUCCEEDED(hr) && outLevel >= D3D_FEATURE_LEVEL_10_1;
        if (ok)
            printf("[PASS] level forced to >= 10_1 (real d3d11 returned %s)\n",
                   realCreateDevice ? LevelName(realLevel) : "?");
        else if (realCreateDevice && SUCCEEDED(hr) && outLevel == realLevel)
            printf("[FAIL] no upgrade possible: this GPU's max feature level is %s (<10_1)\n",
                   LevelName(outLevel));
        else
            printf("[FAIL] level still below 10_1\n");
        allPass = allPass && ok;
        if (dev)
            dev->Release();
        if (ctx)
            ctx->Release();
    }

    // 3) NULL 级别：沿用 D3D11 默认行为，仍应成功
    {
        D3D_FEATURE_LEVEL outLevel = D3D_FEATURE_LEVEL_9_1;
        ID3D11Device *dev = nullptr;
        ID3D11DeviceContext *ctx = nullptr;
        HRESULT hr = g_createDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                    nullptr, 0, D3D11_SDK_VERSION, &dev, &outLevel, &ctx);
        printf("D3D11CreateDevice(levels=NULL) -> hr=0x%08X featureLevel=%s\n",
               (UINT)hr, SUCCEEDED(hr) ? LevelName(outLevel) : "-");
        bool ok = SUCCEEDED(hr);
        printf(ok ? "[PASS] NULL levels passthrough ok\n" : "[FAIL] NULL levels failed\n");
        allPass = allPass && ok;
        if (dev)
            dev->Release();
        if (ctx)
            ctx->Release();
    }

    // 4) D3D11CreateDeviceAndSwapChain 同样被 Hook
    allPass = RunSwapChainCase("D3D11CreateDeviceAndSwapChain(levels={10_0,9_3})", nullptr,
                               D3D_DRIVER_TYPE_HARDWARE, requested, 2) && allPass;

    // 5) 模拟 Scrap Mechanic 的真实调用：自带适配器 + D3D_DRIVER_TYPE_UNKNOWN +
    //    含 11_1 的完整级别数组（游戏日志里就是这样请求的）
    {
        static const D3D_FEATURE_LEVEL gameLevels[] = {
            D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
            D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_9_2,
            D3D_FEATURE_LEVEL_9_1};
        IDXGIFactory *legacyFactory = nullptr;
        IDXGIAdapter *adapter = nullptr;
        // 游戏走的是老式 CreateDXGIFactory（DXGI 1.0），这里同样用它取适配器
        if (SUCCEEDED(CreateDXGIFactory(__uuidof(IDXGIFactory), (void **)&legacyFactory)) &&
            legacyFactory)
            legacyFactory->EnumAdapters(0, &adapter);

        allPass = RunSwapChainCase("game-like: adapter+UNKNOWN+levels={11_1..9_1}", adapter,
                                   D3D_DRIVER_TYPE_UNKNOWN, gameLevels,
                                   (UINT)(sizeof(gameLevels) / sizeof(gameLevels[0]))) && allPass;
        if (adapter)
            adapter->Release();
        if (legacyFactory)
            legacyFactory->Release();
    }

    FreeLibrary(proxy);
    if (realDll)
        FreeLibrary(realDll);
    printf(allPass ? "ALL PASS\n" : "SOME CHECKS FAILED\n");
    return allPass ? 0 : 1;
}
