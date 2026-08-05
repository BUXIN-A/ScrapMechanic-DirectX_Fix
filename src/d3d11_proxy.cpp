// d3d11.dll 代理：强制 D3D11 feature level >= 10.1
// 用途：修复 Scrap Mechanic "DirectX feature level 10.1 or higher is required" 报错。
// 原理：放置于游戏目录，游戏启动时优先加载本 DLL；
//       本 DLL 将 D3D11CreateDevice / D3D11CreateDeviceAndSwapChain 的请求级别
//       合并为 {11_0, 10_1, 10_0, 9_3, 9_2, 9_1} 传递给真实 d3d11.dll；
//       若返回级别 < 10_1 则枚举 DXGI 适配器选取最佳适配器重试，仍失败回退 WARP。
//       其余 49 个导出为通用转发桩（x64 统一 ABI，10 参数位安全转发）。

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <algorithm>

// ======================= 日志 =======================
static wchar_t g_logPath[MAX_PATH];
static std::mutex g_logMutex;

static void LogInit()
{
    if (g_logPath[0] != 0)
        return;
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(GetModuleHandleW(L"d3d11.dll"), path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return;
    wchar_t *slash = wcsrchr(path, L'\\');
    if (slash)
        *slash = 0;
    swprintf_s(g_logPath, MAX_PATH, L"%s\\dxhook.log", path);
}

static void Log(const char *fmt, ...)
{
    if (g_logPath[0] == 0)
        return;
    char buf[1024];
    SYSTEMTIME st;
    GetLocalTime(&st);
    int head = _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                           "[%04u-%02u-%02u %02u:%02u:%02u] ",
                           st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    if (head < 0)
        head = 0;
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(buf + head, sizeof(buf) - head, _TRUNCATE, fmt, ap);
    va_end(ap);

    std::lock_guard<std::mutex> lock(g_logMutex);
    FILE *f = nullptr;
    _wfopen_s(&f, g_logPath, L"a");
    if (f)
    {
        fputs(buf, f);
        fputc('\n', f);
        fclose(f);
    }
}

// ======================= 真实 d3d11.dll =======================
typedef HRESULT(WINAPI *PFN_D3D11CreateDevice)(
    IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
    const D3D_FEATURE_LEVEL *, UINT, UINT,
    ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

typedef HRESULT(WINAPI *PFN_D3D11CreateDeviceAndSwapChain)(
    IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
    const D3D_FEATURE_LEVEL *, UINT, UINT,
    const DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **,
    ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

static HMODULE g_realD3D11 = nullptr;
static PFN_D3D11CreateDevice g_realCreateDevice = nullptr;
static PFN_D3D11CreateDeviceAndSwapChain g_realCreateDeviceAndSwapChain = nullptr;

static void EnsureInit()
{
    static std::once_flag once;
    std::call_once(once, []() {
        LogInit();
        // 必须用 System32 的完整路径加载真实 d3d11.dll：
        // 裸文件名 "d3d11.dll" 会被加载器按基名命中已加载的"我们自己的代理"，
        // 导致真实函数指针指向自身、无限递归。
        wchar_t sysDir[MAX_PATH];
        if (GetSystemDirectoryW(sysDir, MAX_PATH) == 0)
        {
            Log("FATAL: GetSystemDirectoryW failed");
            return;
        }
        wchar_t realPath[MAX_PATH];
        swprintf_s(realPath, MAX_PATH, L"%s\\d3d11.dll", sysDir);
        g_realD3D11 = LoadLibraryExW(realPath, nullptr, 0);
        if (g_realD3D11)
        {
            g_realCreateDevice = (PFN_D3D11CreateDevice)GetProcAddress(g_realD3D11, "D3D11CreateDevice");
            g_realCreateDeviceAndSwapChain = (PFN_D3D11CreateDeviceAndSwapChain)GetProcAddress(
                g_realD3D11, "D3D11CreateDeviceAndSwapChain");
        }
        if (!g_realCreateDevice || !g_realCreateDeviceAndSwapChain)
            Log("FATAL: failed to resolve real D3D11CreateDevice* from %ls (real d3d11=%p)",
                realPath, (void *)g_realD3D11);
    });
}

// 其余导出的真实地址（首次使用时解析）
static FARPROC GetRealProc(const char *name)
{
    EnsureInit();
    if (!g_realD3D11)
        return nullptr;
    return GetProcAddress(g_realD3D11, name);
}

// ======================= feature level 合并 =======================
static const int kMaxLevels = 16;

static void MergeFeatureLevels(const D3D_FEATURE_LEVEL *req, UINT reqCount,
                               D3D_FEATURE_LEVEL *out, UINT *outCount)
{
    static const D3D_FEATURE_LEVEL ladder[] = {
        D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0,
        D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_9_2, D3D_FEATURE_LEVEL_9_1};
    D3D_FEATURE_LEVEL buf[kMaxLevels];
    UINT n = 0;

    auto add = [&](D3D_FEATURE_LEVEL lv) {
        for (UINT i = 0; i < n; i++)
            if (buf[i] == lv)
                return;
        if (n < kMaxLevels)
            buf[n++] = lv;
    };

    for (UINT i = 0; i < reqCount; i++)
        add(req[i]);
    for (D3D_FEATURE_LEVEL lv : ladder)
        add(lv);

    std::sort(buf, buf + n, [](D3D_FEATURE_LEVEL a, D3D_FEATURE_LEVEL b) { return a > b; });
    memcpy(out, buf, n * sizeof(D3D_FEATURE_LEVEL));
    *outCount = n;
}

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

static void FormatLevels(char *out, size_t cap, const D3D_FEATURE_LEVEL *lv, UINT count)
{
    out[0] = 0;
    for (UINT i = 0; i < count; i++)
    {
        char tmp[16];
        _snprintf_s(tmp, sizeof(tmp), "%s%s", i ? "," : "", LevelName(lv[i]));
        if (strlen(out) + strlen(tmp) + 2 >= cap)
            break;
        strcat_s(out, cap, tmp);
    }
}

static void ReleaseDeviceObjects(ID3D11Device **ppDev, ID3D11DeviceContext **ppCtx)
{
    if (ppCtx && *ppCtx)
    {
        (*ppCtx)->Release();
        *ppCtx = nullptr;
    }
    if (ppDev && *ppDev)
    {
        (*ppDev)->Release();
        *ppDev = nullptr;
    }
}

// 枚举全部 DXGI 适配器，探测可达到的最高 feature level，返回最佳适配器（已 AddRef）
static IDXGIAdapter *FindBestAdapter(const D3D_FEATURE_LEVEL *levels, UINT count)
{
    IDXGIFactory1 *factory = nullptr;
    HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&factory);
    if (FAILED(hr))
    {
        Log("FindBestAdapter: CreateDXGIFactory1 failed hr=0x%08X", (UINT)hr);
        return nullptr;
    }

    IDXGIAdapter *best = nullptr;
    D3D_FEATURE_LEVEL bestLevel = D3D_FEATURE_LEVEL_9_1;

    for (UINT i = 0;; i++)
    {
        IDXGIAdapter1 *adapter = nullptr;
        hr = factory->EnumAdapters1(i, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND)
            break;
        if (FAILED(hr))
            continue;

        DXGI_ADAPTER_DESC1 desc = {};
        adapter->GetDesc1(&desc);
        char descA[256] = "?";
        WideCharToMultiByte(CP_ACP, 0, desc.Description, -1, descA, sizeof(descA), nullptr, nullptr);

        D3D_FEATURE_LEVEL outLevel = D3D_FEATURE_LEVEL_9_1;
        ID3D11Device *probe = nullptr;
        ID3D11DeviceContext *ctx = nullptr;
        HRESULT h = g_realCreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                                       levels, count, D3D11_SDK_VERSION, &probe, &outLevel, &ctx);
        if (SUCCEEDED(h))
        {
            Log("  adapter[%u] '%s' -> feature level %s", i, descA, LevelName(outLevel));
            if (outLevel > bestLevel)
            {
                if (best)
                    best->Release();
                best = adapter;
                best->AddRef();
                bestLevel = outLevel;
            }
        }
        else
        {
            Log("  adapter[%u] '%s' probe failed hr=0x%08X", i, descA, (UINT)h);
        }
        if (probe)
            probe->Release();
        if (ctx)
            ctx->Release();
        adapter->Release();
    }
    factory->Release();
    return best;
}

// ======================= Hook 的实现 =======================
extern "C" HRESULT WINAPI D3D11CreateDevice(
    IDXGIAdapter *pAdapter, D3D_DRIVER_TYPE DriverType, HMODULE Software, UINT Flags,
    const D3D_FEATURE_LEVEL *pFeatureLevels, UINT FeatureLevels, UINT SDKVersion,
    ID3D11Device **ppDevice, D3D_FEATURE_LEVEL *pFeatureLevel,
    ID3D11DeviceContext **ppImmediateContext)
{
    EnsureInit();
    if (!g_realCreateDevice)
        return E_FAIL;

    D3D_FEATURE_LEVEL merged[kMaxLevels];
    UINT mergedCount = 0;
    const D3D_FEATURE_LEVEL *passLevels = pFeatureLevels;
    UINT passCount = FeatureLevels;
    if (pFeatureLevels != nullptr && FeatureLevels > 0)
    {
        MergeFeatureLevels(pFeatureLevels, FeatureLevels, merged, &mergedCount);
        passLevels = merged;
        passCount = mergedCount;
    }
    else
    {
        // 调用方未指定时沿用默认；同时准备一份合并数组供重试使用
        MergeFeatureLevels(nullptr, 0, merged, &mergedCount);
    }

    char lvBuf[256];
    FormatLevels(lvBuf, sizeof(lvBuf), passLevels, passCount);
    Log("D3D11CreateDevice(adapter=%p, driver=%d, flags=0x%X) requested=[%s]",
        (void *)pAdapter, (int)DriverType, Flags, lvBuf);

    HRESULT hr = g_realCreateDevice(pAdapter, DriverType, Software, Flags, passLevels, passCount,
                                    SDKVersion, ppDevice, pFeatureLevel, ppImmediateContext);
    if (SUCCEEDED(hr) && pFeatureLevel && *pFeatureLevel >= D3D_FEATURE_LEVEL_10_1)
    {
        Log("  -> ok, feature level %s", LevelName(*pFeatureLevel));
        return hr;
    }

    D3D_FEATURE_LEVEL firstLevel = pFeatureLevel ? *pFeatureLevel : (D3D_FEATURE_LEVEL)0;
    Log("  initial result hr=0x%08X level=%s (<10_1), retrying with best adapter",
        (UINT)hr, pFeatureLevel ? LevelName(firstLevel) : "-");

    ReleaseDeviceObjects(ppDevice, ppImmediateContext);
    IDXGIAdapter *best = FindBestAdapter(merged, mergedCount);
    if (best)
    {
        hr = g_realCreateDevice(best, D3D_DRIVER_TYPE_UNKNOWN, nullptr, Flags, passLevels, passCount,
                                SDKVersion, ppDevice, pFeatureLevel, ppImmediateContext);
        best->Release();
        if (SUCCEEDED(hr) && pFeatureLevel && *pFeatureLevel >= D3D_FEATURE_LEVEL_10_1)
        {
            Log("  -> ok via best adapter, feature level %s", LevelName(*pFeatureLevel));
            return hr;
        }
        Log("  retry via best adapter still hr=0x%08X level=%s, falling back to WARP",
            (UINT)hr, pFeatureLevel ? LevelName(*pFeatureLevel) : "-");
    }

    ReleaseDeviceObjects(ppDevice, ppImmediateContext);
    hr = g_realCreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, Flags, passLevels, passCount,
                            SDKVersion, ppDevice, pFeatureLevel, ppImmediateContext);
    Log("  WARP fallback hr=0x%08X level=%s", (UINT)hr,
        pFeatureLevel ? LevelName(*pFeatureLevel) : "-");
    return hr;
}

