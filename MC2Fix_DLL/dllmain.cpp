// MC2Hook.asi — 字体精确接管版（只改菜单大字"華康新儷粗黑"）
// 非官方个人作品，未获游戏官方授权；禁止商业使用。
// ============================================================================
// 目标：Mc2Rel_Crack.exe（明文构建，ImageBase 0x00400000）
//
// 根因（诊断日志实证）：
//   - 所有文本字节是完好的 GBK（uID=27600 "新戰役" = D0 C2 91 F0 D2 DB）
//   - 菜单大字用 "華康新儷粗黑"（GBK=C841BFB5D0C283ABB4D6BADA，系统未安装，
//     charset=1 DEFAULT_CHARSET），该字体/回退按 Big5 解释 GBK 字节 → 两两错位
//     → 截图显示 "陔砢"
//   - 右侧说明/版权用别的字体，按 GBK 解释 → 正常
//
// 本版只做一件事：
//   hook CreateFontIndirectA，仅当 lfFaceName == "華康新儷粗黑" 时，
//   替换字体名为系统已安装字体 + charset=134(GB2312)
//   其他字体、所有文本字节、显示链路一律不碰。
//
// 配置：同目录 MC2Hook.ini（ReplaceFace / CharSet 可调）
// ============================================================================
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <intrin.h>

static const DWORD RVA_IAT_CreateFont = 0x0026F05C;  // gdi32!CreateFontIndirectA

typedef HFONT (WINAPI *PFN_CreateFontIndirectA)(const LOGFONTA*);

// ---- 日志（沿用诊断版格式）----
static FILE* g_log = NULL;
static wchar_t g_logPath[MAX_PATH] = { 0 };
static wchar_t g_iniPath[MAX_PATH] = { 0 };
static DWORD g_t0 = 0, g_tLast = 0, g_seq = 0;

