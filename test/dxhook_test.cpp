// dxhook_test：验证代理 d3d11.dll 的 Hook 生效
// 通过 LoadLibrary 显式加载本目录下的 d3d11.dll（代理），验证：
//  1) D3D11CreateDevice(levels={10_0,9_3}) 返回 feature level >= 10_1（Hook 升级级别）
//  2) D3D11CreateDevice(NULL levels) 沿用默认行为仍成功
//  3) D3D11CreateDeviceAndSwapChain(levels={10_0,9_3}) 返回 feature level >= 10_1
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

    PFN_CreateDevice createDevice = (PFN_CreateDevice)GetProcAddress(proxy, "D3D11CreateDevice");
    PFN_CreateDeviceAndSwapChain createDeviceAndSwapChain =
        (PFN_CreateDeviceAndSwapChain)GetProcAddress(proxy, "D3D11CreateDeviceAndSwapChain");
    if (!createDevice || !createDeviceAndSwapChain)
    {
        printf("[FAIL] required exports not found\n");
        return 1;
    }

    D3D_FEATURE_LEVEL requested[] = {D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3};
    bool allPass = true;

    // 1) Hook 必须把仅请求 {10_0,9_3} 的调用升级到 >= 10_1
    {
        D3D_FEATURE_LEVEL outLevel = D3D_FEATURE_LEVEL_9_1;
        ID3D11Device *dev = nullptr;
        ID3D11DeviceContext *ctx = nullptr;
        HRESULT hr = createDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                  requested, 2, D3D11_SDK_VERSION, &dev, &outLevel, &ctx);
        printf("D3D11CreateDevice(levels={10_0,9_3}) -> hr=0x%08X featureLevel=%s\n",
               (UINT)hr, SUCCEEDED(hr) ? LevelName(outLevel) : "-");
        bool ok = SUCCEEDED(hr) && outLevel >= D3D_FEATURE_LEVEL_10_1;
        printf(ok ? "[PASS] level forced to >= 10_1\n" : "[FAIL] level still below 10_1\n");
        allPass = allPass && ok;
        if (dev)
            dev->Release();
        if (ctx)
            ctx->Release();
    }

    // 2) NULL 级别：沿用 D3D11 默认行为，仍应成功
    {
        D3D_FEATURE_LEVEL outLevel = D3D_FEATURE_LEVEL_9_1;
        ID3D11Device *dev = nullptr;
        ID3D11DeviceContext *ctx = nullptr;
        HRESULT hr = createDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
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

    // 3) D3D11CreateDeviceAndSwapChain 同样被 Hook
    {
        HWND wnd = CreateWindowExW(0, L"STATIC", L"dxtest", WS_OVERLAPPED,
                                   0, 0, 32, 32, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!wnd)
        {
            printf("[FAIL] cannot create test window (GetLastError=%lu)\n", GetLastError());
            allPass = false;
        }
        else
        {
            DXGI_SWAP_CHAIN_DESC sc = {};
            sc.BufferCount = 1;
            sc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            sc.BufferDesc.Width = 32;
            sc.BufferDesc.Height = 32;
            sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sc.OutputWindow = wnd;
            sc.SampleDesc.Count = 1;
            sc.Windowed = TRUE;

            D3D_FEATURE_LEVEL outLevel = D3D_FEATURE_LEVEL_9_1;
            ID3D11Device *dev = nullptr;
            ID3D11DeviceContext *ctx = nullptr;
            IDXGISwapChain *swap = nullptr;
            HRESULT hr = createDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                                  requested, 2, D3D11_SDK_VERSION, &sc, &swap,
                                                  &dev, &outLevel, &ctx);
            printf("D3D11CreateDeviceAndSwapChain(levels={10_0,9_3}) -> hr=0x%08X featureLevel=%s\n",
                   (UINT)hr, SUCCEEDED(hr) ? LevelName(outLevel) : "-");
            bool ok = SUCCEEDED(hr) && outLevel >= D3D_FEATURE_LEVEL_10_1;
            printf(ok ? "[PASS] swapchain level forced to >= 10_1\n"
                      : "[FAIL] swapchain level still below 10_1\n");
            allPass = allPass && ok;
            if (swap)
                swap->Release();
            if (dev)
                dev->Release();
            if (ctx)
                ctx->Release();
            DestroyWindow(wnd);
        }
    }

    FreeLibrary(proxy);
    printf(allPass ? "ALL PASS\n" : "SOME CHECKS FAILED\n");
    return allPass ? 0 : 1;
}
