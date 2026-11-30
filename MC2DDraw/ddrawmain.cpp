// ddrawmain.cpp — MechCommander 2 ddraw.dll 透传代理（MC2Fix）
// 非官方个人作品，未获游戏官方授权；禁止商业使用。
// ============================================================================
// 为什么改成 ddraw.dll 代理：
//   游戏运行时 LoadLibraryA("ddraw.dll") + GetProcAddress("DirectDrawCreateEx")，
//   exe 目录优先于 System32，因此本地 ddraw.dll 能从源头接管 DirectDraw。
//   独占全屏就是 SetCooperativeLevel(DDSCL_EXCLUSIVE|DDSCL_FULLSCREEN) 造成的，
//   在代理里把它改成 DDSCL_NORMAL，独占/切分辨率/鼠标消失一并解决。
//
// 与 cnc-ddraw 的区别：
//   cnc-ddraw 自实现整套渲染（D3D9/OpenGL/GDI）并做缩放，会改变图形 API 行为；
//   本代理只透传到系统真 ddraw.dll，仅改写少量 COM 方法与窗口/鼠标 API，
//   渲染链路完全保持原样，风险显著更低。
//
// 目标：Mc2Rel_Crack.exe（明文代码）。所有硬编码地址均为 crack 版实测。
// ============================================================================

#include <windows.h>
#include <ddraw.h>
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
static const DWORD RVA_IAT_ShowCursor          = 0x26F50C;
static const DWORD RVA_IAT_SetCursor           = 0x26F458;

// ---------------------------------------------------------------------------
// 配置
// ---------------------------------------------------------------------------
struct Cfg {
    BOOL    enabled = TRUE;
    BOOL    debug = TRUE;
    wchar_t logFile[260] = L"MC2Fix.log";

    // 0=不改 1=无边框铺满 2=只强制窗口模式（保留边框）
    int     windowMode = 1;
    BOOL    forceWindowedConfig = TRUE;

    wchar_t fontName[64] = L"Microsoft YaHei";
    int     fontCharSet = 134;
    int     fontQuality = 3;
    int     fontHeightAdd = 0;

    BOOL    translation = TRUE;
    wchar_t dictFile[260] = L"data/zh_CN.txt";
    BOOL    logStrings = FALSE;

    // 新：COM 级拦截开关
    BOOL    blockFullScreen = TRUE;   // SetCooperativeLevel 去掉 EXCLUSIVE|FULLSCREEN
    BOOL    blockSetDisplayMode = TRUE; // SetDisplayMode 直接返回 DD_OK
    BOOL    keepCursor = TRUE;        // ShowCursor(FALSE) 改为不隐藏
};

static Cfg g_cfg;
static FILE* g_log = NULL;
static wchar_t g_dllDir[MAX_PATH] = { 0 };
static wchar_t g_iniPath[MAX_PATH] = { 0 };
static HMODULE g_module = NULL;
static HMODULE g_realDDraw = NULL;
static HWND g_mainHwnd = NULL;
static BOOL g_initialized = FALSE;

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
    g_cfg.blockFullScreen = GetPrivateProfileIntW(L"Window", L"BlockFullScreen", 1, g_iniPath);
    g_cfg.blockSetDisplayMode = GetPrivateProfileIntW(L"Window", L"BlockSetDisplayMode", 1, g_iniPath);
    g_cfg.keepCursor = GetPrivateProfileIntW(L"Window", L"KeepCursor", 1, g_iniPath);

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
// 强制窗口模式配置（options.cfg / prefs.cfg / HiPrefs.cfg）
// ---------------------------------------------------------------------------
static void PatchOneConfig(const wchar_t* name, const char* value)
{
    wchar_t path[MAX_PATH];
    if (_snwprintf(path, MAX_PATH, L"%s%s", g_dllDir, name) < 0) return;

    FILE* f = _wfopen(path, L"rb");
    if (!f) return;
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
    if (!changed) return;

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
    PatchOneConfig(L"HiPrefs.cfg", "FALSE");
}

static BOOL IsTargetExe()
{
    char path[MAX_PATH] = { 0 };
    GetModuleFileNameA(NULL, path, MAX_PATH);
    const char* name = strrchr(path, '\\');
    name = name ? name + 1 : path;
    if (_stricmp(name, "Mc2Rel_Crack.exe") != 0) {
        Log("[init] target mismatch: %s (proxy inactive)", name);
        return FALSE;
    }
    return TRUE;
}