static void Log(const char* fmt, ...)
{
    if (!g_log) {
        g_log = _wfopen(g_logPath, L"a");
        if (!g_log) return;
    }
    DWORD now = GetTickCount();
    SYSTEMTIME st; GetLocalTime(&st);
    va_list ap; va_start(ap, fmt);
    fprintf(g_log, "[%02d:%02d:%02d.%03d | +%6lu | d+%4lu | #%05lu] ",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
            now - g_t0, now - g_tLast, g_seq);
    g_tLast = now; g_seq++;
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

static void InitPaths(HMODULE hMod)
{
    GetModuleFileNameW(hMod, g_logPath, MAX_PATH);
    wchar_t* p = wcsrchr(g_logPath, L'\\');
    if (p) *(p + 1) = L'\0';
    wcscpy_s(g_iniPath, MAX_PATH, g_logPath);
    wcscat_s(g_logPath, MAX_PATH, L"MC2Hook.log");
    wcscat_s(g_iniPath, MAX_PATH, L"MC2Hook.ini");
    // 启动时清空旧日志
    FILE* f = _wfopen(g_logPath, L"w");
    if (f) fclose(f);
}

static BOOL IsTargetExe()
{
    char name[MAX_PATH] = { 0 };
    GetModuleFileNameA(NULL, name, MAX_PATH);
    char* p = strrchr(name, '\\');
    const char* base = p ? p + 1 : name;
    return _stricmp(base, "Mc2Rel_Crack.exe") == 0;
}

// ---- 配置 ----
static BYTE  g_targetFace[64];
static int   g_targetLen = 0;
static char  g_replaceFace[LF_FACESIZE] = "Microsoft YaHei";
static int   g_charSet = 134;
static BOOL  g_enabled = TRUE;

static int HexVal(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int ParseHex(const char* s, BYTE* out, int max)
{
    int n = 0;
    while (*s && n < max) {
        while (*s == ' ' || *s == '-' || *s == ',') s++;
        if (!*s) break;
        int hi = HexVal(s[0]);
        if (hi < 0) break;
        s++;
        if (!*s) break;
        int lo = HexVal(s[0]);
        if (lo < 0) break;
        s++;
        out[n++] = (BYTE)((hi << 4) | lo);
    }
    return n;
}

static void ReadConfig()
{
    char iniA[MAX_PATH] = { 0 };
    WideCharToMultiByte(CP_ACP, 0, g_iniPath, -1, iniA, MAX_PATH, NULL, NULL);

    char hex[130] = { 0 };
    GetPrivateProfileStringA("Font", "TargetFaceHex",
        "C841BFB5D0C283ABB4D6BADA", hex, sizeof(hex), iniA);
    GetPrivateProfileStringA("Font", "ReplaceFace",
        "Microsoft YaHei", g_replaceFace, sizeof(g_replaceFace), iniA);
    g_charSet = GetPrivateProfileIntA("Font", "CharSet", 134, iniA);
    g_enabled = GetPrivateProfileIntA("Font", "Enabled", 1, iniA) ? TRUE : FALSE;
    g_targetLen = ParseHex(hex, g_targetFace, sizeof(g_targetFace));

    Log("[cfg] enabled=%d targetLen=%d targetHex=%s", g_enabled, g_targetLen, hex);
    Log("[cfg] replaceFace='%s' charset=%d (134=GB2312/GBK, 136=BIG5, 1=DEFAULT)",
        g_replaceFace, g_charSet);
}

// ---- CreateFontIndirectA IAT hook：只接管菜单大字 ----
static PFN_CreateFontIndirectA g_origCreateFont = NULL;
static int g_fixCount = 0, g_passCount = 0;

static BOOL IsTargetFace(const LOGFONTA* lf)
{
    if (!lf || g_targetLen <= 0) return FALSE;
    int n = 0;
    while (n < LF_FACESIZE && lf->lfFaceName[n] != 0) n++;
    if (n != g_targetLen) return FALSE;
    return memcmp(lf->lfFaceName, g_targetFace, g_targetLen) == 0;
}

static HFONT WINAPI HookCreateFont(const LOGFONTA* lf)
{
    if (g_enabled && IsTargetFace(lf)) {
        LOGFONTA mod = *lf;
        memset(mod.lfFaceName, 0, sizeof(mod.lfFaceName));
        strncpy_s(mod.lfFaceName, LF_FACESIZE, g_replaceFace, _TRUNCATE);
        mod.lfCharSet = (BYTE)g_charSet;

        Log("[fix] #%d '%s' cs=%d->%d h=%d -> '%s' caller=0x%08X",
            ++g_fixCount, lf->lfFaceName, lf->lfCharSet, g_charSet,
            lf->lfHeight, mod.lfFaceName, (DWORD)(DWORD_PTR)_ReturnAddress());

        return g_origCreateFont ? g_origCreateFont(&mod) : NULL;
    }

    // 其余字体原样放行（只记前 12 条证明没被动）
    if (g_passCount < 12) {
        g_passCount++;
        Log("[pass] '%s' cs=%d h=%d (未改)",
            lf ? lf->lfFaceName : "(null)",
            lf ? lf->lfCharSet : -1,
            lf ? lf->lfHeight : 0);
    }
    return g_origCreateFont ? g_origCreateFont(lf) : NULL;
}

static void InstallIatHook()
{
    HMODULE mod = GetModuleHandleA(NULL);
    DWORD iat = (DWORD)mod + RVA_IAT_CreateFont;
    DWORD* slot = (DWORD*)iat;
    void* orig = (void*)*slot;
    HMODULE gdi = GetModuleHandleA("gdi32.dll");
    void* expect = gdi ? (void*)GetProcAddress(gdi, "CreateFontIndirectA") : NULL;
    Log("[init] IAT @0x%08X orig=%p expect=%p", iat, orig, expect);
    if (!orig || (expect && orig != expect)) {
        Log("[init] !! IAT 值不符，放弃接管（不会修改任何字体）");
        return;
    }
    DWORD old = 0;
    if (!VirtualProtect(slot, 4, PAGE_READWRITE, &old)) {
        Log("[init] !! VirtualProtect 失败");
        return;
    }
    *slot = (DWORD)HookCreateFont;
    DWORD tmp = 0;
    VirtualProtect(slot, 4, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), slot, 4);
    g_origCreateFont = (PFN_CreateFontIndirectA)orig;
    Log("[init] 字体接管 hook 安装成功");
}

// ---- 入口 ----
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        if (!IsTargetExe()) return TRUE;
        g_t0 = g_tLast = GetTickCount();
        InitPaths(hModule);
        Log("==== MC2Hook 字体精确接管版启动 ====");
        ReadConfig();
        InstallIatHook();
        Log("[init] 就绪（只接管菜单大字，其余字体/文本/显示均未改动）");
    }
    return TRUE;
}
