// dllmain.cpp — MechCommander 2 现代化修复插件（MC2Fix）
// 非官方个人作品，未获游戏官方授权；禁止商业使用。
// ============================================================================
// 当前功能：
//   1. 无边框全屏：把主窗口改成 WS_POPUP 并铺满屏幕；强制 options.cfg /
//      prefs.cfg 使用窗口模式，避免老 DirectDraw 独占全屏在现代驱动上失败。
//   2. TTF 字体：hook CreateFontIndirectA，把字体名/字符集/质量换成系统 TTF
//      配置，让游戏自带的 GDI 字形烘焙链路能生成中文字形。
//   3. 外挂简中：hook 文本键函数 sub_591DB0(a1, uID)，按 uID 从外部 UTF-8
//      词库取简中文本，转成 GBK 后写回游戏返回的 4096 字节缓冲区。
//
// 目标：Mc2Rel_Crack.exe（明文代码）。原版 Mc2Rel.exe 是 SafeDisc 加壳且
//       与随盘 PDB 同构建，但 crack 版是另一构建（时间戳不同），地址不可混用。
//       本插件所有地址均为 crack 版实测地址。
// ============================================================================

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unordered_map>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// 实测地址（Mc2Rel_Crack.exe, image base 0x00400000）
// ---------------------------------------------------------------------------
static const DWORD RVA_TEXT_KEY      = 0x191DB0; // sub_591DB0(a1,uID) -> char*
static const DWORD RVA_LEAD_TABLE    = 0x3478E4; // byte_7478E4[256] DBCS lead-byte 表
static const DWORD RVA_IAT_CreateWindowExA     = 0x26F49C;
static const DWORD RVA_IAT_CreateFontIndirectA = 0x26F05C;
static const DWORD RVA_IAT_SetWindowLongA      = 0x26F4D4;
static const DWORD RVA_IAT_SetWindowPos        = 0x26F4E4;

// ---------------------------------------------------------------------------
// 配置
// ---------------------------------------------------------------------------
struct Cfg {
    BOOL    enabled = TRUE;
    BOOL    debug = TRUE;
    wchar_t logFile[260] = L"MC2Fix.log";

    // 0=不改 1=无边框铺满 2=只强制窗口模式（保留边框）
    int     windowMode = 1;
    BOOL    forceWindowedConfig = TRUE; // 把 options.cfg/prefs.cfg 的 FullScreen 改掉

    // 字体：留空表示不改字体名
    wchar_t fontName[64] = L"Microsoft YaHei";
    int     fontCharSet = 134;   // GB2312_CHARSET
    int     fontQuality = 3;     // NONANTIALIASED_QUALITY；0=默认
    int     fontHeightAdd = 0;   // 正数字号变大

    BOOL    translation = TRUE;
    wchar_t dictFile[260] = L"data/zh_CN.txt";
    BOOL    logStrings = FALSE;
};

static Cfg g_cfg;
static FILE* g_log = NULL;
static wchar_t g_dllDir[MAX_PATH] = { 0 };
static wchar_t g_iniPath[MAX_PATH] = { 0 };
static HMODULE g_module = NULL;
static HWND g_mainHwnd = NULL;