extern "C" HRESULT WINAPI D3D11CreateDeviceAndSwapChain(
    IDXGIAdapter *pAdapter, D3D_DRIVER_TYPE DriverType, HMODULE Software, UINT Flags,
    const D3D_FEATURE_LEVEL *pFeatureLevels, UINT FeatureLevels, UINT SDKVersion,
    const DXGI_SWAP_CHAIN_DESC *pSwapChainDesc, IDXGISwapChain **ppSwapChain,
    ID3D11Device **ppDevice, D3D_FEATURE_LEVEL *pFeatureLevel,
    ID3D11DeviceContext **ppImmediateContext)
{
    EnsureInit();
    if (!g_realCreateDeviceAndSwapChain)
        return E_FAIL;

    D3D_FEATURE_LEVEL merged[kMaxLevels];
    UINT mergedCount = 0;
    const D3D_FEATURE_LEVEL *passLevels = pFeatureLevels;
    UINT passCount = FeatureLevels;
    if (pFeatureLevels != nullptr && FeatureLevels > 0)
    {
        MergeFeatureLevels(pFeatureLevels, FeatureLevels, merged, &mergedCount);
        passLevels = merged;
        passCount = mergedCount;
    }
    else
    {
        MergeFeatureLevels(nullptr, 0, merged, &mergedCount);
    }

    char lvBuf[256];
    FormatLevels(lvBuf, sizeof(lvBuf), passLevels, passCount);
    Log("D3D11CreateDeviceAndSwapChain(adapter=%p, driver=%d, flags=0x%X) requested=[%s]",
        (void *)pAdapter, (int)DriverType, Flags, lvBuf);

    HRESULT hr = g_realCreateDeviceAndSwapChain(
        pAdapter, DriverType, Software, Flags, passLevels, passCount, SDKVersion,
        pSwapChainDesc, ppSwapChain, ppDevice, pFeatureLevel, ppImmediateContext);
    if (SUCCEEDED(hr) && pFeatureLevel && *pFeatureLevel >= D3D_FEATURE_LEVEL_10_1)
    {
        Log("  -> ok, feature level %s", LevelName(*pFeatureLevel));
        return hr;
    }

    D3D_FEATURE_LEVEL firstLevel = pFeatureLevel ? *pFeatureLevel : (D3D_FEATURE_LEVEL)0;
    Log("  initial result hr=0x%08X level=%s (<10_1), retrying with best adapter",
        (UINT)hr, pFeatureLevel ? LevelName(firstLevel) : "-");

    ReleaseDeviceObjects(ppDevice, ppImmediateContext);
    if (ppSwapChain && *ppSwapChain)
    {
        (*ppSwapChain)->Release();
        *ppSwapChain = nullptr;
    }
    IDXGIAdapter *best = FindBestAdapter(merged, mergedCount);
    if (best)
    {
        hr = g_realCreateDeviceAndSwapChain(
            best, D3D_DRIVER_TYPE_UNKNOWN, nullptr, Flags, passLevels, passCount, SDKVersion,
            pSwapChainDesc, ppSwapChain, ppDevice, pFeatureLevel, ppImmediateContext);
        best->Release();
        if (SUCCEEDED(hr) && pFeatureLevel && *pFeatureLevel >= D3D_FEATURE_LEVEL_10_1)
        {
            Log("  -> ok via best adapter, feature level %s", LevelName(*pFeatureLevel));
            return hr;
        }
        Log("  retry via best adapter still hr=0x%08X level=%s, falling back to WARP",
            (UINT)hr, pFeatureLevel ? LevelName(*pFeatureLevel) : "-");
    }

    ReleaseDeviceObjects(ppDevice, ppImmediateContext);
    if (ppSwapChain && *ppSwapChain)
    {
        (*ppSwapChain)->Release();
        *ppSwapChain = nullptr;
    }
    hr = g_realCreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_WARP, nullptr, Flags, passLevels, passCount, SDKVersion,
        pSwapChainDesc, ppSwapChain, ppDevice, pFeatureLevel, ppImmediateContext);
    Log("  WARP fallback hr=0x%08X level=%s", (UINT)hr,
        pFeatureLevel ? LevelName(*pFeatureLevel) : "-");
    return hr;
}