// ---------------------------------------------------------------------------
// 外挂简中词典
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
static IatHook g_hookShowCursor, g_hookSetCursor;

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
        Log("[iat] %s!%s: slot=0x%p expected=0x%p", expectModule, expectFunc, actual, expect);
    }
    h.orig = actual;
    if (!actual) return FALSE;

    DWORD old = 0;
    if (!VirtualProtect(slot, 4, PAGE_READWRITE, &old)) return FALSE;
    *slot = (DWORD)detour;
    DWORD tmp = 0;
    VirtualProtect(slot, 4, old, &tmp);
    h.ok = TRUE;
    Log("[iat] %s!%s hooked", expectModule, expectFunc);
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
    Log("[hook] text key at 0x%08X", va);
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
// 窗口 / 鼠标 / 字体 hook
// ---------------------------------------------------------------------------
typedef HWND (WINAPI *PFN_CreateWindowExA)(DWORD, LPCSTR, LPCSTR, DWORD,
                                            int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
typedef HFONT (WINAPI *PFN_CreateFontIndirectA)(const LOGFONTA*);
typedef LONG (WINAPI *PFN_SetWindowLongA)(HWND, int, LONG);
typedef BOOL (WINAPI *PFN_SetWindowPos)(HWND, HWND, int, int, int, int, UINT);
typedef BOOL (WINAPI *PFN_ShowCursor)(BOOL);
typedef HCURSOR (WINAPI *PFN_SetCursor)(HCURSOR);

static void ApplyBorderless(HWND hwnd)
{
    if (g_cfg.windowMode != 1 || !hwnd || !IsWindow(hwnd)) return;
    int cx = GetSystemMetrics(SM_CXSCREEN);
    int cy = GetSystemMetrics(SM_CYSCREEN);
    SetWindowLongA(hwnd, GWL_STYLE, WS_POPUP);
    SetWindowPos(hwnd, HWND_TOP, 0, 0, cx, cy,
                 SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOACTIVATE);
    Log("[window] ApplyBorderless %dx%d hwnd=0x%p", cx, cy, hwnd);
}

static HWND WINAPI HookCreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR name, DWORD style,
                                       int x, int y, int w, int h,
                                       HWND parent, HMENU menu, HINSTANCE inst, LPVOID param)
{
    BOOL borderless = FALSE;
    if (g_cfg.windowMode == 1 && cls && name && (style & WS_CAPTION) && w > 100 && h > 100) {
        if (strcmp(cls, name) == 0 || style == 0x00CB0000u) borderless = TRUE;
    }
    if (borderless) {
        ex = 0;
        style = WS_POPUP;
        x = 0; y = 0;
        w = GetSystemMetrics(SM_CXSCREEN);
        h = GetSystemMetrics(SM_CYSCREEN);
        Log("[window] borderless create %dx%d", w, h);
    }
    PFN_CreateWindowExA orig = (PFN_CreateWindowExA)g_hookCreateWindow.orig;
    HWND hwnd = orig(ex, cls, name, style, x, y, w, h, parent, menu, inst, param);
    if (borderless && hwnd) {
        g_mainHwnd = hwnd;
        ApplyBorderless(hwnd);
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

static BOOL WINAPI HookShowCursor(BOOL bShow)
{
    PFN_ShowCursor orig = (PFN_ShowCursor)g_hookShowCursor.orig;
    if (g_cfg.keepCursor && !bShow) {
        Log("[mouse] ShowCursor(FALSE) suppressed");
        return orig(TRUE);
    }
    return orig(bShow);
}

static HCURSOR WINAPI HookSetCursor(HCURSOR hCursor)
{
    PFN_SetCursor orig = (PFN_SetCursor)g_hookSetCursor.orig;
    if (g_cfg.keepCursor && !hCursor) {
        HCURSOR arrow = LoadCursorA(NULL, IDC_ARROW);
        return orig(arrow);
    }
    return orig(hCursor);
}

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
// DirectDraw COM vtable 包装
// ---------------------------------------------------------------------------
// IDirectDraw vtable 索引（v1..v7 前 23 项一致）：
//   20 = SetCooperativeLevel, 21 = SetDisplayMode
static const int VIDX_SetCooperativeLevel = 20;
static const int VIDX_SetDisplayMode      = 21;

typedef HRESULT (__stdcall *PFN_SCL)(void*, HWND, DWORD);
typedef HRESULT (__stdcall *PFN_SDM_V1)(void*, DWORD, DWORD, DWORD);
typedef HRESULT (__stdcall *PFN_SDM_V2)(void*, DWORD, DWORD, DWORD, DWORD, DWORD);

static PFN_SCL g_realSCL = NULL;
static void*  g_realSDM = NULL;
static BOOL   g_sdmIsV2 = FALSE;   // DirectDrawCreateEx -> 6 参数版本

static HRESULT __stdcall HookSetCooperativeLevel(void* This, HWND hwnd, DWORD dwFlags)
{
    Log("[ddraw] SetCooperativeLevel hwnd=0x%p flags=0x%08X", hwnd, dwFlags);
    if (hwnd && IsWindow(hwnd)) g_mainHwnd = hwnd;

    DWORD newFlags = dwFlags;
    if (g_cfg.blockFullScreen) {
        newFlags &= ~(DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN);
        newFlags |= DDSCL_NORMAL;
        Log("[ddraw]   -> flags=0x%08X (DDSCL_NORMAL)", newFlags);
    }
    HRESULT hr = g_realSCL ? g_realSCL(This, hwnd, newFlags) : DDERR_GENERIC;

    if (g_cfg.windowMode == 1 && hwnd && IsWindow(hwnd)) {
        ApplyBorderless(hwnd);
        ShowCursor(TRUE);
    }
    return hr;
}

static HRESULT __stdcall HookSetDisplayMode_V1(void* This, DWORD w, DWORD h, DWORD bpp)
{
    Log("[ddraw] SetDisplayMode(v1) %dx%d bpp=%d", w, h, bpp);
    if (g_cfg.blockSetDisplayMode) return DD_OK;
    PFN_SDM_V1 orig = (PFN_SDM_V1)g_realSDM;
    return orig ? orig(This, w, h, bpp) : DDERR_GENERIC;
}

static HRESULT __stdcall HookSetDisplayMode_V2(void* This, DWORD w, DWORD h, DWORD bpp,
                                               DWORD refresh, DWORD flags)
{
    Log("[ddraw] SetDisplayMode(v2+) %dx%d bpp=%d refresh=%d flags=0x%X",
        w, h, bpp, refresh, flags);
    if (g_cfg.blockSetDisplayMode) return DD_OK;
    PFN_SDM_V2 orig = (PFN_SDM_V2)g_realSDM;
    return orig ? orig(This, w, h, bpp, refresh, flags) : DDERR_GENERIC;
}

// 原地 patch vtable 的 20/21 槽位。
// 关键：DirectDrawCreateEx 返回的对象，游戏几乎一定会再 QueryInterface
// 换成 IDirectDraw2/4/7 —— 每个接口版本有各自独立的 vtable 表。
// 只 patch 第一张表会导致 SetCooperativeLevel 永远不被拦截（实测 bug）。
// 因此这里主动枚举所有标准接口版本，把每张 vtable 都 patch 掉。
static std::vector<void*> g_patchedVtables;

static BOOL IsVtblPatched(void* vtbl)
{
    for (size_t i = 0; i < g_patchedVtables.size(); ++i)
        if (g_patchedVtables[i] == vtbl) return TRUE;
    return FALSE;
}

static void WrapDirectDrawInterface(void* pDD, BOOL isV2)
{
    if (!pDD) return;
    void** vtbl = *(void***)pDD;
    if (!vtbl) return;

    // 第一次：记录真实函数地址（所有接口版本共用同一份实现）
    if (!g_realSCL) {
        g_realSCL = (PFN_SCL)vtbl[VIDX_SetCooperativeLevel];
        g_realSDM = vtbl[VIDX_SetDisplayMode];
        g_sdmIsV2 = isV2;
        Log("[ddraw] real SCL=%p SDM=%p", g_realSCL, g_realSDM);
    }

    // 枚举所有接口版本，patch 它们各自的 vtable。
    // IID 是编译期 GUID 常量（见 SDK ddraw.h），不是 DLL 导出，必须硬编码。
    struct IIDEntry { const char* name; GUID guid; };
    static const IIDEntry IIDS[] = {
        { "IDirectDraw",  {0x6C14DB80,0xA733,0x11CE,{0xA5,0x21,0x00,0x20,0xAF,0x0B,0xE5,0x60}} },
        { "IDirectDraw2", {0xB3A6F3E0,0x2B43,0x11CF,{0xA2,0xDE,0x00,0xAA,0x00,0xB9,0x33,0x56}} },
        { "IDirectDraw4", {0x9c59509a,0x39bd,0x11d1,{0x8c,0x4a,0x00,0xc0,0x4f,0xd9,0x30,0xc5}} },
        { "IDirectDraw7", {0x15e65ec0,0x3b9c,0x11d2,{0xb9,0x2f,0x00,0x60,0x97,0x97,0xea,0x5b}} },
    };

    typedef HRESULT (__stdcall *PFN_QI)(void*, const GUID&, void**);
    typedef ULONG   (__stdcall *PFN_REL)(void*);
    PFN_QI qi = (PFN_QI)vtbl[0]; // QueryInterface

    int patched = 0;
    // 先 patch 当前这张表
    if (!IsVtblPatched(vtbl)) {
        DWORD slotAddr = (DWORD)&vtbl[VIDX_SetCooperativeLevel];
        DWORD old = 0;
        if (VirtualProtect((void*)slotAddr, 2 * sizeof(void*), PAGE_READWRITE, &old)) {
            vtbl[VIDX_SetCooperativeLevel] = (void*)HookSetCooperativeLevel;
            vtbl[VIDX_SetDisplayMode] = isV2 ? (void*)HookSetDisplayMode_V2
                                             : (void*)HookSetDisplayMode_V1;
            DWORD tmp = 0;
            VirtualProtect((void*)slotAddr, 2 * sizeof(void*), old, &tmp);
            g_patchedVtables.push_back(vtbl);
            patched++;
            Log("[ddraw] patched current vtable=%p", vtbl);
        }
    }

    // 再对每个接口版本做 QueryInterface，patch 返回的 vtable
    for (size_t i = 0; i < sizeof(IIDS)/sizeof(IIDS[0]); ++i) {
        void* other = NULL;
        if (SUCCEEDED(qi(pDD, IIDS[i].guid, &other)) && other) {
            void** ovtbl = *(void***)other;
            if (ovtbl && !IsVtblPatched(ovtbl)) {
                DWORD slotAddr = (DWORD)&ovtbl[VIDX_SetCooperativeLevel];
                DWORD old = 0;
                if (VirtualProtect((void*)slotAddr, 2 * sizeof(void*), PAGE_READWRITE, &old)) {
                    ovtbl[VIDX_SetCooperativeLevel] = (void*)HookSetCooperativeLevel;
                    ovtbl[VIDX_SetDisplayMode] = isV2 ? (void*)HookSetDisplayMode_V2
                                                     : (void*)HookSetDisplayMode_V1;
                    DWORD tmp = 0;
                    VirtualProtect((void*)slotAddr, 2 * sizeof(void*), old, &tmp);
                    g_patchedVtables.push_back(ovtbl);
                    patched++;
                    Log("[ddraw] patched %s vtable=%p", IIDS[i].name, ovtbl);
                }
            }
            PFN_REL rel = ovtbl ? (PFN_REL)ovtbl[2] : NULL; // Release
            if (rel) rel(other);
        }
    }
    Log("[ddraw] vtable patch done: %d tables (sdm=%s)", patched, isV2 ? "v2+" : "v1");
}

// ---------------------------------------------------------------------------
// 系统 ddraw.dll 的 IAT hook：拦截它内部的 ChangeDisplaySettings(Ex)A 切屏调用
// ---------------------------------------------------------------------------
// 现代 Windows 的 ddraw.dll 是兼容层(shim)，全屏切换不走 COM vtable，
// 而是它自己调用 USER32!ChangeDisplaySettingsExA/A。Hook 这一段才是根治。
typedef LONG (WINAPI *PFN_CDS_EXA)(const DEVMODEA*, LPCSTR, HWND, DWORD, LPVOID);
typedef LONG (WINAPI *PFN_CDS_A)(LPCSTR, DWORD);
typedef LONG (WINAPI *PFN_CDS_EXW)(const DEVMODEW*, LPCWSTR, HWND, DWORD, LPVOID);
typedef LONG (WINAPI *PFN_CDS_W)(LPCWSTR, DWORD);

static PFN_CDS_EXA g_realCDSExA = NULL;
static PFN_CDS_A   g_realCDSA   = NULL;
static int         g_cdsBlocked  = 0;

// Ex 版：dm 是 DEVMODEA/W 指针，dm==NULL 表示恢复桌面 -> 放行。
static BOOL ShouldBlockDevMode(const void* dm, DWORD flags)
{
    if (!g_cfg.blockSetDisplayMode) return FALSE;
    if (flags & CDS_RESET) return FALSE;
    return dm != NULL;
}

// 非 Ex 版：dev 是设备名字符串，不是 DEVMODE！
// 旧代码把 dev 当 DEVMODE 传，dev==NULL 时早早 return FALSE，
// 而 binkw32 播片头正是 ChangeDisplaySettingsA(NULL, CDS_FULLSCREEN)，
// 于是切屏一路放行 —— 这就是"窗口化启动仍闪一下独占全屏"的真凶。
// CDS_RESET 仍然放行，保证能恢复桌面。
static BOOL ShouldBlockDevice(const char* dev, DWORD flags)
{
    (void)dev;
    if (!g_cfg.blockSetDisplayMode) return FALSE;
    if (flags & CDS_RESET) return FALSE;
    return TRUE;
}

// 同上，W 版（dev 是宽字符串，判据一致）
static BOOL ShouldBlockDeviceW(const wchar_t* dev, DWORD flags)
{
    (void)dev;
    if (!g_cfg.blockSetDisplayMode) return FALSE;
    if (flags & CDS_RESET) return FALSE;
    return TRUE;
}

// 让 ChangeDisplaySettingsExA 变成 no-op：不切分辨率，返回"成功"
static LONG WINAPI HookChangeDisplaySettingsExA(const DEVMODEA* dm, LPCSTR dev,
                                                HWND hwnd, DWORD flags, LPVOID param)
{
    g_cdsBlocked++;
    if (dm) {
        Log("[display] ChangeDisplaySettingsExA BLOCKED %dx%d flags=0x%X",
            dm->dmPelsWidth, dm->dmPelsHeight, flags);
    } else {
        Log("[display] ChangeDisplaySettingsExA BLOCKED (NULL devmode) flags=0x%X", flags);
    }
    return DISP_CHANGE_SUCCESSFUL;
}

static LONG WINAPI HookChangeDisplaySettingsA(LPCSTR dev, DWORD flags)
{
    g_cdsBlocked++;
    Log("[display] ChangeDisplaySettingsA BLOCKED flags=0x%X", flags);
    return DISP_CHANGE_SUCCESSFUL;
}

// 遍历指定模块的所有 IAT 槽，把匹配 target 的替换成 detour
static int PatchModuleIat(HMODULE mod, const char* funcName,
                          void* detour, void** outOriginal)
{
    if (!mod) return 0;
    DWORD base = (DWORD)mod;
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    IMAGE_IMPORT_DESCRIPTOR* imp = (IMAGE_IMPORT_DESCRIPTOR*)
        (base + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    if (!imp || !nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].Size) return 0;

    int count = 0;
    for (; imp->Name; ++imp) {
        DWORD* thunk = (DWORD*)(base + imp->FirstThunk);
        if (!imp->FirstThunk) continue;
        for (; *thunk; ++thunk) {
            FARPROC target = GetProcAddress(GetModuleHandleA("user32.dll"), funcName);
            if (!target) return 0;
            // 已解析的 IAT 槽直接比较；未解析的(绑定导入)按 Ordinal/Name 跳过
            if ((DWORD)*thunk == (DWORD)target) {
                DWORD old = 0;
                if (VirtualProtect(thunk, 4, PAGE_READWRITE, &old)) {
                    if (outOriginal && !*outOriginal) *outOriginal = (void*)*thunk;
                    *thunk = (DWORD)detour;
                    DWORD tmp = 0;
                    VirtualProtect(thunk, 4, old, &tmp);
                    count++;
                }
            }
        }
    }
    return count;
}

// ---------------------------------------------------------------------------
// Inline hook USER32!ChangeDisplaySettingsExA / A 函数本体（最可靠的兜底）
// ---------------------------------------------------------------------------
// 为什么需要它：系统 ddraw.dll 用延迟加载+GetProcAddress 调切屏 API，
// 它的 IAT 槽是空的，PatchModuleIat 拦不到。直接 patch user32 的函数入口，
// 进程内所有调用（无论来自哪个模块）都会被拦下。
struct ApiHook {
    DWORD addr;
    BYTE  saved[16];   // 原函数前若干字节
    BYTE  tramp[32];   // 跳回原函数的跳板
    BOOL  ok;
};

static ApiHook g_cdsExHook;
static ApiHook g_cdsHook;
static ApiHook g_cdsExWHook;
static ApiHook g_cdsWHook;

// 生成 trampoline：保存的函数头 + jmp 回原函数 addr+len
static BOOL MakeTramp(ApiHook& h, DWORD addr, int len)
{
    h.addr = addr;
    DWORD old = 0;
    if (!VirtualProtect((void*)addr, len, PAGE_EXECUTE_READWRITE, &old)) return FALSE;
    memcpy(h.saved, (void*)addr, 16);
    memcpy(h.tramp, h.saved, len);
    h.tramp[len] = 0xE9;
    DWORD back = (DWORD)((DWORD_PTR)(addr + len) - (DWORD_PTR)(h.tramp + len + 5));
    memcpy(h.tramp + len + 1, &back, 4);
    DWORD tmp = 0;
    VirtualProtect((void*)addr, len, old, &tmp);
    return TRUE;
}

// 装 5 字节 near jmp 到 detour
static BOOL InstallApiHook(ApiHook& h, DWORD addr, void* detour)
{
    if (!MakeTramp(h, addr, 5)) return FALSE;
    DWORD old = 0;
    if (!VirtualProtect((void*)addr, 5, PAGE_EXECUTE_READWRITE, &old)) return FALSE;
    BYTE* p = (BYTE*)addr;
    p[0] = 0xE9;
    DWORD rel = (DWORD)((DWORD_PTR)detour - (DWORD_PTR)(addr + 5));
    memcpy(p + 1, &rel, 4);
    DWORD tmp = 0;
    VirtualProtect((void*)addr, 5, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), (void*)addr, 5);
    h.ok = TRUE;
    return TRUE;
}

static LONG WINAPI DetourCDSExA(const DEVMODEA* dm, LPCSTR dev, HWND hwnd, DWORD flags, LPVOID param)
{
    PFN_CDS_EXA orig = (PFN_CDS_EXA)(void*)g_cdsExHook.tramp;
    Log("[display] CDS_EXA ENTER tick=%lu dm=%p %dx%d flags=0x%X",
        GetTickCount(), dm, dm ? dm->dmPelsWidth : 0, dm ? dm->dmPelsHeight : 0, flags);
    if (ShouldBlockDevMode(dm, flags)) {
        g_cdsBlocked++;
        Log("[display] CDS_EXA BLOCKED %dx%d flags=0x%X",
            dm->dmPelsWidth, dm->dmPelsHeight, flags);
        return DISP_CHANGE_SUCCESSFUL;
    }
    return orig ? orig(dm, dev, hwnd, flags, param) : DISP_CHANGE_FAILED;
}

static LONG WINAPI DetourCDSA(LPCSTR dev, DWORD flags)
{
    PFN_CDS_A orig = (PFN_CDS_A)(void*)g_cdsHook.tramp;
    // 无条件记录：用来区分"没被调用"和"调用了但放行"
    Log("[display] CDS_A ENTER tick=%lu dev=%s flags=0x%X",
        GetTickCount(), dev ? dev : "(null)", flags);
    if (ShouldBlockDevice(dev, flags)) {
        g_cdsBlocked++;
        Log("[display] CDS_A BLOCKED dev=%s flags=0x%X", dev ? dev : "(null)", flags);
        return DISP_CHANGE_SUCCESSFUL;
    }
    return orig ? orig(dev, flags) : DISP_CHANGE_FAILED;
}

// W 版：现代 D3D/ddraw shim 真正走的路径（A 版会转 W，但直接调 W 就不会经过 A）
static LONG WINAPI DetourCDSExW(const DEVMODEW* dm, LPCWSTR dev, HWND hwnd, DWORD flags, LPVOID param)
{
    PFN_CDS_EXW orig = (PFN_CDS_EXW)(void*)g_cdsExWHook.tramp;
    Log("[display] CDS_EXW ENTER tick=%lu dm=%p %dx%d flags=0x%X",
        GetTickCount(), dm, dm ? (int)dm->dmPelsWidth : 0, dm ? (int)dm->dmPelsHeight : 0, flags);
    if (ShouldBlockDevMode(dm, flags)) {
        g_cdsBlocked++;
        Log("[display] CDS_EXW BLOCKED %dx%d flags=0x%X",
            dm->dmPelsWidth, dm->dmPelsHeight, flags);
        return DISP_CHANGE_SUCCESSFUL;
    }
    return orig ? orig(dm, dev, hwnd, flags, param) : DISP_CHANGE_FAILED;
}

static LONG WINAPI DetourCDSW(LPCWSTR dev, DWORD flags)
{
    PFN_CDS_W orig = (PFN_CDS_W)(void*)g_cdsWHook.tramp;
    Log("[display] CDS_W ENTER tick=%lu dev=%s flags=0x%X",
        GetTickCount(), dev ? "(set)" : "(null)", flags);
    if (ShouldBlockDeviceW(dev, flags)) {
        g_cdsBlocked++;
        Log("[display] CDS_W BLOCKED flags=0x%X", flags);
        return DISP_CHANGE_SUCCESSFUL;
    }
    return orig ? orig(dev, flags) : DISP_CHANGE_FAILED;
}

static void InstallDisplayHooks()
{
    HMODULE user32 = GetModuleHandleA("user32.dll");
    if (!user32) return;

    // 四个变体全 hook：无论调用方走 A/W、Ex/非Ex，最终都会被拦下。
    struct { const char* name; ApiHook* hook; void* detour; } specs[] = {
        { "ChangeDisplaySettingsExW", &g_cdsExWHook, (void*)DetourCDSExW },
        { "ChangeDisplaySettingsExA", &g_cdsExHook,  (void*)DetourCDSExA },
        { "ChangeDisplaySettingsW",   &g_cdsWHook,   (void*)DetourCDSW   },
        { "ChangeDisplaySettingsA",   &g_cdsHook,    (void*)DetourCDSA   },
    };
    for (size_t i = 0; i < sizeof(specs)/sizeof(specs[0]); ++i) {
        if (specs[i].hook->ok) continue;   // 幂等：DllMain 已装过就不再装
        void* p = GetProcAddress(user32, specs[i].name);
        if (p && InstallApiHook(*specs[i].hook, (DWORD)p, specs[i].detour))
            Log("[display] inline hooked %s @%p (tick=%lu)", specs[i].name, p, GetTickCount());
        else
            Log("[display] FAILED to hook %s @%p", specs[i].name, p);
    }
}

// ---------------------------------------------------------------------------
// 真 ddraw 加载 + 一次性初始化
// ---------------------------------------------------------------------------
template<typename T>
static T RealProc(const char* name)
{
    return g_realDDraw ? (T)GetProcAddress(g_realDDraw, name) : NULL;
}

static void EnsureInit()
{
    if (g_initialized) return;
    g_initialized = TRUE;

    GetDllDir(g_module);
    ReadConfig();
    if (!g_cfg.enabled || !IsTargetExe()) return;

    // 加载系统真 ddraw.dll（32 位进程会解析到 SysWOW64）
    char sysdir[MAX_PATH] = { 0 };
    GetSystemDirectoryA(sysdir, MAX_PATH);
    char realpath[MAX_PATH] = { 0 };
    _snprintf_s(realpath, MAX_PATH, _TRUNCATE, "%s\\ddraw.dll", sysdir);
    g_realDDraw = LoadLibraryA(realpath);
    if (!g_realDDraw) { Log("[init] failed to load real ddraw: %s", realpath); return; }
    Log("[init] real ddraw = %s", realpath);

    // 关键：inline hook USER32 的切屏函数本体（IAT hook 对延迟导入无效）。
    // 这是现代 Windows 上独占全屏的真正来源，无论何时调用都会被拦。
    if (g_cfg.blockSetDisplayMode) InstallDisplayHooks();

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
    HookIatByRva(g_hookShowCursor, RVA_IAT_ShowCursor,
                 "user32.dll", "ShowCursor", HookShowCursor);
    HookIatByRva(g_hookSetCursor, RVA_IAT_SetCursor,
                 "user32.dll", "SetCursor", HookSetCursor);

    DWORD textVa = (DWORD)GetModuleHandleA(NULL) + RVA_TEXT_KEY;
    InstallInline5(textVa, HookTextKey, g_hookTextKey);

    Log("[init] MC2Fix ddraw proxy ready (window=%d font=%ls text=%d)",
        g_cfg.windowMode, g_cfg.fontName, g_cfg.translation);
}

// ---------------------------------------------------------------------------
// 导出函数（转发到真 ddraw；Create/CreateEx 额外包装）
// ---------------------------------------------------------------------------
extern "C" {

HRESULT WINAPI DirectDrawCreate(GUID FAR* lpGUID, LPDIRECTDRAW FAR* lplpDD, IUnknown FAR* pUnkOuter)
{
    EnsureInit();
    typedef HRESULT (WINAPI *PFN)(GUID FAR*, LPDIRECTDRAW FAR*, IUnknown FAR*);
    PFN pfn = RealProc<PFN>("DirectDrawCreate");
    Log("[ddraw] DirectDrawCreate called");
    HRESULT hr = pfn ? pfn(lpGUID, lplpDD, pUnkOuter) : DDERR_GENERIC;
    if (SUCCEEDED(hr) && lplpDD) {
        WrapDirectDrawInterface(*lplpDD, FALSE); // v1: SetDisplayMode 3 参数
    }
    return hr;
}

HRESULT WINAPI DirectDrawCreateEx(GUID FAR* lpGUID, LPVOID FAR* lplpDD, REFIID iid, IUnknown FAR* pUnkOuter)
{
    EnsureInit();
    typedef HRESULT (WINAPI *PFN)(GUID FAR*, LPVOID FAR*, REFIID, IUnknown FAR*);
    PFN pfn = RealProc<PFN>("DirectDrawCreateEx");
    Log("[ddraw] DirectDrawCreateEx called");
    HRESULT hr = pfn ? pfn(lpGUID, lplpDD, iid, pUnkOuter) : DDERR_GENERIC;
    if (SUCCEEDED(hr) && lplpDD) {
        // IDirectDraw2/4/7 的 SetDisplayMode 均为 6 参数
        WrapDirectDrawInterface(*lplpDD, TRUE);
    }
    return hr;
}

HRESULT WINAPI DirectDrawCreateClipper(DWORD dwFlags, LPDIRECTDRAWCLIPPER FAR* lplpDDClipper,
                                       IUnknown FAR* pUnkOuter)
{
    EnsureInit();
    typedef HRESULT (WINAPI *PFN)(DWORD, LPDIRECTDRAWCLIPPER FAR*, IUnknown FAR*);
    PFN pfn = RealProc<PFN>("DirectDrawCreateClipper");
    return pfn ? pfn(dwFlags, lplpDDClipper, pUnkOuter) : DDERR_GENERIC;
}

HRESULT WINAPI DirectDrawEnumerateA(LPDDENUMCALLBACKA lpCallback, LPVOID lpContext)
{
    EnsureInit();
    typedef HRESULT (WINAPI *PFN)(LPDDENUMCALLBACKA, LPVOID);
    PFN pfn = RealProc<PFN>("DirectDrawEnumerateA");
    return pfn ? pfn(lpCallback, lpContext) : DDERR_GENERIC;
}

HRESULT WINAPI DirectDrawEnumerateW(LPDDENUMCALLBACKW lpCallback, LPVOID lpContext)
{
    EnsureInit();
    typedef HRESULT (WINAPI *PFN)(LPDDENUMCALLBACKW, LPVOID);
    PFN pfn = RealProc<PFN>("DirectDrawEnumerateW");
    return pfn ? pfn(lpCallback, lpContext) : DDERR_GENERIC;
}

HRESULT WINAPI DirectDrawEnumerateExA(LPDDENUMCALLBACKEXA lpCallback, LPVOID lpContext, DWORD dwFlags)
{
    EnsureInit();
    typedef HRESULT (WINAPI *PFN)(LPDDENUMCALLBACKEXA, LPVOID, DWORD);
    PFN pfn = RealProc<PFN>("DirectDrawEnumerateExA");
    return pfn ? pfn(lpCallback, lpContext, dwFlags) : DDERR_GENERIC;
}

HRESULT WINAPI DirectDrawEnumerateExW(LPDDENUMCALLBACKEXW lpCallback, LPVOID lpContext, DWORD dwFlags)
{
    EnsureInit();
    typedef HRESULT (WINAPI *PFN)(LPDDENUMCALLBACKEXW, LPVOID, DWORD);
    PFN pfn = RealProc<PFN>("DirectDrawEnumerateExW");
    return pfn ? pfn(lpCallback, lpContext, dwFlags) : DDERR_GENERIC;
}

DWORD WINAPI AcquireDDThreadLock()
{
    EnsureInit();
    typedef DWORD (WINAPI *PFN)();
    PFN pfn = RealProc<PFN>("AcquireDDThreadLock");
    return pfn ? pfn() : 0;
}

DWORD WINAPI ReleaseDDThreadLock()
{
    EnsureInit();
    typedef DWORD (WINAPI *PFN)();
    PFN pfn = RealProc<PFN>("ReleaseDDThreadLock");
    return pfn ? pfn() : 0;
}

DWORD WINAPI DDInternalLock(DWORD a, DWORD b)
{
    EnsureInit();
    typedef DWORD (WINAPI *PFN)(DWORD, DWORD);
    PFN pfn = RealProc<PFN>("DDInternalLock");
    return pfn ? pfn(a, b) : 0;
}

DWORD WINAPI DDInternalUnlock(DWORD a)
{
    EnsureInit();
    typedef DWORD (WINAPI *PFN)(DWORD);
    PFN pfn = RealProc<PFN>("DDInternalUnlock");
    return pfn ? pfn(a) : 0;
}

DWORD WINAPI CompleteCreateSysmemSurface(DWORD a)
{
    EnsureInit();
    typedef DWORD (WINAPI *PFN)(DWORD);
    PFN pfn = RealProc<PFN>("CompleteCreateSysmemSurface");
    return pfn ? pfn(a) : 0;
}

HRESULT WINAPI D3DParseUnknownCommand(LPVOID lpCmd, LPVOID* lpRetCmd)
{
    EnsureInit();
    typedef HRESULT (WINAPI *PFN)(LPVOID, LPVOID*);
    PFN pfn = RealProc<PFN>("D3DParseUnknownCommand");
    return pfn ? pfn(lpCmd, lpRetCmd) : E_FAIL;
}

} // extern "C"

// ---------------------------------------------------------------------------
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = hModule;
        DisableThreadLibraryCalls(hModule);
        // 不能在 DllMain 里 LoadLibrary（loader lock 死锁风险），
        // 但 patch 已加载的 user32 代码段是安全的，而且必须尽早做：
        // binkw32 在第一个导出函数被调用前就可能开始播片头并切屏。
        GetDllDir(g_module);
        ReadConfig();
        if (g_cfg.enabled && g_cfg.blockSetDisplayMode && IsTargetExe()) {
            // 决定性证据：DLL 被加载的这一刻，桌面分辨率是多少？
            // 若此处已经是 800x600，说明切屏发生在 ddraw.dll 加载之前（bink 片头），
            // 本进程内的 hook 永远来不及拦。
            DEVMODEA dmNow = { 0 };
            dmNow.dmSize = sizeof(dmNow);
            if (EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &dmNow)) {
                Log("[init] desktop at ddraw-attach = %lux%lu %lubpp (tick=%lu)",
                    dmNow.dmPelsWidth, dmNow.dmPelsHeight, dmNow.dmBitsPerPel,
                    GetTickCount());
            }
            InstallDisplayHooks();     // 用 GetProcAddress 拿到 user32 地址，无 LoadLibrary
            Log("[init] display hooks armed in DllMain (tick=%lu)", GetTickCount());
        }
        // 其余初始化仍延迟到第一个导出函数（EnsureInit）。
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_log) { fclose(g_log); g_log = NULL; }
    }
    return TRUE;
}
