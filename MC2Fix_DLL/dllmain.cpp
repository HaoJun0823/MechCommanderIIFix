// MC2Hook.asi — 原型#2：精确 hook LoadStringA，仅对 Language.dll 走 CP950(Big5) 转换
// 非官方个人作品，未获游戏官方授权；禁止商业使用。
// ============================================================================
// 目标：Mc2Rel_Crack.exe（明文构建，ImageBase 0x00400000）
//
// 根因：Language.dll 的字符串是 UTF-16LE 繁体，但游戏用 LoadStringA（A 版）
//       按进程 ACP=936(GBK) 转成 ANSI，再用"新細明體"(Big5 charset) 渲染
//       → 字节与字体 charset 不匹配 → 菜单乱码。
//       mc2res.dll 的版权串走另一路径，显示正常。
//
// 修复：hook LoadStringA（IAT VA 0x66F508），仅当 hInstance == Language.dll
//       模块基址时：用 LoadStringW 取 UTF-16LE 原文 → WideCharToMultiByte(CP950)
//       转成 Big5 字节写回 lpBuffer。其余模块（含 mc2res.dll）一律放行原函数。
//
// 严格约束：不改字体、不改 lead-byte 表、不劫持 sub_591DB0、不动其他文本。
// ============================================================================

#include <windows.h>
#include <stdio.h>
#include <stdarg.h>

// crack 版 IAT 槽位（VA）
static const DWORD IAT_LOADSTRINGA = 0x0066F508;

typedef int (__stdcall *PFN_LoadStringA)(HINSTANCE, UINT, LPSTR, int);
typedef int (__stdcall *PFN_LoadStringW)(HINSTANCE, UINT, LPWSTR, int);

static PFN_LoadStringA g_origLoadStringA = NULL;
static PFN_LoadStringW g_loadStringW     = NULL;   // 从 user32 动态取
static HMODULE g_hLangModule = NULL;               // Language.dll 基址（缓存）
static FILE* g_log = NULL;
static wchar_t g_logPath[MAX_PATH] = { 0 };
static DWORD g_t0 = 0, g_tLast = 0, g_seq = 0;
static int g_hitCount = 0;       // 命中 Language.dll 的次数
static int g_failCount = 0;      // 转换失败次数