// ======================= 其余导出的通用转发桩 =======================
// x64 统一 ABI：调用方将前 4 参放入寄存器、其余入栈，被调函数只读取其声明的参数。
// 固定传 10 个参数位对所有实际参数数 <= 10 的函数都安全（多余参数位被忽略）。
#define DEFINE_FORWARD_STUB(Name)                                                              \
    extern "C" void *Name(void *a1, void *a2, void *a3, void *a4, void *a5,                    \
                          void *a6, void *a7, void *a8, void *a9, void *a10)                   \
    {                                                                                          \
        static FARPROC real = nullptr;                                                         \
        if (!real)                                                                             \
            real = GetRealProc(#Name);                                                         \
        if (!real)                                                                             \
            return nullptr;                                                                    \
        typedef void *(*Fn)(void *, void *, void *, void *, void *, void *, void *, void *,    \
                            void *, void *);                                                   \
        return ((Fn)real)(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10);                            \
    }

DEFINE_FORWARD_STUB(CreateDirect3D11DeviceFromDXGIDevice)
DEFINE_FORWARD_STUB(CreateDirect3D11SurfaceFromDXGISurface)
DEFINE_FORWARD_STUB(D3D11CoreCreateDevice)
DEFINE_FORWARD_STUB(D3D11CoreCreateLayeredDevice)
DEFINE_FORWARD_STUB(D3D11CoreGetLayeredDeviceSize)
DEFINE_FORWARD_STUB(D3D11CoreRegisterLayers)
DEFINE_FORWARD_STUB(D3D11CreateDeviceForD3D12)
DEFINE_FORWARD_STUB(D3D11On12CreateDevice)
DEFINE_FORWARD_STUB(D3DKMTCloseAdapter)
DEFINE_FORWARD_STUB(D3DKMTCreateAllocation)
DEFINE_FORWARD_STUB(D3DKMTCreateContext)
DEFINE_FORWARD_STUB(D3DKMTCreateDevice)
DEFINE_FORWARD_STUB(D3DKMTCreateSynchronizationObject)
DEFINE_FORWARD_STUB(D3DKMTDestroyAllocation)
DEFINE_FORWARD_STUB(D3DKMTDestroyContext)
DEFINE_FORWARD_STUB(D3DKMTDestroyDevice)
DEFINE_FORWARD_STUB(D3DKMTDestroySynchronizationObject)
DEFINE_FORWARD_STUB(D3DKMTEscape)
DEFINE_FORWARD_STUB(D3DKMTGetContextSchedulingPriority)
DEFINE_FORWARD_STUB(D3DKMTGetDeviceState)
DEFINE_FORWARD_STUB(D3DKMTGetDisplayModeList)
DEFINE_FORWARD_STUB(D3DKMTGetMultisampleMethodList)
DEFINE_FORWARD_STUB(D3DKMTGetRuntimeData)
DEFINE_FORWARD_STUB(D3DKMTGetSharedPrimaryHandle)
DEFINE_FORWARD_STUB(D3DKMTLock)
DEFINE_FORWARD_STUB(D3DKMTOpenAdapterFromHdc)
DEFINE_FORWARD_STUB(D3DKMTOpenResource)
DEFINE_FORWARD_STUB(D3DKMTPresent)
DEFINE_FORWARD_STUB(D3DKMTQueryAdapterInfo)
DEFINE_FORWARD_STUB(D3DKMTQueryAllocationResidency)
DEFINE_FORWARD_STUB(D3DKMTQueryResourceInfo)
DEFINE_FORWARD_STUB(D3DKMTRender)
DEFINE_FORWARD_STUB(D3DKMTSetAllocationPriority)
DEFINE_FORWARD_STUB(D3DKMTSetContextSchedulingPriority)
DEFINE_FORWARD_STUB(D3DKMTSetDisplayMode)
DEFINE_FORWARD_STUB(D3DKMTSetDisplayPrivateDriverFormat)
DEFINE_FORWARD_STUB(D3DKMTSetGammaRamp)
DEFINE_FORWARD_STUB(D3DKMTSetVidPnSourceOwner)
DEFINE_FORWARD_STUB(D3DKMTSignalSynchronizationObject)
DEFINE_FORWARD_STUB(D3DKMTUnlock)
DEFINE_FORWARD_STUB(D3DKMTWaitForSynchronizationObject)
DEFINE_FORWARD_STUB(D3DKMTWaitForVerticalBlankEvent)
DEFINE_FORWARD_STUB(D3DPerformance_BeginEvent)
DEFINE_FORWARD_STUB(D3DPerformance_EndEvent)
DEFINE_FORWARD_STUB(D3DPerformance_GetStatus)
DEFINE_FORWARD_STUB(D3DPerformance_SetMarker)
DEFINE_FORWARD_STUB(EnableFeatureLevelUpgrade)
DEFINE_FORWARD_STUB(OpenAdapter10)
DEFINE_FORWARD_STUB(OpenAdapter10_2)

// DllMain 不做重活（避免 loader lock），全部按需懒初始化
BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID)
{
    (void)reason;
    return TRUE;
}
