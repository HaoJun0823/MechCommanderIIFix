// MC2Hook.asi — 原型#1：inline hook sub_5C9E70，阻断 DirectDraw 独占全屏
// 非官方个人作品，未获游戏官方授权；禁止商业使用。
// ============================================================================
// 目标：Mc2Rel_Crack.exe（明文构建，ImageBase 0x00400000）
// 原理：sub_5C9E70 是 IDirectDraw7::SetCooperativeLevel 的封装：
//         int __stdcall sub_5C9E70(void* pDD, HWND hwnd, DWORD flags)
//       内部调用 vtable[+0x50]，最终 ret 0xC（stdcall 清 3 个参数）。
//       唯一独占调用点是 sub_598EF0 @ 0x59910B，flags=17(0x11)
//       = DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN。
//       本插件在 detour 里把 0x11 改成 0x08(DDSCL_NORMAL)，让游戏以为独占
//       成功，实际是窗口模式；其余 4 处本来就传 8，放行不动。
// ============================================================================

#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <intrin.h>   // _ReturnAddress()：记录是谁调用的目标函数

// sub_5C9E70 (VA) = base(0x400000) + RVA(0x1C9E70)
static const DWORD RVA_SETCOOP = 0x1C9E70;

// 序言前 6 字节校验：55 8B EC 8B 4D 0C
static const BYTE EXPECT_PROLOGUE[6] = { 0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x0C };

typedef int (__stdcall *PFN_SETCoop)(void* pDD, void* hwnd, DWORD flags);

struct InlineHook6 {
    DWORD  va;
    BYTE   orig[6];
    BYTE*  tramp;          // 原始 6 字节 + E9 跳回
    BOOL   ok;
};

static InlineHook6 g_hook;
static FILE* g_log = NULL;
static wchar_t g_logPath[MAX_PATH] = { 0 };
static DWORD g_t0 = 0;          // 进程启动参考点（GetTickCount）
static DWORD g_tLast = 0;       // 上一条日志的时间，用于算间隔
static DWORD g_seq = 0;         // 日志序号

