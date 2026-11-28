// d3d11.dll 代理 v1.2：强制 D3D11 feature level >= 10.1，并在设备/交换链创建失败时逐级回退
//
// 用途：修复 Scrap Mechanic 启动报错
//   "DirectX feature level 10.1 or higher is required"
// 以及渲染设备创建失败（D3D11CreateDeviceAndSwapChain 返回 0x887A0004 等）。
//
// 原理：放置于游戏目录，游戏启动时优先加载本 DLL：
//   1) 把 feature level 请求合并为 {11_0, 10_1, 10_0, 9_3, ...} 超集；
//   2) 失败时按阶梯重试：调用方参数 → 系统枚举的最佳适配器 → 降级交换链参数
//      → 默认硬件设备 → WARP（软件渲染）；
//   3) 不再静态依赖游戏目录里的 dxgi.dll，改为全路径加载 System32\dxgi.dll，
//      避免被 DXVK 等转发层劫持后把外部适配器对象喂给系统 d3d11
//      （这种混合栈的典型症状就是 DXGI_ERROR_UNSUPPORTED / 崩溃）；
//   4) 全过程写入 dxhook.log：加载标记、模块来源、适配器清单、调用方原始与合并后的
//      feature level、交换链参数、每一次尝试的 HRESULT 与结论。
//   其余 49 个导出为通用转发桩（x64 统一 ABI，10 参数位安全转发）。

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <algorithm>

static const char *kVersion = "1.2";

// ======================= 日志 =======================
static wchar_t g_logPath[MAX_PATH];
static wchar_t g_selfPath[MAX_PATH];
static std::mutex g_logMutex;

static void WideToAnsi(const wchar_t *src, char *dst, size_t cap)
{
    if (!dst || cap == 0)
        return;
    dst[0] = 0;
    if (!src || !src[0])
        return;
    if (WideCharToMultiByte(CP_ACP, 0, src, -1, dst, (int)cap, nullptr, nullptr) == 0)
        dst[0] = 0;
}

// 由模块文件路径推出日志路径（<模块目录>\dxhook.log）
static void SetLogPathFromModule(const wchar_t *moduleFile)
{
    wchar_t tmp[MAX_PATH];
    if (!moduleFile || !moduleFile[0])
        return;
    wcsncpy_s(tmp, moduleFile, _TRUNCATE);
    wchar_t *slash = wcsrchr(tmp, L'\\');
    if (!slash)
        return;
    *slash = 0;
    swprintf_s(g_logPath, MAX_PATH, L"%s\\dxhook.log", tmp);
}