static void Log(const char* fmt, ...)
{
    if (!g_cfg.debug) return;
    if (!g_log) {
        wchar_t path[MAX_PATH];
        if (_snwprintf(path, MAX_PATH, L"%s\\%s", g_dllDir, g_cfg.logFile) < 0)
            return;
        g_log = _wfopen(path, L"a");
    }
    if (!g_log) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

static void GetDllDir(HMODULE h)
{
    wchar_t path[MAX_PATH] = { 0 };
    GetModuleFileNameW(h, path, MAX_PATH);
    wcsncpy_s(g_dllDir, MAX_PATH, path, _TRUNCATE);
    wchar_t* p = wcsrchr(g_dllDir, L'\\');
    if (p) p[1] = 0;
    _snwprintf(g_iniPath, MAX_PATH, L"%sMC2Fix.ini", g_dllDir);
}

static void ReadConfig()
{
    g_cfg.enabled = GetPrivateProfileIntW(L"MC2Fix", L"Enabled", 1, g_iniPath);
    g_cfg.debug = GetPrivateProfileIntW(L"MC2Fix", L"Debug", 1, g_iniPath);
    GetPrivateProfileStringW(L"MC2Fix", L"LogFile", L"MC2Fix.log",
                             g_cfg.logFile, 260, g_iniPath);

    g_cfg.windowMode = GetPrivateProfileIntW(L"Window", L"Mode", 1, g_iniPath);
    g_cfg.forceWindowedConfig = GetPrivateProfileIntW(L"Window", L"ForceWindowedConfig", 1, g_iniPath);

    GetPrivateProfileStringW(L"Font", L"Name", L"Microsoft YaHei",
                             g_cfg.fontName, 64, g_iniPath);
    g_cfg.fontCharSet = GetPrivateProfileIntW(L"Font", L"CharSet", 134, g_iniPath);
    g_cfg.fontQuality = GetPrivateProfileIntW(L"Font", L"Quality", 3, g_iniPath);
    g_cfg.fontHeightAdd = GetPrivateProfileIntW(L"Font", L"HeightAdd", 0, g_iniPath);

    g_cfg.translation = GetPrivateProfileIntW(L"Text", L"Enabled", 1, g_iniPath);
    GetPrivateProfileStringW(L"Text", L"Dictionary", L"data/zh_CN.txt",
                             g_cfg.dictFile, 260, g_iniPath);
    g_cfg.logStrings = GetPrivateProfileIntW(L"Text", L"LogKeys", 0, g_iniPath);
}

// ---------------------------------------------------------------------------
// 强制窗口模式：只改 FullScreen 这一行，保留其它配置和注释
// ---------------------------------------------------------------------------
static void PatchOneConfig(const wchar_t* name, const char* value)
{
    wchar_t path[MAX_PATH];
    if (_snwprintf(path, MAX_PATH, L"%s%s", g_dllDir, name) < 0) return;

    FILE* f = _wfopen(path, L"rb");
    if (!f) { Log("[cfg] %ls not found", name); return; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::string data((size_t)n, '\0');
    if (n > 0) fread(&data[0], 1, (size_t)n, f);
    fclose(f);

    std::string out;
    out.reserve(data.size() + 64);
    size_t pos = 0;
    BOOL changed = FALSE;
    while (pos < data.size()) {
        size_t eol = data.find('\n', pos);
        if (eol == std::string::npos) eol = data.size();
        std::string line = data.substr(pos, eol - pos);
        std::string lower = line;
        for (char& c : lower) if (c >= 'A' && c <= 'Z') c += 32;
        size_t fs = lower.find("fullscreen");
        size_t eq = (fs == std::string::npos) ? std::string::npos : line.find('=', fs);
        if (fs != std::string::npos && eq != std::string::npos) {
            std::string comment;
            size_t slash = line.find("//", eq);
            if (slash != std::string::npos) comment = line.substr(slash);
            std::string prefix = line.substr(0, eq);
            std::string newline = prefix + "= " + value;
            if (!comment.empty()) newline += "   " + comment;
            out += newline;
            changed = TRUE;
        } else {
            out += line;
        }
        if (eol < data.size()) out += '\n';
        pos = eol + 1;
    }
    if (!changed) { Log("[cfg] %ls has no FullScreen line", name); return; }

    wchar_t bak[MAX_PATH];
    if (_snwprintf(bak, MAX_PATH, L"%s%s.mc2fix.bak", g_dllDir, name) >= 0) {
        FILE* b = _wfopen(bak, L"rb");
        if (!b) {
            b = _wfopen(bak, L"wb");
            if (b) { fwrite(data.data(), 1, data.size(), b); fclose(b); }
        } else fclose(b);
    }

    f = _wfopen(path, L"wb");
    if (f) { fwrite(out.data(), 1, out.size(), f); fclose(f); }
    Log("[cfg] %ls FullScreen -> %s", name, value);
}

static void ForceWindowedConfig()
{
    if (!g_cfg.forceWindowedConfig) return;
    PatchOneConfig(L"options.cfg", "FALSE");
    PatchOneConfig(L"prefs.cfg", "0");
}

// 本插件的硬编码地址只对 Mc2Rel_Crack.exe 有效。
static BOOL IsTargetExe()
{
    char path[MAX_PATH] = { 0 };
    GetModuleFileNameA(NULL, path, MAX_PATH);
    const char* name = strrchr(path, '\\');
    name = name ? name + 1 : path;
    if (_stricmp(name, "Mc2Rel_Crack.exe") != 0) {
        Log("[init] target mismatch: %s (hooks disabled)", name);
        return FALSE;
    }
    return TRUE;
}

// ---------------------------------------------------------------------------
// 外挂简中词典：UTF-8 文本，id=文本；加载时转成 GBK(CP936)
// ---------------------------------------------------------------------------
static std::unordered_map<UINT, std::string> g_dict;

static std::string Utf8ToGbk(const std::string& s)
{
    int wlen = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
    if (wlen <= 0) return std::string();
    std::vector<wchar_t> w((size_t)wlen);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], wlen);
    int alen = WideCharToMultiByte(936, 0, &w[0], wlen, NULL, 0, NULL, NULL);
    if (alen <= 0) return std::string();
    std::string out((size_t)alen, '\0');
    WideCharToMultiByte(936, 0, &w[0], wlen, &out[0], alen, NULL, NULL);
    return out;
}