static void Log(const char* fmt, ...)
{
    if (!g_log) {
        g_log = _wfopen(g_logPath, L"a");
        if (!g_log) return;
    }

    // 时间戳：绝对钟点 + 相对启动毫秒 + 距上一条的间隔 + 序号
    DWORD now = GetTickCount();
    if (g_t0 == 0) g_t0 = now;
    DWORD rel = now - g_t0;
    DWORD dt  = (g_tLast == 0) ? 0 : (now - g_tLast);
    g_tLast = now;
    DWORD seq = ++g_seq;

    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(g_log, "[%02d:%02d:%02d.%03d +%6ums d+%5ums #%05u] ",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
            rel, dt, seq);

    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

static void InitLogPath(HMODULE hMod)
{
    wchar_t path[MAX_PATH] = { 0 };
    GetModuleFileNameW(hMod, path, MAX_PATH);
    wcsncpy_s(g_logPath, MAX_PATH, path, _TRUNCATE);
    wchar_t* p = wcsrchr(g_logPath, L'\\');
    if (p) p[1] = 0;
    wcscat_s(g_logPath, MAX_PATH, L"MC2Hook.log");
}

// 只认 crack 版；加壳原版布局不同，硬打会崩
static BOOL IsTargetExe()
{
    char path[MAX_PATH] = { 0 };
    GetModuleFileNameA(NULL, path, MAX_PATH);
    const char* name = strrchr(path, '\\');
    name = name ? name + 1 : path;
    Log("[init] 进程: %s", name);
    if (_stricmp(name, "Mc2Rel_Crack.exe") != 0) {
        Log("[init] 非 Mc2Rel_Crack.exe，不装 hook");
        return FALSE;
    }
    return TRUE;
}

// detour：签名必须与目标一致（__stdcall, 3 参数, ret 0xC）
static int __stdcall DetourSetCoop(void* pDD, void* hwnd, DWORD flags)
{
    DWORD newFlags = flags;
    if (newFlags == 0x11) newFlags = 0x08;   // 独占 -> 窗口

    // 返回地址 = 游戏里 call sub_5C9E70 的下一条指令 VA
    // 0x599110 = 唯一独占调用点；0x599926/0x5999DC/... = 清理点
    void* caller = _ReturnAddress();
    DWORD tid = GetCurrentThreadId();

    PFN_SETCoop orig = (PFN_SETCoop)g_hook.tramp;
    int hr = orig ? orig(pDD, hwnd, newFlags) : 0x80004005;

    Log("[hook] SCL pDD=%p hwnd=%p flags 0x%X->0x%X hr=0x%08X caller=0x%p tid=%u",
        pDD, hwnd, flags, newFlags, hr, caller, tid);
    return hr;
}

// 6 字节 inline hook：E9 rel32 + 90，trampoline 复原完整 6 字节再跳回
static BOOL InstallHook6(DWORD va, void* detour)
{
    BYTE* p = (BYTE*)va;
    g_hook.va = va;
    memcpy(g_hook.orig, p, 6);

    Log("[hook] 目标 0x%08X 序言: %02X %02X %02X %02X %02X %02X",
        va, p[0], p[1], p[2], p[3], p[4], p[5]);
    if (memcmp(g_hook.orig, EXPECT_PROLOGUE, 6) != 0) {
        Log("[hook] !! 序言不匹配（地址/版本错误），放弃 hook，避免崩溃");
        return FALSE;
    }

    // trampoline
    g_hook.tramp = (BYTE*)VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!g_hook.tramp) { Log("[hook] VirtualAlloc 失败"); return FALSE; }
    memcpy(g_hook.tramp, g_hook.orig, 6);                       // 完整 6 字节原指令
    g_hook.tramp[6] = 0xE9;                                     // 跳回 p+6
    DWORD back = (DWORD)((DWORD_PTR)(p + 6) - (DWORD_PTR)(g_hook.tramp + 6 + 5));
    memcpy(g_hook.tramp + 7, &back, 4);

    // 原函数打 E9 rel32 + NOP（覆盖 6 字节）
    BYTE patch[6];
    patch[0] = 0xE9;
    DWORD rel = (DWORD)((DWORD_PTR)detour - (DWORD_PTR)(p + 5));
    memcpy(patch + 1, &rel, 4);
    patch[5] = 0x90;

    DWORD old = 0;
    if (!VirtualProtect(p, 6, PAGE_EXECUTE_READWRITE, &old)) {
        Log("[hook] VirtualProtect(RWX) 失败");
        return FALSE;
    }
    memcpy(p, patch, 6);
    DWORD tmp = 0;
    VirtualProtect(p, 6, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), p, 6);

    g_hook.ok = TRUE;
    Log("[hook] 安装成功: 0x%08X -> detour %p, tramp %p", va, detour, g_hook.tramp);
    return TRUE;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        InitLogPath(hModule);
        // 每次启动重写日志，避免上一次测试的记录混进来
        FILE* f = _wfopen(g_logPath, L"w");
        if (f) fclose(f);
        Log("==== MC2Hook 原型#1b（带时间戳/caller）启动 ====");
        Log("[legend] 列: 钟点.毫秒 | 相对启动ms | 距上条ms | 序号; caller=调用返回VA, tid=线程ID");
        if (!IsTargetExe()) return TRUE;

        HMODULE mod = GetModuleHandleA(NULL);
        DWORD va = (DWORD)mod + RVA_SETCOOP;
        Log("[init] 模块基址 %p, hook VA 0x%08X", mod, va);
        InstallHook6(va, (void*)DetourSetCoop);
        Log("[init] 完成（ok=%d）", g_hook.ok);
    } else if (reason == DLL_PROCESS_DETACH) {
        Log("==== MC2Hook 卸载 ====");
        if (g_log) { fclose(g_log); g_log = NULL; }
    }
    return TRUE;
}