// DllMain 里不能进 CRT、不能加锁，只用裸 Win32 追加一行
static void RawLog(const char *text)
{
    if (g_logPath[0] == 0 || !text)
        return;
    HANDLE h = CreateFileW(g_logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return;
    SetFilePointer(h, 0, nullptr, FILE_END);
    DWORD written = 0;
    WriteFile(h, text, (DWORD)lstrlenA(text), &written, nullptr);
    WriteFile(h, "\r\n", 2, &written, nullptr);
    CloseHandle(h);
}

static void RawLogStamp(const char *text)
{
    SYSTEMTIME st;
    char line[1024];
    GetLocalTime(&st);
    _snprintf_s(line, sizeof(line), _TRUNCATE, "[%04u-%02u-%02u %02u:%02u:%02u] %s",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, text);
    RawLog(line);
}

static void Log(const char *fmt, ...)
{
    if (g_logPath[0] == 0 || !fmt)
        return;
    char buf[2048];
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

// ======================= 错误码 / 级别名 =======================
static const char *HrName(HRESULT hr)
{
    switch ((UINT)hr)
    {
    case 0x00000000: return "S_OK";
    case 0x887A0001: return "DXGI_ERROR_INVALID_CALL";
    case 0x887A0002: return "DXGI_ERROR_NOT_FOUND";
    case 0x887A0004: return "DXGI_ERROR_UNSUPPORTED";
    case 0x887A0005: return "DXGI_ERROR_DEVICE_REMOVED";
    case 0x887A0006: return "DXGI_ERROR_DEVICE_HUNG";
    case 0x887A0007: return "DXGI_ERROR_DEVICE_RESET";
    case 0x887A0020: return "DXGI_ERROR_DRIVER_INTERNAL_ERROR";
    case 0x887A0022: return "DXGI_ERROR_NOT_CURRENTLY_AVAILABLE";
    case 0x80070057: return "E_INVALIDARG";
    case 0x80070005: return "E_ACCESSDENIED";
    case 0x8007000E: return "E_OUTOFMEMORY";
    case 0x80004005: return "E_FAIL";
    case 0x80004001: return "E_NOTIMPL";
    default:         return "";
    }
}

static void LogHr(const char *label, HRESULT hr)
{
    const char *n = HrName(hr);
    if (n[0])
        Log("  %s: hr=0x%08X (%s)", label, (UINT)hr, n);
    else
        Log("  %s: hr=0x%08X", label, (UINT)hr);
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
    if (cap == 0)
        return;
    out[0] = 0;
    for (UINT i = 0; i < count; i++)
    {
        char tmp[16];
        // 4 参数形式（带 _TRUNCATE）：缓冲区不足时截断而非返回 -1 并清空缓冲
        _snprintf_s(tmp, sizeof(tmp), _TRUNCATE, "%s%s", i ? "," : "", LevelName(lv[i]));
        if (strlen(out) + strlen(tmp) + 1 >= cap)
            break;
        strcat_s(out, cap, tmp);
    }
}

static void LogLevels(const char *label, const D3D_FEATURE_LEVEL *lv, UINT count)
{
    if (!lv || count == 0)
    {
        Log("  %s: (null/empty -> D3D11 default)", label);
        return;
    }
    char buf[256];
    FormatLevels(buf, sizeof(buf), lv, count);
    Log("  %s: [%s]", label, buf);
}

static const char *LevelText(const D3D_FEATURE_LEVEL *pOut)
{
    return pOut ? LevelName(*pOut) : "(not requested)";
}

// ======================= 真实系统模块 =======================
typedef HRESULT(WINAPI *PFN_D3D11CreateDevice)(
    IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
    const D3D_FEATURE_LEVEL *, UINT, UINT,
    ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

typedef HRESULT(WINAPI *PFN_D3D11CreateDeviceAndSwapChain)(
    IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
    const D3D_FEATURE_LEVEL *, UINT, UINT,
    const DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **,
    ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

typedef HRESULT(WINAPI *PFN_CreateDXGIFactory1)(REFIID, void **);

static HMODULE g_realD3D11 = nullptr;
static HMODULE g_realDxgi = nullptr;
static PFN_D3D11CreateDevice g_realCreateDevice = nullptr;
static PFN_D3D11CreateDeviceAndSwapChain g_realCreateDeviceAndSwapChain = nullptr;
static PFN_CreateDXGIFactory1 g_createFactory1 = nullptr;

static HMODULE LoadSystemModule(const wchar_t *fileName)
{
    wchar_t sysDir[MAX_PATH];
    if (GetSystemDirectoryW(sysDir, MAX_PATH) == 0)
        return nullptr;
    wchar_t path[MAX_PATH];
    swprintf_s(path, MAX_PATH, L"%s\\%s", sysDir, fileName);
    // 必须用 System32 完整路径：裸文件名会命中游戏目录里同名的
    // 代理自身或第三方转发层（DXVK 的 dxgi.dll），导致递归或混合栈。
    return LoadLibraryExW(path, nullptr, 0);
}

static void LogModuleOf(const char *name)
{
    wchar_t wn[64];
    MultiByteToWideChar(CP_ACP, 0, name, -1, wn, 64);
    HMODULE m = GetModuleHandleW(wn);
    if (!m)
    {
        Log("  loaded %-12s: (not loaded)", name);
        return;
    }
    wchar_t p[MAX_PATH];
    if (GetModuleFileNameW(m, p, MAX_PATH) == 0)
        p[0] = 0;
    char a[MAX_PATH * 2];
    WideToAnsi(p, a, sizeof(a));
    Log("  loaded %-12s: %s", name, a);
}

// 游戏目录里若残留第三方图形转发层，会劫持同名系统 DLL，必须显式报出来
static void LogShadowingFiles()
{
    static const wchar_t *kNames[] = {L"dxgi.dll", L"d3d10core.dll", L"d3d9.dll", L"d3d12.dll"};
    wchar_t dir[MAX_PATH];
    wcsncpy_s(dir, g_selfPath, _TRUNCATE);
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (!slash)
        return;
    *slash = 0;
    for (const wchar_t *n : kNames)
    {
        wchar_t p[MAX_PATH];
        swprintf_s(p, MAX_PATH, L"%s\\%s", dir, n);
        if (GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES)
            continue;
        char an[MAX_PATH * 2];
        WideToAnsi(p, an, sizeof(an));
        Log("  WARNING: local copy shadows system DLL: %s", an);
        Log("  WARNING:   this usually comes from DXVK or another translation layer;");
        Log("  WARNING:   mixing it with the system d3d11 gives DXGI_ERROR_UNSUPPORTED or crashes;");
        Log("  WARNING:   remove it when using this proxy.");
    }
}

// 其余导出的真实地址（首次使用时解析）
static void EnsureInit();

static FARPROC GetRealProc(const char *name)
{
    EnsureInit();
    if (!g_realD3D11)
        return nullptr;
    return GetProcAddress(g_realD3D11, name);
}

// ======================= 适配器探测 =======================
static bool SafeGetAdapterDesc(IDXGIAdapter *adapter, DXGI_ADAPTER_DESC *desc)
{
    if (!adapter || !desc)
        return false;
    BOOL ok = FALSE;
    // 调用方传入的适配器可能来自被劫持的 dxgi.dll（DXVK），其对象不是系统适配器，
    // 直接调用其虚函数会崩溃。用 SEH 兜住，既保证存活又能据此判定"外部对象"。
    __try
    {
        ok = SUCCEEDED(adapter->GetDesc(desc)) ? TRUE : FALSE;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        ok = FALSE;
    }
    return ok != FALSE;
}

static IDXGIFactory1 *CreateSystemFactory()
{
    if (!g_createFactory1)
        return nullptr;
    IDXGIFactory1 *factory = nullptr;
    HRESULT hr = g_createFactory1(__uuidof(IDXGIFactory1), (void **)&factory);
    if (FAILED(hr))
    {
        Log("  CreateDXGIFactory1 failed hr=0x%08X(%s)", (UINT)hr, HrName(hr));
        return nullptr;
    }
    return factory;
}

static UINT CountAdapterOutputs(IDXGIAdapter1 *adapter)
{
    UINT n = 0;
    for (UINT i = 0;; i++)
    {
        IDXGIOutput *out = nullptr;
        HRESULT hr = adapter->EnumOutputs(i, &out);
        if (hr == DXGI_ERROR_NOT_FOUND)
            break;
        if (FAILED(hr))
            break;
        n++;
        if (out)
            out->Release();
    }
    return n;
}

// 判定调用方传入的适配器是否为系统 DXGI 适配器，并把信息写进日志。
// 返回 false 表示不能把它转给系统 d3d11（必须先换成系统枚举出的适配器）。
static bool LogCallerAdapter(IDXGIAdapter *adapter)
{
    if (!adapter)
    {
        Log("  caller adapter: (null -> default adapter)");
        return true;
    }

    DXGI_ADAPTER_DESC d = {};
    if (!SafeGetAdapterDesc(adapter, &d))
    {
        Log("  caller adapter: %p -> GetDesc FAILED", (void *)adapter);
        Log("  WARNING: caller adapter is not a system DXGI object");
        Log("  WARNING:   (dxgi.dll is probably replaced by DXVK or a similar layer).");
        Log("  WARNING: ignored it and will use a system-enumerated adapter instead.");
        return false;
    }

    char name[256];
    WideToAnsi(d.Description, name, sizeof(name));
    Log("  caller adapter: %p '%s' vendor=0x%04X device=0x%04X vram=%lluMB luid=%08lX:%08lX",
        (void *)adapter, name, d.VendorId, d.DeviceId,
        (unsigned long long)(d.DedicatedVideoMemory / (1024 * 1024)),
        (unsigned long)d.AdapterLuid.HighPart, (unsigned long)d.AdapterLuid.LowPart);

    IDXGIFactory1 *factory = CreateSystemFactory();
    if (!factory)
        return true;

    bool found = false;
    for (UINT i = 0;; i++)
    {
        IDXGIAdapter1 *sys = nullptr;
        if (factory->EnumAdapters1(i, &sys) == DXGI_ERROR_NOT_FOUND)
            break;
        if (!sys)
            break;
        DXGI_ADAPTER_DESC1 sd = {};
        if (SUCCEEDED(sys->GetDesc1(&sd)) &&
            sd.AdapterLuid.HighPart == d.AdapterLuid.HighPart &&
            sd.AdapterLuid.LowPart == d.AdapterLuid.LowPart)
            found = true;
        sys->Release();
        if (found)
            break;
    }
    factory->Release();

    if (!found)
    {
        Log("  WARNING: caller adapter LUID is not in the system adapter list (foreign DXGI).");
        Log("  WARNING: ignored it and will use a system-enumerated adapter instead.");
    }
    return found;
}

static void LogAdapterInventory()
{
    IDXGIFactory1 *factory = CreateSystemFactory();
    if (!factory)
    {
        Log("  adapter inventory: unavailable");
        return;
    }
    Log("  ---- system DXGI adapters ----");
    for (UINT i = 0;; i++)
    {
        IDXGIAdapter1 *adapter = nullptr;
        HRESULT hr = factory->EnumAdapters1(i, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND)
            break;
        if (FAILED(hr))
        {
            Log("  EnumAdapters1(%u) failed hr=0x%08X", i, (UINT)hr);
            break;
        }
        DXGI_ADAPTER_DESC1 d = {};
        if (SUCCEEDED(adapter->GetDesc1(&d)))
        {
            char name[256];
            WideToAnsi(d.Description, name, sizeof(name));
            Log("  [%u] '%s' vendor=0x%04X device=0x%04X subsys=0x%08X rev=%u",
                i, name, d.VendorId, d.DeviceId, d.SubSysId, d.Revision);
            Log("      vram=%lluMB shared=%lluMB flags=0x%X outputs=%u luid=%08lX:%08lX",
                (unsigned long long)(d.DedicatedVideoMemory / (1024 * 1024)),
                (unsigned long long)(d.SharedSystemMemory / (1024 * 1024)),
                d.Flags, CountAdapterOutputs(adapter),
                (unsigned long)d.AdapterLuid.HighPart, (unsigned long)d.AdapterLuid.LowPart);
        }
        adapter->Release();
    }
    factory->Release();
}

// ======================= 懒初始化 =======================
static void EnsureInit()
{
    static std::once_flag once;
    std::call_once(once, []() {
        if (g_selfPath[0] == 0)
        {
            wchar_t p[MAX_PATH];
            if (GetModuleFileNameW(GetModuleHandleW(L"d3d11.dll"), p, MAX_PATH) > 0)
                wcsncpy_s(g_selfPath, p, _TRUNCATE);
        }
        if (g_logPath[0] == 0)
            SetLogPathFromModule(g_selfPath);

        Log("==== proxy d3d11.dll v%s : first API call ====", kVersion);
        char selfA[MAX_PATH * 2];
        WideToAnsi(g_selfPath, selfA, sizeof(selfA));
        Log("  proxy module : %s (pid=%lu)", selfA, GetCurrentProcessId());

        wchar_t exe[MAX_PATH];
        if (GetModuleFileNameW(nullptr, exe, MAX_PATH) > 0)
        {
            char exeA[MAX_PATH * 2];
            WideToAnsi(exe, exeA, sizeof(exeA));
            Log("  host process : %s", exeA);
        }

        // 实际生效的模块来源（游戏目录优先于 System32，可据此判断是否被劫持）
        LogModuleOf("d3d11.dll");
        LogModuleOf("dxgi.dll");
        LogShadowingFiles();

        g_realD3D11 = LoadSystemModule(L"d3d11.dll");
        if (g_realD3D11)
        {
            g_realCreateDevice = (PFN_D3D11CreateDevice)GetProcAddress(g_realD3D11, "D3D11CreateDevice");
            g_realCreateDeviceAndSwapChain = (PFN_D3D11CreateDeviceAndSwapChain)GetProcAddress(
                g_realD3D11, "D3D11CreateDeviceAndSwapChain");
        }
        if (!g_realCreateDevice || !g_realCreateDeviceAndSwapChain)
            Log("  FATAL: cannot resolve real D3D11CreateDevice* (module=%p, err=%lu)",
                (void *)g_realD3D11, GetLastError());

        g_realDxgi = LoadSystemModule(L"dxgi.dll");
        if (g_realDxgi)
            g_createFactory1 = (PFN_CreateDXGIFactory1)GetProcAddress(g_realDxgi, "CreateDXGIFactory1");
        if (!g_createFactory1)
            Log("  WARNING: cannot resolve CreateDXGIFactory1 from System32\\dxgi.dll (err=%lu)",
                GetLastError());

        LogAdapterInventory();
        Log("==== init done ====");
    });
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

static void ReleaseSwapChain(IDXGISwapChain **ppSwap)
{
    if (ppSwap && *ppSwap)
    {
        (*ppSwap)->Release();
        *ppSwap = nullptr;
    }
}

// 结果是否可接受：创建成功，且调用方未索取级别（pOut==nullptr）或索取到的级别 >= 10_1。
// 注意 pFeatureLevel 允许为 nullptr，此时无法校验级别，只要创建成功即视为通过。
static bool Acceptable(HRESULT hr, const D3D_FEATURE_LEVEL *pOut)
{
    return SUCCEEDED(hr) && (pOut == nullptr || *pOut >= D3D_FEATURE_LEVEL_10_1);
}

// 枚举全部系统适配器，探测可达到的最高 feature level，返回最佳适配器（已 AddRef）
static IDXGIAdapter *FindBestAdapter(const D3D_FEATURE_LEVEL *levels, UINT count, UINT flags)
{
    IDXGIFactory1 *factory = CreateSystemFactory();
    if (!factory)
        return nullptr;

    IDXGIAdapter *best = nullptr;
    D3D_FEATURE_LEVEL bestLevel = D3D_FEATURE_LEVEL_9_1;

    Log("  probing adapters:");
    for (UINT i = 0;; i++)
    {
        IDXGIAdapter1 *adapter = nullptr;
        HRESULT hr = factory->EnumAdapters1(i, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND)
            break;
        if (FAILED(hr))
            continue;

        DXGI_ADAPTER_DESC1 desc = {};
        adapter->GetDesc1(&desc);
        char descA[256] = "?";
        WideToAnsi(desc.Description, descA, sizeof(descA));

        D3D_FEATURE_LEVEL outLevel = D3D_FEATURE_LEVEL_9_1;
        ID3D11Device *probe = nullptr;
        ID3D11DeviceContext *ctx = nullptr;
        HRESULT h = g_realCreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags,
                                       levels, count, D3D11_SDK_VERSION, &probe, &outLevel, &ctx);
        if (SUCCEEDED(h))
        {
            Log("    [%u] '%s' -> %s", i, descA, LevelName(outLevel));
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
            Log("    [%u] '%s' probe failed hr=0x%08X(%s)", i, descA, (UINT)h, HrName(h));
        }
        if (probe)
            probe->Release();
        if (ctx)
            ctx->Release();
        adapter->Release();
    }
    factory->Release();

    if (best)
        Log("  best adapter -> feature level %s", LevelName(bestLevel));
    else
        Log("  best adapter -> none (no adapter could create a device)");
    return best;
}

// ======================= 交换链参数降级 =======================
enum
{
    kFixSamples = 0x01,
    kFixEffect = 0x02,
    kFixWindowed = 0x04,
    kFixBufferCount = 0x08,
    kFixFormat = 0x10,
    kFixFlags = 0x20,
};

// 把调用方的交换链描述降级为兼容性最好的组合；返回被改动项的位掩码
static UINT SanitizeSwapChainDesc(DXGI_SWAP_CHAIN_DESC *d)
{
    if (!d)
        return 0;
    UINT changes = 0;

    if (d->SampleDesc.Count != 1 || d->SampleDesc.Quality != 0)
    {
        d->SampleDesc.Count = 1;
        d->SampleDesc.Quality = 0;
        changes |= kFixSamples;
    }

    // FLIP_SEQUENTIAL(3) / FLIP_DISCARD(4) 对 BufferCount 与描述要求更严，
    // 退回 Blt 模型（DISCARD/SEQUENTIAL）兼容性最好。
    if ((UINT)d->SwapEffect >= 3)
    {
        d->SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        changes |= kFixEffect;
    }
    if (d->BufferCount < 1)
    {
        d->BufferCount = 1;
        changes |= kFixBufferCount;
    }

    // 独占全屏要求显示模式受支持，老笔记本面板/外接屏常直接返回 UNSUPPORTED；
    // 先建窗口化交换链，游戏之后仍可自行切换全屏。
    if (!d->Windowed)
    {
        d->Windowed = TRUE;
        changes |= kFixWindowed;
    }

    if (d->BufferDesc.Format == DXGI_FORMAT_UNKNOWN)
    {
        d->BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        changes |= kFixFormat;
    }

    if (d->Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH)
    {
        d->Flags &= ~DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
        changes |= kFixFlags;
    }
    return changes;
}

static void LogSwapChainDesc(const char *label, const DXGI_SWAP_CHAIN_DESC *d, UINT changes)
{
    if (!d)
    {
        Log("  %s: (null)", label);
        return;
    }
    Log("  %s: fmt=%u size=%ux%u count=%u usage=0x%X effect=%u samples=%u/%u windowed=%d flags=0x%X hwnd=%p",
        label, (UINT)d->BufferDesc.Format, d->BufferDesc.Width, d->BufferDesc.Height,
        d->BufferCount, d->BufferUsage, (UINT)d->SwapEffect,
        d->SampleDesc.Count, d->SampleDesc.Quality, (int)d->Windowed, d->Flags,
        (void *)d->OutputWindow);
    if (changes)
    {
        char flagsText[128] = "";
        if (changes & kFixSamples)
            strcat_s(flagsText, "samples ");
        if (changes & kFixEffect)
            strcat_s(flagsText, "effect ");
        if (changes & kFixWindowed)
            strcat_s(flagsText, "windowed ");
        if (changes & kFixBufferCount)
            strcat_s(flagsText, "buffercount ");
        if (changes & kFixFormat)
            strcat_s(flagsText, "format ");
        if (changes & kFixFlags)
            strcat_s(flagsText, "flags ");
        Log("  %s -> degraded (%s)", label, flagsText);
    }
}

// ======================= 单次尝试 =======================
static HRESULT TryCreateDevice(const char *tag, IDXGIAdapter *adapter, D3D_DRIVER_TYPE driver,
                               HMODULE software, UINT flags, const D3D_FEATURE_LEVEL *levels,
                               UINT levelCount, UINT sdkVersion, ID3D11Device **ppDevice,
                               D3D_FEATURE_LEVEL *pFeatureLevel, ID3D11DeviceContext **ppContext)
{
    HRESULT hr = g_realCreateDevice(adapter, driver, software, flags, levels, levelCount,
                                    sdkVersion, ppDevice, pFeatureLevel, ppContext);
    Log("  [%s] adapter=%p driver=%d -> hr=0x%08X(%s) level=%s",
        tag, (void *)adapter, (int)driver, (UINT)hr, HrName(hr), LevelText(pFeatureLevel));
    return hr;
}

static HRESULT TryCreateDeviceAndSwapChain(
    const char *tag, IDXGIAdapter *adapter, D3D_DRIVER_TYPE driver, HMODULE software, UINT flags,
    const D3D_FEATURE_LEVEL *levels, UINT levelCount, UINT sdkVersion,
    const DXGI_SWAP_CHAIN_DESC *desc, IDXGISwapChain **ppSwapChain, ID3D11Device **ppDevice,
    D3D_FEATURE_LEVEL *pFeatureLevel, ID3D11DeviceContext **ppContext)
{
    HRESULT hr = g_realCreateDeviceAndSwapChain(adapter, driver, software, flags, levels, levelCount,
                                                sdkVersion, desc, ppSwapChain, ppDevice,
                                                pFeatureLevel, ppContext);
    Log("  [%s] adapter=%p driver=%d -> hr=0x%08X(%s) level=%s",
        tag, (void *)adapter, (int)driver, (UINT)hr, HrName(hr), LevelText(pFeatureLevel));
    return hr;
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

    // 一律把请求数组替换为合并后的超集（含 11_0/10_1/10_0...）。
    // 调用方未指定级别时 D3D11 的默认数组与本合并数组等价，故行为不变。
    D3D_FEATURE_LEVEL merged[kMaxLevels];
    UINT mergedCount = 0;
    MergeFeatureLevels(pFeatureLevels, FeatureLevels, merged, &mergedCount);

    Log("D3D11CreateDevice(adapter=%p, driver=%d, flags=0x%X, sdk=%u)",
        (void *)pAdapter, (int)DriverType, Flags, SDKVersion);
    LogLevels("caller levels", pFeatureLevels, pFeatureLevels ? FeatureLevels : 0);
    LogLevels("merged levels", merged, mergedCount);

    const bool adapterTrusted = LogCallerAdapter(pAdapter);
    HRESULT lastHr = E_FAIL;

    if (adapterTrusted)
    {
        lastHr = TryCreateDevice("caller-params", pAdapter, DriverType, Software, Flags, merged,
                                 mergedCount, SDKVersion, ppDevice, pFeatureLevel,
                                 ppImmediateContext);
        if (Acceptable(lastHr, pFeatureLevel))
        {
            Log("  RESULT: ok via caller-params, level=%s", LevelText(pFeatureLevel));
            return lastHr;
        }
        ReleaseDeviceObjects(ppDevice, ppImmediateContext);
    }

    IDXGIAdapter *best = FindBestAdapter(merged, mergedCount, Flags);
    if (best)
    {
        lastHr = TryCreateDevice("best-adapter", best, D3D_DRIVER_TYPE_UNKNOWN, nullptr, Flags,
                                 merged, mergedCount, SDKVersion, ppDevice, pFeatureLevel,
                                 ppImmediateContext);
        best->Release();
        if (Acceptable(lastHr, pFeatureLevel))
        {
            Log("  RESULT: ok via best-adapter, level=%s", LevelText(pFeatureLevel));
            return lastHr;
        }
        ReleaseDeviceObjects(ppDevice, ppImmediateContext);
    }

    if (DriverType != D3D_DRIVER_TYPE_HARDWARE || pAdapter != nullptr)
    {
        lastHr = TryCreateDevice("default-hardware", nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                 Flags, merged, mergedCount, SDKVersion, ppDevice, pFeatureLevel,
                                 ppImmediateContext);
        if (Acceptable(lastHr, pFeatureLevel))
        {
            Log("  RESULT: ok via default-hardware, level=%s", LevelText(pFeatureLevel));
            return lastHr;
        }
        ReleaseDeviceObjects(ppDevice, ppImmediateContext);
    }

    if (DriverType == D3D_DRIVER_TYPE_WARP)
    {
        Log("  RESULT: FAILED (caller already requested WARP)");
        return lastHr;
    }

    lastHr = TryCreateDevice("warp", nullptr, D3D_DRIVER_TYPE_WARP, nullptr, Flags, merged,
                             mergedCount, SDKVersion, ppDevice, pFeatureLevel, ppImmediateContext);
    if (Acceptable(lastHr, pFeatureLevel))
        Log("  RESULT: ok via WARP(software), level=%s (hardware paths unavailable, expect low fps)",
            LevelText(pFeatureLevel));
    else
        Log("  RESULT: FAILED on every path (caller / best adapter / default hardware / WARP)");
    return lastHr;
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
    MergeFeatureLevels(pFeatureLevels, FeatureLevels, merged, &mergedCount);

    Log("D3D11CreateDeviceAndSwapChain(adapter=%p, driver=%d, flags=0x%X, sdk=%u)",
        (void *)pAdapter, (int)DriverType, Flags, SDKVersion);
    LogLevels("caller levels", pFeatureLevels, pFeatureLevels ? FeatureLevels : 0);
    LogLevels("merged levels", merged, mergedCount);
    LogSwapChainDesc("swapchain", pSwapChainDesc, 0);

    const bool adapterTrusted = LogCallerAdapter(pAdapter);
    HRESULT lastHr = E_FAIL;

    if (adapterTrusted)
    {
        lastHr = TryCreateDeviceAndSwapChain(
            "caller-params", pAdapter, DriverType, Software, Flags, merged, mergedCount, SDKVersion,
            pSwapChainDesc, ppSwapChain, ppDevice, pFeatureLevel, ppImmediateContext);
        if (Acceptable(lastHr, pFeatureLevel))
        {
            Log("  RESULT: ok via caller-params, level=%s", LevelText(pFeatureLevel));
            return lastHr;
        }
        ReleaseDeviceObjects(ppDevice, ppImmediateContext);
        ReleaseSwapChain(ppSwapChain);
    }

    // 降级交换链参数（采样/翻转模型/全屏/格式），只在原描述不兼容时使用
    DXGI_SWAP_CHAIN_DESC saneDesc = {};
    bool hasSaneDesc = false;
    if (pSwapChainDesc)
    {
        saneDesc = *pSwapChainDesc;
        const UINT saneChanges = SanitizeSwapChainDesc(&saneDesc);
        hasSaneDesc = saneChanges != 0;
        if (hasSaneDesc)
            LogSwapChainDesc("swapchain(degraded)", &saneDesc, saneChanges);
    }

    IDXGIAdapter *best = FindBestAdapter(merged, mergedCount, Flags);
    if (best)
    {
        lastHr = TryCreateDeviceAndSwapChain(
            "best-adapter", best, D3D_DRIVER_TYPE_UNKNOWN, nullptr, Flags, merged, mergedCount,
            SDKVersion, pSwapChainDesc, ppSwapChain, ppDevice, pFeatureLevel, ppImmediateContext);
        if (Acceptable(lastHr, pFeatureLevel))
        {
            best->Release();
            Log("  RESULT: ok via best-adapter, level=%s", LevelText(pFeatureLevel));
            return lastHr;
        }
        ReleaseDeviceObjects(ppDevice, ppImmediateContext);
        ReleaseSwapChain(ppSwapChain);

        if (hasSaneDesc)
        {
            lastHr = TryCreateDeviceAndSwapChain(
                "best-adapter+degraded-desc", best, D3D_DRIVER_TYPE_UNKNOWN, nullptr, Flags, merged,
                mergedCount, SDKVersion, &saneDesc, ppSwapChain, ppDevice, pFeatureLevel,
                ppImmediateContext);
            if (Acceptable(lastHr, pFeatureLevel))
            {
                best->Release();
                Log("  RESULT: ok via best-adapter + degraded swapchain, level=%s",
                    LevelText(pFeatureLevel));
                return lastHr;
            }
            ReleaseDeviceObjects(ppDevice, ppImmediateContext);
            ReleaseSwapChain(ppSwapChain);
        }
        best->Release();
    }

    if (hasSaneDesc && (DriverType != D3D_DRIVER_TYPE_HARDWARE || pAdapter != nullptr))
    {
        lastHr = TryCreateDeviceAndSwapChain(
            "default-hardware+degraded-desc", nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, Flags,
            merged, mergedCount, SDKVersion, &saneDesc, ppSwapChain, ppDevice, pFeatureLevel,
            ppImmediateContext);
        if (Acceptable(lastHr, pFeatureLevel))
        {
            Log("  RESULT: ok via default-hardware + degraded swapchain, level=%s",
                LevelText(pFeatureLevel));
            return lastHr;
        }
        ReleaseDeviceObjects(ppDevice, ppImmediateContext);
        ReleaseSwapChain(ppSwapChain);
    }

    if (DriverType != D3D_DRIVER_TYPE_WARP)
    {
        lastHr = TryCreateDeviceAndSwapChain(
            "warp", nullptr, D3D_DRIVER_TYPE_WARP, nullptr, Flags, merged, mergedCount, SDKVersion,
            hasSaneDesc ? &saneDesc : pSwapChainDesc, ppSwapChain, ppDevice, pFeatureLevel,
            ppImmediateContext);
        if (Acceptable(lastHr, pFeatureLevel))
            Log("  RESULT: ok via WARP(software), level=%s (hardware paths unavailable, expect low fps)",
                LevelText(pFeatureLevel));
        else
            Log("  RESULT: FAILED on every path (caller / best adapter / degraded swapchain / WARP)");
        return lastHr;
    }

    Log("  RESULT: FAILED (caller already requested WARP)");
    return lastHr;
}

// ======================= 其余导出的通用转发桩 =======================
// x64 统一 ABI：调用方将前 4 参放入寄存器、其余入栈，被调函数只读取其声明的参数。
// 固定传 10 个参数位对所有实际参数数 <= 10 的函数都安全（多余参数位被忽略）。
#define DEFINE_FORWARD_STUB(Name)                                                              \
    extern "C" void *Name(void *a1, void *a2, void *a3, void *a4, void *a5,                    \
                          void *a6, void *a7, void *a8, void *a9, void *a10)                   \
    {                                                                                          \
        static std::once_flag once;                                                            \
        static FARPROC real = nullptr;                                                         \
        std::call_once(once, []() { real = GetRealProc(#Name); });                             \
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
DEFINE_FORWARD_STUB(D3DKMTPresent)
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

// DllMain：只做"加载标记"这一步裸 Win32 写文件，其余全部按需懒初始化。
// 有了这行标记，才能区分"代理没被加载"与"加载了但调用失败"。
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(instance);
        wchar_t path[MAX_PATH];
        if (GetModuleFileNameW(instance, path, MAX_PATH) > 0)
        {
            wcsncpy_s(g_selfPath, path, _TRUNCATE);
            SetLogPathFromModule(g_selfPath);
            char ansiPath[MAX_PATH * 2];
            WideToAnsi(g_selfPath, ansiPath, sizeof(ansiPath));
            char line[1024];
            _snprintf_s(line, sizeof(line), _TRUNCATE,
                        "===== proxy d3d11.dll v%s loaded: pid=%lu =====", kVersion,
                        GetCurrentProcessId());
            RawLogStamp(line);
            _snprintf_s(line, sizeof(line), _TRUNCATE, "      module path: %s", ansiPath);
            RawLog(line);
        }
    }
    else if (reason == DLL_PROCESS_DETACH && reserved == nullptr)
    {
        // reserved != nullptr 表示进程正在退出，此时不做任何文件 IO，避免拖慢退出
        RawLogStamp("===== proxy d3d11.dll unloaded (FreeLibrary) =====");
    }
    return TRUE;
}