static std::string Trim(std::string s)
{
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

static void LoadDictionary()
{
    if (!g_cfg.translation) return;
    wchar_t path[MAX_PATH];
    if (_snwprintf(path, MAX_PATH, L"%s%s", g_dllDir, g_cfg.dictFile) < 0) return;

    FILE* f = _wfopen(path, L"rb");
    if (!f) { Log("[dict] %ls not found", g_cfg.dictFile); return; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::string data((size_t)n, '\0');
    if (n > 0) fread(&data[0], 1, (size_t)n, f);
    fclose(f);

    // 去 UTF-8 BOM
    size_t pos = 0;
    if (data.size() >= 3 && (unsigned char)data[0] == 0xEF &&
        (unsigned char)data[1] == 0xBB && (unsigned char)data[2] == 0xBF) pos = 3;

    int loaded = 0;
    while (pos < data.size()) {
        size_t eol = data.find('\n', pos);
        if (eol == std::string::npos) eol = data.size();
        std::string line = Trim(data.substr(pos, eol - pos));
        pos = eol + 1;
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Trim(line.substr(0, eq));
        std::string val = Trim(line.substr(eq + 1));
        if (key.empty() || val.empty()) continue;
        UINT id = (UINT)strtoul(key.c_str(), NULL, 10);
        if (id == 0) continue;
        std::string gbk = Utf8ToGbk(val);
        if (gbk.empty()) continue;
        if (gbk.size() > 4095) gbk.resize(4095);
        g_dict[id] = gbk;
        loaded++;
    }
    Log("[dict] %ls: %d entries", g_cfg.dictFile, loaded);
}

// 把 DBCS 前导字节表改成 GBK：0x81..0xFE 均为双字节前导
static void PatchLeadByteTable()
{
    static BOOL done = FALSE;
    if (done) return;
    BYTE* table = (BYTE*)((DWORD)GetModuleHandleA(NULL) + RVA_LEAD_TABLE);
    DWORD old = 0;
    if (!VirtualProtect(table, 256, PAGE_READWRITE, &old)) return;
    memset(table, 0, 256);
    for (int i = 0x81; i <= 0xFE; ++i) table[i] = 1;
    DWORD tmp = 0;
    VirtualProtect(table, 256, old, &tmp);
    done = TRUE;
    Log("[dict] lead-byte table -> GBK");
}

// ---------------------------------------------------------------------------
// IAT hook
// ---------------------------------------------------------------------------
struct IatHook {
    DWORD rva;
    DWORD iatVa;
    void* orig;
    void* detour;
    BOOL  ok;
};

static IatHook g_hookCreateWindow, g_hookCreateFont, g_hookSetWindowLong, g_hookSetWindowPos;

static BOOL HookIatByRva(IatHook& h, DWORD rva, const char* expectModule,
                         const char* expectFunc, void* detour)
{
    HMODULE mod = GetModuleHandleA(NULL);
    h.rva = rva;
    h.iatVa = (DWORD)mod + rva;
    h.detour = detour;
    DWORD* slot = (DWORD*)h.iatVa;

    HMODULE target = GetModuleHandleA(expectModule);
    void* expect = target ? (void*)GetProcAddress(target, expectFunc) : NULL;
    void* actual = (void*)*slot;
    if (expect && actual != expect) {
        Log("[iat] %s!%s: slot=0x%p expected=0x%p (ASLR patch?)",
            expectModule, expectFunc, actual, expect);
    }
    h.orig = actual;
    if (!actual) return FALSE;

    DWORD old = 0;
    if (!VirtualProtect(slot, 4, PAGE_READWRITE, &old)) return FALSE;
    *slot = (DWORD)detour;
    DWORD tmp = 0;
    VirtualProtect(slot, 4, old, &tmp);
    h.ok = TRUE;
    Log("[iat] %s!%s hooked at 0x%08X", expectModule, expectFunc, h.iatVa);
    return TRUE;
}

// ---------------------------------------------------------------------------
// 内联 hook：文本键函数
// ---------------------------------------------------------------------------
typedef char* (__stdcall *PFN_TEXTKEY)(void*, UINT);

struct InlineHook {
    DWORD addr;
    BYTE  saved[16];
    int   len;
    BYTE* tramp;
    BOOL  ok;
};

static InlineHook g_hookTextKey;

static BOOL InstallInline5(DWORD va, void* detour, InlineHook& h)
{
    BYTE* p = (BYTE*)va;
    h.addr = va;
    h.len = 5;
    memcpy(h.saved, p, 16);
    h.tramp = (BYTE*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!h.tramp) return FALSE;
    memcpy(h.tramp, h.saved, h.len);
    h.tramp[h.len] = 0xE9;
    DWORD back = (DWORD)((DWORD_PTR)(p + h.len) - (DWORD_PTR)(h.tramp + h.len + 5));
    memcpy(h.tramp + h.len + 1, &back, 4);

    DWORD old = 0;
    if (!VirtualProtect(p, h.len, PAGE_EXECUTE_READWRITE, &old)) return FALSE;
    p[0] = 0xE9;
    DWORD rel = (DWORD)((DWORD_PTR)detour - (DWORD_PTR)(p + 5));
    memcpy(p + 1, &rel, 4);
    DWORD tmp = 0;
    VirtualProtect(p, h.len, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), p, h.len);
    h.ok = TRUE;
    Log("[hook] text key at 0x%08X -> 0x%p", va, detour);
    return TRUE;
}

static char* __stdcall HookTextKey(void* a1, UINT uID)
{
    PFN_TEXTKEY orig = (PFN_TEXTKEY)g_hookTextKey.tramp;
    char* buf = orig ? orig(a1, uID) : NULL;
    if (!buf) return buf;
    if (!g_cfg.translation) return buf;

    PatchLeadByteTable();
    std::unordered_map<UINT, std::string>::iterator it = g_dict.find(uID);
    if (it != g_dict.end()) {
        strncpy_s(buf, 4096, it->second.c_str(), _TRUNCATE);
        if (g_cfg.logStrings) Log("[str] %u -> %s", uID, it->second.c_str());
    } else if (g_cfg.logStrings) {
        Log("[str] %u -> (original) %s", uID, buf);
    }
    return buf;
}

// ---------------------------------------------------------------------------
// 无边框全屏
// ---------------------------------------------------------------------------
typedef HWND (WINAPI *PFN_CreateWindowExA)(DWORD, LPCSTR, LPCSTR, DWORD,
                                            int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
typedef HFONT (WINAPI *PFN_CreateFontIndirectA)(const LOGFONTA*);
typedef LONG (WINAPI *PFN_SetWindowLongA)(HWND, int, LONG);
typedef BOOL (WINAPI *PFN_SetWindowPos)(HWND, HWND, int, int, int, int, UINT);

static HWND WINAPI HookCreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR name, DWORD style,
                                       int x, int y, int w, int h,
                                       HWND parent, HMENU menu, HINSTANCE inst, LPVOID param)
{
    BOOL borderless = FALSE;
    if (g_cfg.windowMode == 1 && cls && name && (style & WS_CAPTION) && w > 100 && h > 100) {
        // 主窗口的实测样式是 0x00CB0000，类名与标题相同
        if (strcmp(cls, name) == 0 || style == 0x00CB0000u) borderless = TRUE;
    }
    if (borderless) {
        ex = 0;
        style = WS_POPUP;
        x = 0; y = 0;
        w = GetSystemMetrics(SM_CXSCREEN);
        h = GetSystemMetrics(SM_CYSCREEN);
        Log("[window] borderless %dx%d", w, h);
    }
    PFN_CreateWindowExA orig = (PFN_CreateWindowExA)g_hookCreateWindow.orig;
    HWND hwnd = orig(ex, cls, name, style, x, y, w, h, parent, menu, inst, param);
    if (borderless && hwnd) {
        g_mainHwnd = hwnd;
        SetWindowLongA(hwnd, GWL_STYLE, WS_POPUP);
        SetWindowPos(hwnd, HWND_TOP, 0, 0, w, h,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOACTIVATE);
        ShowWindow(hwnd, SW_SHOW);
    }
    return hwnd;
}

static LONG WINAPI HookSetWindowLongA(HWND hwnd, int idx, LONG val)
{
    if (g_cfg.windowMode == 1 && g_mainHwnd && hwnd == g_mainHwnd && idx == GWL_STYLE)
        val = WS_POPUP;
    PFN_SetWindowLongA orig = (PFN_SetWindowLongA)g_hookSetWindowLong.orig;
    return orig(hwnd, idx, val);
}

static BOOL WINAPI HookSetWindowPos(HWND hwnd, HWND after, int x, int y,
                                    int cx, int cy, UINT flags)
{
    if (g_cfg.windowMode == 1 && g_mainHwnd && hwnd == g_mainHwnd) {
        x = 0; y = 0;
        cx = GetSystemMetrics(SM_CXSCREEN);
        cy = GetSystemMetrics(SM_CYSCREEN);
    }
    PFN_SetWindowPos orig = (PFN_SetWindowPos)g_hookSetWindowPos.orig;
    return orig(hwnd, after, x, y, cx, cy, flags);
}

// ---------------------------------------------------------------------------
// TTF 字体：改 LOGFONTA
// ---------------------------------------------------------------------------
static HFONT WINAPI HookCreateFontIndirectA(const LOGFONTA* lplf)
{
    LOGFONTA lf = *lplf;
    if (g_cfg.fontName[0]) {
        char name[64] = { 0 };
        WideCharToMultiByte(CP_ACP, 0, g_cfg.fontName, -1, name, 64, NULL, NULL);
        strncpy_s(lf.lfFaceName, LF_FACESIZE, name, _TRUNCATE);
    }
    if (g_cfg.fontCharSet >= 0) lf.lfCharSet = (BYTE)g_cfg.fontCharSet;
    if (g_cfg.fontQuality >= 0) lf.lfQuality = (BYTE)g_cfg.fontQuality;
    if (g_cfg.fontHeightAdd) lf.lfHeight += g_cfg.fontHeightAdd;
    Log("[font] '%s' charset=%d quality=%d height=%d",
        lf.lfFaceName, lf.lfCharSet, lf.lfQuality, lf.lfHeight);
    PFN_CreateFontIndirectA orig = (PFN_CreateFontIndirectA)g_hookCreateFont.orig;
    return orig(&lf);
}

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = hModule;
        DisableThreadLibraryCalls(hModule);
        GetDllDir(hModule);
        ReadConfig();
        if (!g_cfg.enabled) return TRUE;
        if (!IsTargetExe()) return TRUE;

        ForceWindowedConfig();
        LoadDictionary();

        HookIatByRva(g_hookCreateWindow, RVA_IAT_CreateWindowExA,
                     "user32.dll", "CreateWindowExA", HookCreateWindowExA);
        HookIatByRva(g_hookSetWindowLong, RVA_IAT_SetWindowLongA,
                     "user32.dll", "SetWindowLongA", HookSetWindowLongA);
        HookIatByRva(g_hookSetWindowPos, RVA_IAT_SetWindowPos,
                     "user32.dll", "SetWindowPos", HookSetWindowPos);
        HookIatByRva(g_hookCreateFont, RVA_IAT_CreateFontIndirectA,
                     "gdi32.dll", "CreateFontIndirectA", HookCreateFontIndirectA);

        DWORD textVa = (DWORD)GetModuleHandleA(NULL) + RVA_TEXT_KEY;
        InstallInline5(textVa, HookTextKey, g_hookTextKey);

        Log("[init] MC2Fix ready (window=%d font=%ls text=%d)",
            g_cfg.windowMode, g_cfg.fontName, g_cfg.translation);
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_log) { fclose(g_log); g_log = NULL; }
    }
    return TRUE;
}