static void Log(const char* fmt, ...)
{
    if (!g_log) {
        g_log = _wfopen(g_logPath, L"a");
        if (!g_log) return;
    }
    DWORD now = GetTickCount();
    if (g_t0 == 0) g_t0 = now;
    DWORD rel = now - g_t0;
    DWORD dt = (g_tLast == 0) ? 0 : (now - g_tLast);
    g_tLast = now;
    DWORD seq = ++g_seq;
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(g_log, "[%02d:%02d:%02d.%03d +%6ums d+%5ums #%05u] ",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, rel, dt, seq);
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

// 判断 hInstance 是不是 Language.dll。
// 注意：Language.dll 由 sub_591A00 用 LoadLibraryA 加载，时机晚于本 DLL，
//       所以每次调用都查一次模块名，命中后缓存基址。
static BOOL IsLanguageDll(HINSTANCE h)
{
    if (!h) return FALSE;
    if (g_hLangModule && h == g_hLangModule) return TRUE;

    wchar_t path[MAX_PATH] = { 0 };
    DWORD n = GetModuleFileNameW((HMODULE)h, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return FALSE;
    const wchar_t* name = wcsrchr(path, L'\\');
    name = name ? name + 1 : path;
    if (_wcsicmp(name, L"Language.dll") == 0) {
        g_hLangModule = (HMODULE)h;
        Log("[init] Language.dll 基址 = %p (已缓存)", h);
        return TRUE;
    }
    return FALSE;
}

static int __stdcall HookLoadStringA(HINSTANCE hInst, UINT uID, LPSTR lpBuf, int cchMax)
{
    // 非 Language.dll：完整放行，绝不碰
    if (!IsLanguageDll(hInst)) {
        return g_origLoadStringA(hInst, uID, lpBuf, cchMax);
    }

    // Language.dll：用 W 版取 UTF-16LE 原文，再转 CP950(Big5)
    if (!g_loadStringW) {
        g_loadStringW = (PFN_LoadStringW)GetProcAddress(GetModuleHandleA("user32.dll"), "LoadStringW");
        if (!g_loadStringW) {
            Log("[err] LoadStringW 取不到，回退原函数");
            return g_origLoadStringA(hInst, uID, lpBuf, cchMax);
        }
    }

    // W 版 cch 按字符数，A 版 cch 按字节数；用 cchMax/2 作上限（保守）
    int wcap = cchMax / 2;
    if (wcap < 2) wcap = 2;
    LPWSTR wbuf = (LPWSTR)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)wcap * sizeof(WCHAR));
    if (!wbuf) {
        Log("[err] HeapAlloc 失败，回退原函数");
        return g_origLoadStringA(hInst, uID, lpBuf, cchMax);
    }
    wbuf[0] = 0;

    int wlen = g_loadStringW(hInst, uID, wbuf, wcap);
    int outLen = 0;

    if (wlen > 0) {
        // UTF-16LE 繁体 → Big5(CP950) 字节
        outLen = WideCharToMultiByte(950, 0, wbuf, wlen,
                                     lpBuf, cchMax - 1, NULL, NULL);
        if (outLen > 0) {
            lpBuf[outLen] = 0;
            g_hitCount++;
            if (g_hitCount <= 8 || uID < 3) {
                Log("[hit] uID=%u wlen=%d -> Big5 %d bytes, first8=%02X%02X%02X%02X%02X%02X%02X%02X",
                    uID, wlen, outLen,
                    (unsigned char)lpBuf[0], (unsigned char)lpBuf[1],
                    (unsigned char)lpBuf[2], (unsigned char)lpBuf[3],
                    (unsigned char)lpBuf[4], (unsigned char)lpBuf[5],
                    (unsigned char)lpBuf[6], (unsigned char)lpBuf[7]);
            }
        } else {
            g_failCount++;
            Log("[err] WideCharToMultiByte(950) 失败 uID=%u wlen=%d err=%u",
                uID, wlen, GetLastError());
        }
    } else {
        // W 版取不到（该 ID 不存在等）→ 回退原 A 版
        Log("[miss] uID=%u W版返回%d, 回退A版", uID, wlen);
        outLen = g_origLoadStringA(hInst, uID, lpBuf, cchMax);
    }

    HeapFree(GetProcessHeap(), 0, wbuf);
    return outLen;   // A 版语义：字节数
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        InitLogPath(hModule);
        FILE* f = _wfopen(g_logPath, L"w");
        if (f) fclose(f);
        Log("==== MC2Hook 原型#2（LoadStringA→CP950）启动 ====");
        Log("[legend] 钟点.毫秒 | 相对ms | 间隔ms | 序号; hit=命中Language.dll并转Big5");
        if (!IsTargetExe()) return TRUE;

        HMODULE mod = GetModuleHandleA(NULL);
        DWORD iat = (DWORD)mod + (IAT_LOADSTRINGA - 0x400000);
        DWORD* slot = (DWORD*)iat;
        g_origLoadStringA = (PFN_LoadStringA)*slot;

        HMODULE u32 = GetModuleHandleA("user32.dll");
        void* expect = u32 ? (void*)GetProcAddress(u32, "LoadStringA") : NULL;
        Log("[init] IAT 0x%08X 原值=%p 期望LoadStringA=%p", iat, (void*)g_origLoadStringA, expect);
        if (!g_origLoadStringA || (expect && (void*)g_origLoadStringA != expect)) {
            Log("[init] !! IAT 原值与期望不符，放弃 hook");
            return TRUE;
        }

        DWORD old = 0;
        if (!VirtualProtect(slot, 4, PAGE_READWRITE, &old)) {
            Log("[init] VirtualProtect 失败");
            return TRUE;
        }
        *slot = (DWORD)HookLoadStringA;
        DWORD tmp = 0;
        VirtualProtect(slot, 4, old, &tmp);
        FlushInstructionCache(GetCurrentProcess(), slot, 4);

        Log("[init] hook 安装成功: LoadStringA -> %p", HookLoadStringA);
        Log("[init] 完成");
    } else if (reason == DLL_PROCESS_DETACH) {
        Log("==== MC2Hook 卸载 (hit=%d fail=%d) ====", g_hitCount, g_failCount);
        if (g_log) { fclose(g_log); g_log = NULL; }
    }
    return TRUE;
}
