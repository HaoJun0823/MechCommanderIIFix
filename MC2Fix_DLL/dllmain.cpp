// MC2Hook.asi — 字体接管 + 鼠标修复 + 显示链路只读诊断
// 非官方个人作品，未获游戏官方授权；禁止商业使用。
// ============================================================================
// 目标：Mc2Rel_Crack.exe（明文构建，ImageBase 0x00400000）
//
// 保留（已验证正常，不动逻辑）：
//   hook CreateFontIndirectA IAT，仅"華康新儷粗黑" -> Microsoft YaHei + GB2312
//
// 本次新增：
//   1) [修复] IAT hook SetCursor(0x66F458)：hCursor==NULL 时换成 IDC_ARROW。
//      鼠标消失真凶 = sub_5B621F 处 push 0 -> SetCursor(NULL)，走主程序 IAT。
//      纯增益，不影响游戏任何逻辑。
//   2) [只读诊断] 记录但不修改：
//      - sub_5C9E70 (SetCooperativeLevel 封装) 的 flags / caller / hr
//      - _BinkOpen@8（动画开始时间点）
//      - ChangeDisplaySettingsA/W/ExA/ExW（分辨率切换）
//      - ClipCursor（鼠标锁定矩形）
//      目的：钉死"启动闪一次独占"的精确来源与时序。
//      绝不改 flags —— 之前 17->8 会 DDERR_SURFACELOST 死循环，不再重蹈。
// ============================================================================
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <intrin.h>

// ---- 硬编码地址（Mc2Rel_Crack.exe, ImageBase 0x00400000）----
static const DWORD RVA_IAT_CreateFont = 0x0026F05C;  // gdi32!CreateFontIndirectA
static const DWORD RVA_IAT_SetCursor  = 0x0026F458;  // user32!SetCursor
static const DWORD RVA_IAT_ClipCursor = 0x0026F4D8;  // user32!ClipCursor
static const DWORD RVA_IAT_BinkOpen   = 0x0026F590;  // binkw32!_BinkOpen@8
static const DWORD RVA_IAT_SetWindowPos = 0x0026F4E4;  // user32!SetWindowPos
static const DWORD RVA_IAT_BitBlt   = 0x0026F054;  // gdi32!BitBlt (present GDI 路径)
static const DWORD RVA_HWWND          = 0x0035B0F0;  // 全局 hWnd (dword_75B0F0)，游戏主窗口句柄
// 渲染分辨率全局（改这些可让 sub_59A8B0 按新尺寸建表面）
static const DWORD RVA_wSrc           = 0x0034AC08;  // dword_74AC08
static const DWORD RVA_cy             = 0x0034AC0C;  // dword_74AC0C
static const DWORD RVA_74BD4C         = 0x0034BD4C;  // 缓存的 wSrc
static const DWORD RVA_74BD48         = 0x0034BD48;  // 缓存的 cy
static const DWORD RVA_6B3748         = 0x002B3748;  // 宽度档位（0=用 wSrc 原值）
static const DWORD RVA_SCL           = 0x001C9E70;  // sub_5C9E70 (SetCooperativeLevel 封装)
static const BYTE  SCL_PROLOGUE[6]   = { 0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x0C };

// 独占消除：sub_598EF0(独占初始化) 入口 -> sub_598C30(纯窗口初始化 EnterWindowMode)
// 两者签名兼容（__usercall(char), cdecl 调用者清理栈），可直接 6 字节 tail-jump。
static const DWORD RVA_FULLINIT      = 0x00198EF0;  // sub_598EF0
static const DWORD RVA_WINDOWINIT    = 0x00198C30;  // sub_598C30
static const BYTE  FULLINIT_PROLOGUE[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10 }; // push ebp; mov ebp,esp; sub esp,0x10

static DWORD g_base = 0x00400000;   // 运行时取主模块实际基址（防 ASLR）

// ---- 日志 ----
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
    fprintf(g_log, "[%02d:%02d:%02d.%03d | +%6lu | d+%4lu | #%05lu] ",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
            now - g_t0, now - g_tLast, g_seq);
    g_tLast = now; g_seq++;
    va_list ap; va_start(ap, fmt);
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
    FILE* f = _wfopen(g_logPath, L"w");   // 启动清空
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
static BOOL  g_fontEnabled = TRUE;
static BOOL  g_fixCursorNull = TRUE;   // [Mouse] FixNull=1
static BOOL  g_diagDisplay = TRUE;     // [Diag] Display=1 (总开关)
static BOOL  g_diagScl = FALSE, g_diagCds = FALSE, g_diagBink = FALSE, g_diagClip = FALSE;
static BOOL  g_noExclusive = FALSE;    // [Display] NoExclusive=1 -> 独占初始化重定向到窗口初始化
static BOOL  g_borderless = FALSE;     // [Display] Borderless=1 -> 主窗口无边框铺满主屏
static int   g_forceW = 0, g_forceH = 0;  // [Resolution] ForceW/ForceH -> 覆盖渲染尺寸
static BOOL  g_stretch = FALSE;        // [Stretch] Enabled=1 -> present Blt 拉伸 backbuffer 铺满窗口
static int   g_stretchMode = 1;        // [Stretch] Mode: 1=拉伸到窗口客户区(铺满), 0=不拉伸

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
        int hi = HexVal(s[0]); if (hi < 0) break; s++;
        if (!*s) break;
        int lo = HexVal(s[0]); if (lo < 0) break; s++;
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
    GetPrivateProfileStringA("Font", "ReplaceFace", "Microsoft YaHei",
        g_replaceFace, sizeof(g_replaceFace), iniA);
    g_charSet = GetPrivateProfileIntA("Font", "CharSet", 134, iniA);
    g_fontEnabled = GetPrivateProfileIntA("Font", "Enabled", 1, iniA) ? TRUE : FALSE;
    g_targetLen = ParseHex(hex, g_targetFace, sizeof(g_targetFace));

    g_fixCursorNull = GetPrivateProfileIntA("Mouse", "FixNull", 1, iniA) ? TRUE : FALSE;
    g_noExclusive   = GetPrivateProfileIntA("Display", "NoExclusive", 0, iniA) ? TRUE : FALSE;
    g_borderless    = GetPrivateProfileIntA("Display", "Borderless", 0, iniA) ? TRUE : FALSE;
    g_forceW        = GetPrivateProfileIntA("Resolution", "ForceW", 0, iniA);
    g_forceH        = GetPrivateProfileIntA("Resolution", "ForceH", 0, iniA);
    g_stretch       = GetPrivateProfileIntA("Stretch", "Enabled", 0, iniA) ? TRUE : FALSE;
    g_stretchMode   = GetPrivateProfileIntA("Stretch", "Mode", 1, iniA);
    g_diagDisplay   = GetPrivateProfileIntA("Diag",  "Display", 1, iniA) ? TRUE : FALSE;
    g_diagScl  = g_diagDisplay && GetPrivateProfileIntA("Diag", "SCL",  0, iniA) ? TRUE : FALSE;
    g_diagCds  = g_diagDisplay && GetPrivateProfileIntA("Diag", "CDS",  0, iniA) ? TRUE : FALSE;
    g_diagBink = g_diagDisplay && GetPrivateProfileIntA("Diag", "Bink", 0, iniA) ? TRUE : FALSE;
    g_diagClip = g_diagDisplay && GetPrivateProfileIntA("Diag", "Clip", 0, iniA) ? TRUE : FALSE;

    Log("[cfg] font=%d replace='%s' cs=%d targetLen=%d | FixNull=%d DiagDisplay=%d",
        g_fontEnabled, g_replaceFace, g_charSet, g_targetLen, g_fixCursorNull, g_diagDisplay);
}

// ===========================================================================
// 1) 字体接管（保留，日志降频）
// ===========================================================================
typedef HFONT (WINAPI *PFN_CreateFontIndirectA)(const LOGFONTA*);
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
    if (g_fontEnabled && IsTargetFace(lf)) {
        LOGFONTA mod = *lf;
        memset(mod.lfFaceName, 0, sizeof(mod.lfFaceName));
        strncpy_s(mod.lfFaceName, LF_FACESIZE, g_replaceFace, _TRUNCATE);
        mod.lfCharSet = (BYTE)g_charSet;
        // 降频：前 5 条 + 每 2000 条记一次，避免淹没诊断日志
        if (g_fixCount < 5 || g_fixCount % 2000 == 0)
            Log("[FONT] fix#%d cs %d->%d h=%d caller=0x%08X",
                g_fixCount, lf->lfCharSet, g_charSet, lf->lfHeight,
                (DWORD)(DWORD_PTR)_ReturnAddress());
        g_fixCount++;
        return g_origCreateFont ? g_origCreateFont(&mod) : NULL;
    }
    if (g_passCount < 6) {
        g_passCount++;
        Log("[FONT] pass '%s' cs=%d h=%d (unchanged)",
            lf ? lf->lfFaceName : "(null)", lf ? lf->lfCharSet : -1, lf ? lf->lfHeight : 0);
    }
    return g_origCreateFont ? g_origCreateFont(lf) : NULL;
}

// ===========================================================================
// 通用 IAT hook
// ===========================================================================
struct IatSlot { DWORD va; void* orig; BOOL ok; };
static IatSlot g_slotCreateFont, g_slotSetCursor, g_slotClipCursor, g_slotBinkOpen, g_slotSetWindowPos;

// 主屏矩形（在 DllMain 早期缓存，detour 里不调用 EnumDisplayMonitors）
static RECT g_primaryMonitor = { 0, 0, 0, 0 };
static void CachePrimaryMonitor()
{
    g_primaryMonitor.left = 0; g_primaryMonitor.top = 0;
    g_primaryMonitor.right = GetSystemMetrics(SM_CXSCREEN);
    g_primaryMonitor.bottom = GetSystemMetrics(SM_CYSCREEN);
    Log("[BORDER] primary monitor = (%d,%d)-(%d,%d) %dx%d",
        g_primaryMonitor.left, g_primaryMonitor.top,
        g_primaryMonitor.right, g_primaryMonitor.bottom,
        g_primaryMonitor.right - g_primaryMonitor.left,
        g_primaryMonitor.bottom - g_primaryMonitor.top);
}

static BOOL HookIat(IatSlot& s, DWORD rva, const char* expectMod,
                    const char* expectFunc, void* detour)
{
    DWORD va = g_base + rva;
    s.va = va;
    DWORD* slot = (DWORD*)va;
    void* actual = (void*)*slot;
    HMODULE m = GetModuleHandleA(expectMod);
    void* expect = m ? (void*)GetProcAddress(m, expectFunc) : NULL;
    Log("[IAT] %s!%s slot=0x%08X actual=%p expect=%p %s",
        expectMod, expectFunc, va, actual, expect,
        (expect && actual != expect) ? "MISMATCH!" : "");
    if (!actual) return FALSE;
    s.orig = actual;
    DWORD old = 0;
    if (!VirtualProtect(slot, 4, PAGE_READWRITE, &old)) return FALSE;
    *slot = (DWORD)detour;
    DWORD tmp = 0;
    VirtualProtect(slot, 4, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), slot, 4);
    s.ok = TRUE;
    return TRUE;
}

// ===========================================================================
// 2) 鼠标修复：SetCursor(NULL) -> IDC_ARROW
// ===========================================================================
typedef HCURSOR (WINAPI *PFN_SetCursor)(HCURSOR);
static int g_nullHits = 0;
static HCURSOR WINAPI HookSetCursor(HCURSOR hCursor)
{
    if (!hCursor && g_fixCursorNull) {
        DWORD caller = (DWORD)(DWORD_PTR)_ReturnAddress();
        if (g_nullHits < 40)
            Log("[MOUSE] SetCursor(NULL) hit#%d caller=0x%08X tid=%u -> IDC_ARROW",
                ++g_nullHits, caller, GetCurrentThreadId());
        hCursor = LoadCursorA(NULL, IDC_ARROW);
    }
    PFN_SetCursor orig = (PFN_SetCursor)g_slotSetCursor.orig;
    return orig ? orig(hCursor) : NULL;
}

// ===========================================================================
// 5) 无边框铺满主屏：hook 主程序 SetWindowPos，把主窗口钉在主屏并铺满
//    游戏全局 hWnd 存于 dword_75B0F0；sub_598C30 / sub_599770 会调用
//    SetWindowPos(GWL) 调整主窗口。这里只针对该 hWnd，强制铺满主屏。
//    注意：DirectDraw 表面尺寸由 wSrc×cy 决定，窗口放大后若画面只占一角，
//    需另行同步 surface 尺寸（见后续探针结果）。
// ===========================================================================
typedef BOOL (WINAPI *PFN_SetWindowPos)(HWND, HWND, int, int, int, int, UINT);
static HWND GetGameHwnd()
{
    DWORD* p = (DWORD*)(g_base + RVA_HWWND);
    return (HWND)(DWORD_PTR)*p;
}
static int g_borderHits = 0;
static BYTE* g_resDet = NULL;   // 分辨率 detour 基址，计数器在 +0x60（供稍后安全读日志）
// 渲染尺寸覆盖已改由 InstallResHook() 在 0x5989A8 建表面前完成，
// 不再在 SetWindowPos 里 late-write（那个时机已实证太晚，且会与表面尺寸不一致）。
static BOOL WINAPI HookSetWindowPos(HWND hWnd, HWND hWndInsertAfter,
                                     int x, int y, int cx, int cy, UINT uFlags)
{
    HWND gameHwnd = GetGameHwnd();
    if (g_borderless && gameHwnd && hWnd == gameHwnd) {
        DWORD caller = (DWORD)(DWORD_PTR)_ReturnAddress();
        // sub_598C30 里 SetWindowPos 只负责摆窗口；渲染尺寸由 InstallResHook() 在建表面前覆盖
        // 强制无边框样式（WS_POPUP）；窗口模式下游戏用带边框样式 0x10CB0000
        if (!(GetWindowLongA(hWnd, GWL_STYLE) & WS_POPUP)) {
            SetWindowLongA(hWnd, GWL_STYLE, WS_POPUP | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN);
        }
        // 铺满主屏
        x = g_primaryMonitor.left;
        y = g_primaryMonitor.top;
        cx = g_primaryMonitor.right - g_primaryMonitor.left;
        cy = g_primaryMonitor.bottom - g_primaryMonitor.top;
        uFlags = SWP_FRAMECHANGED | SWP_NOZORDER | SWP_SHOWWINDOW;
        if (g_borderHits < 12) {
            DWORD detHits = g_resDet ? *(DWORD*)(g_resDet + 0x60) : 0xFFFFFFFF;
            DWORD curW = *(DWORD*)(g_base + RVA_wSrc);
            DWORD curH = *(DWORD*)(g_base + RVA_cy);
            Log("[BORDER] hit#%d caller=0x%08X hwnd=%p -> (%d,%d %dx%d) style=0x%08X "
                "| RES detHits=%u wSrc=%d cy=%d",
                ++g_borderHits, caller, hWnd, x, y, cx, cy, GetWindowLongA(hWnd, GWL_STYLE),
                detHits, curW, curH);
        }
    }
    PFN_SetWindowPos orig = (PFN_SetWindowPos)g_slotSetWindowPos.orig;
    return orig ? orig(hWnd, hWndInsertAfter, x, y, cx, cy, uFlags) : FALSE;
}

// ===========================================================================
// 3a) 只读诊断：ClipCursor
// ===========================================================================
typedef BOOL (WINAPI *PFN_ClipCursor)(const RECT*);
static int g_clipHits = 0;
static BOOL WINAPI HookClipCursor(const RECT* r)
{
    if (g_diagDisplay && g_clipHits < 20) {
        DWORD caller = (DWORD)(DWORD_PTR)_ReturnAddress();
        if (r)
            Log("[CLIP] hit#%d caller=0x%08X rect=(%d,%d)-(%d,%d) %dx%d",
                ++g_clipHits, caller, r->left, r->top, r->right, r->bottom,
                r->right - r->left, r->bottom - r->top);
        else
            Log("[CLIP] hit#%d caller=0x%08X rect=NULL (unlock)", ++g_clipHits, caller);
    }
    PFN_ClipCursor orig = (PFN_ClipCursor)g_slotClipCursor.orig;
    return orig ? orig(r) : FALSE;
}

// ===========================================================================
// 3b) 只读诊断：BinkOpen（动画开始时间点）
// ===========================================================================
typedef void* (__stdcall *PFN_BinkOpen)(const char*, DWORD);
static void* __stdcall HookBinkOpen(const char* file, DWORD flags)
{
    if (g_diagDisplay)
        Log("[BINK] BinkOpen('%s') flags=0x%X caller=0x%08X",
            file ? file : "(null)", flags, (DWORD)(DWORD_PTR)_ReturnAddress());
    PFN_BinkOpen orig = (PFN_BinkOpen)g_slotBinkOpen.orig;
    return orig ? orig(file, flags) : NULL;
}

// ===========================================================================
// 3c) 只读诊断：inline hook sub_5C9E70 (SCL) —— 只记录，不改 flags
// ===========================================================================
typedef int (__stdcall *PFN_SCL)(void*, void*, DWORD);
struct InlineHook6 { DWORD va; BYTE orig[6]; BYTE* tramp; BOOL ok; };
static InlineHook6 g_sclHook;
static int g_sclHits = 0;

static int __stdcall DetourSCL(void* pDD, void* hwnd, DWORD flags)
{
    DWORD caller = (DWORD)(DWORD_PTR)_ReturnAddress();
    PFN_SCL orig = (PFN_SCL)g_sclHook.tramp;
    int hr = orig ? orig(pDD, hwnd, flags) : 0x80004005;
    if (g_diagDisplay && g_sclHits < 60) {
        g_sclHits++;
        Log("[SCL] hit#%d flags=0x%X caller=0x%08X hwnd=%p hr=0x%08X",
            g_sclHits, flags, caller, hwnd, hr);
    }
    return hr;
}
static BOOL InstallSCLHook()
{
    DWORD va = g_base + RVA_SCL;
    BYTE* p = (BYTE*)va;
    memcpy(g_sclHook.orig, p, 6);
    Log("[SCL] prologue @0x%08X: %02X %02X %02X %02X %02X %02X",
        va, p[0], p[1], p[2], p[3], p[4], p[5]);
    if (memcmp(g_sclHook.orig, SCL_PROLOGUE, 6) != 0) {
        Log("[SCL] prologue mismatch -> skip (no modification)");
        return FALSE;
    }
    g_sclHook.tramp = (BYTE*)VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!g_sclHook.tramp) return FALSE;
    memcpy(g_sclHook.tramp, g_sclHook.orig, 6);
    g_sclHook.tramp[6] = 0xE9;
    DWORD back = (DWORD)((DWORD_PTR)(p + 6) - (DWORD_PTR)(g_sclHook.tramp + 7));
    memcpy(g_sclHook.tramp + 7, &back, 4);

    BYTE patch[6];
    patch[0] = 0xE9;
    DWORD rel = (DWORD)((DWORD_PTR)DetourSCL - (DWORD_PTR)(p + 5));
    memcpy(patch + 1, &rel, 4);
    patch[5] = 0x90;
    DWORD old = 0;
    if (!VirtualProtect(p, 6, PAGE_EXECUTE_READWRITE, &old)) return FALSE;
    memcpy(p, patch, 6);
    DWORD tmp = 0;
    VirtualProtect(p, 6, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), p, 6);
    g_sclHook.ok = TRUE;
    Log("[SCL] readonly hook installed @0x%08X", va);
    return TRUE;
}

// ===========================================================================
// 3d) 只读诊断：user32!ChangeDisplaySettings A/W/ExA/ExW
// ===========================================================================
struct ApiHook { DWORD addr; BYTE saved[16]; BYTE tramp[32]; BOOL ok; };
static ApiHook g_cdsA, g_cdsW, g_cdsExA, g_cdsExW;
static int g_cdsHits = 0;

typedef LONG (WINAPI *PFN_CDS_A)(LPCSTR, DWORD);
typedef LONG (WINAPI *PFN_CDS_W)(LPCWSTR, DWORD);
typedef LONG (WINAPI *PFN_CDS_EXA)(const DEVMODEA*, LPCSTR, HWND, DWORD, LPVOID);
typedef LONG (WINAPI *PFN_CDS_EXW)(const DEVMODEW*, LPCWSTR, HWND, DWORD, LPVOID);

static void MakeTramp(ApiHook& h, DWORD addr, int len)
{
    h.addr = addr;
    DWORD old = 0;
    if (!VirtualProtect((void*)addr, len, PAGE_EXECUTE_READWRITE, &old)) return;
    memcpy(h.saved, (void*)addr, 16);
    memcpy(h.tramp, h.saved, len);
    h.tramp[len] = 0xE9;
    DWORD back = (DWORD)((DWORD_PTR)(addr + len) - (DWORD_PTR)(h.tramp + len + 5));
    memcpy(h.tramp + len + 1, &back, 4);
    DWORD tmp = 0;
    VirtualProtect((void*)addr, len, old, &tmp);
}
static void InstallApiHook(ApiHook& h, DWORD addr, void* detour)
{
    MakeTramp(h, addr, 5);
    DWORD old = 0;
    if (!VirtualProtect((void*)addr, 5, PAGE_EXECUTE_READWRITE, &old)) return;
    BYTE* p = (BYTE*)addr;
    p[0] = 0xE9;
    DWORD rel = (DWORD)((DWORD_PTR)detour - (DWORD_PTR)(addr + 5));
    memcpy(p + 1, &rel, 4);
    DWORD tmp = 0;
    VirtualProtect((void*)addr, 5, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), (void*)addr, 5);
    h.ok = TRUE;
    Log("[CDS] readonly hook @0x%08X", addr);
}
static LONG WINAPI DetourCDSA(LPCSTR dev, DWORD flags)
{
    if (g_diagDisplay && g_cdsHits < 60)
        Log("[CDS] A dev=%s flags=0x%X caller=0x%08X",
            dev ? dev : "(null)", flags, (DWORD)(DWORD_PTR)_ReturnAddress());
    g_cdsHits++;
    PFN_CDS_A orig = (PFN_CDS_A)(void*)g_cdsA.tramp;
    return orig ? orig(dev, flags) : DISP_CHANGE_FAILED;
}
static LONG WINAPI DetourCDSW(LPCWSTR dev, DWORD flags)
{
    if (g_diagDisplay && g_cdsHits < 60)
        Log("[CDS] W flags=0x%X caller=0x%08X", flags, (DWORD)(DWORD_PTR)_ReturnAddress());
    g_cdsHits++;
    PFN_CDS_W orig = (PFN_CDS_W)(void*)g_cdsW.tramp;
    return orig ? orig(dev, flags) : DISP_CHANGE_FAILED;
}
static LONG WINAPI DetourCDSExA(const DEVMODEA* dm, LPCSTR dev, HWND hwnd, DWORD flags, LPVOID param)
{
    if (g_diagDisplay && g_cdsHits < 60) {
        if (dm) Log("[CDS] ExA %dx%d %dbpp flags=0x%X hwnd=%p caller=0x%08X",
                   dm->dmPelsWidth, dm->dmPelsHeight, dm->dmBitsPerPel, flags, hwnd,
                   (DWORD)(DWORD_PTR)_ReturnAddress());
        else Log("[CDS] ExA NULL flags=0x%X caller=0x%08X", flags, (DWORD)(DWORD_PTR)_ReturnAddress());
    }
    g_cdsHits++;
    PFN_CDS_EXA orig = (PFN_CDS_EXA)(void*)g_cdsExA.tramp;
    return orig ? orig(dm, dev, hwnd, flags, param) : DISP_CHANGE_FAILED;
}
static LONG WINAPI DetourCDSExW(const DEVMODEW* dm, LPCWSTR dev, HWND hwnd, DWORD flags, LPVOID param)
{
    if (g_diagDisplay && g_cdsHits < 60) {
        if (dm) Log("[CDS] ExW %dx%d %dbpp flags=0x%X hwnd=%p caller=0x%08X",
                   dm->dmPelsWidth, dm->dmPelsHeight, dm->dmBitsPerPel, flags, hwnd,
                   (DWORD)(DWORD_PTR)_ReturnAddress());
        else Log("[CDS] ExW NULL flags=0x%X caller=0x%08X", flags, (DWORD)(DWORD_PTR)_ReturnAddress());
    }
    g_cdsHits++;
    PFN_CDS_EXW orig = (PFN_CDS_EXW)(void*)g_cdsExW.tramp;
    return orig ? orig(dm, dev, hwnd, flags, param) : DISP_CHANGE_FAILED;
}
static void InstallCDSHooks()
{
    HMODULE u = GetModuleHandleA("user32.dll");
    if (!u) return;
    struct Spec { const char* n; ApiHook* h; void* d; } specs[] = {
        { "ChangeDisplaySettingsA",   &g_cdsA,   (void*)DetourCDSA   },
        { "ChangeDisplaySettingsW",   &g_cdsW,   (void*)DetourCDSW   },
        { "ChangeDisplaySettingsExA", &g_cdsExA, (void*)DetourCDSExA },
        { "ChangeDisplaySettingsExW", &g_cdsExW, (void*)DetourCDSExW },
    };
    for (int i = 0; i < 4; i++) {
        void* p = GetProcAddress(u, specs[i].n);
        if (p) InstallApiHook(*specs[i].h, (DWORD)p, specs[i].d);
    }
}

// 6) 渲染分辨率覆盖：hook sub_598220 入口，改写其 stdcall 参数 a1(wSrc)/a2(cy)
//    sub_598220 是游戏官方分辨率设置入口（16 处调用：配置加载 + 选项菜单），
//    它写 wSrc/cy/74BD4C/74BD48 并把 dword_6B3748 清零（=用缓存分支）。
//    sub_598C30 每次显示初始化都按 dword_6B3748 重算 wSrc/cy：
//      - 0 -> 用缓存 74BD4C/48（正是 sub_598220 写的）
//      - 1600 -> 硬编码 1600x1200（4:3！这就是 cy 变 1200 的原因）
//    因此用"非白名单宽度"（如 1920）让 sub_5989A0 的 switch 落到 default
//    并把 6B3748=0，从而稳定走缓存分支，避免 4:3 强制。
//    入口 0x598220: A1 08 AC 74 00 = mov eax,[wSrc]（5 字节，正好放 E9 rel32）。
//    detour 改 [esp+4]/[esp+8] 后执行原指令，跳回 0x598225。纯机器码，
//    不调任何 C 函数 —— 规避 SCL inline hook 崩溃根因。
static const DWORD RVA_RES_SETTER   = 0x00198220;  // sub_598220 入口
static const DWORD RVA_RES_NEXT     = 0x00198225;  // 原第 2 条指令
static const BYTE  RES_SETTER_PROLOGUE[5] = { 0xA1, 0x08, 0xAC, 0x74, 0x00 };

static void EmitU32(BYTE* p, DWORD v) { memcpy(p, &v, 4); }
static BOOL InstallResHook()
{
    if (g_forceW <= 0 || g_forceH <= 0) {
        Log("[RES] ForceW/ForceH not set -> skip");
        return FALSE;
    }
    DWORD va = g_base + RVA_RES_SETTER;
    BYTE* p = (BYTE*)va;
    Log("[RES] hook @0x%08X bytes=%02X %02X %02X %02X %02X",
        va, p[0], p[1], p[2], p[3], p[4]);
    if (memcmp(p, RES_SETTER_PROLOGUE, 5) != 0) {
        Log("[RES] prologue mismatch -> skip (no modification)");
        return FALSE;
    }

    DWORD aW = g_base + RVA_wSrc;   // 原指令 mov eax,[wSrc] 的绝对地址
    DWORD W = (DWORD)g_forceW, H = (DWORD)g_forceH;
    DWORD back = g_base + RVA_RES_NEXT;   // 0x598225

    BYTE* det = (BYTE*)VirtualAlloc(NULL, 128, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!det) { Log("[RES] VirtualAlloc failed"); return FALSE; }
    g_resDet = det;
    *(DWORD*)(det + 0x60) = 0;   // 诊断计数器：detour 每次命中 +1（纯内存写）
    int n = 0;
    det[n++] = 0xFF; det[n++] = 0x05; EmitU32(det + n, (DWORD)(det + 0x60)); n += 4;  // inc [counter]
    det[n++] = 0xC7; det[n++] = 0x44; det[n++] = 0x24; det[n++] = 0x04;
    EmitU32(det + n, W); n += 4;                                    // mov dword ptr [esp+4], W  (arg_0)
    det[n++] = 0xC7; det[n++] = 0x44; det[n++] = 0x24; det[n++] = 0x08;
    EmitU32(det + n, H); n += 4;                                    // mov dword ptr [esp+8], H  (arg_4)
    det[n++] = 0xA1; EmitU32(det + n, aW); n += 4;                  // mov eax,[wSrc] 原指令
    det[n++] = 0xE9;                                                // jmp back -> 0x598225
    DWORD rel = back - (DWORD)(DWORD_PTR)(det + n + 4);
    EmitU32(det + n, rel); n += 4;

    BYTE patch[5];
    patch[0] = 0xE9;
    LONG prel = (LONG)((DWORD_PTR)det - (DWORD_PTR)(p + 5));
    memcpy(patch + 1, &prel, 4);
    DWORD old = 0;
    if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old)) {
        Log("[RES] VirtualProtect failed"); return FALSE;
    }
    memcpy(p, patch, 5);
    DWORD tmp = 0;
    VirtualProtect(p, 5, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), p, 5);
    Log("[RES] INSTALLED %dx%d detour@%p @0x%08X len=%d (rewrite sub_598220 a1/a2)",
        g_forceW, g_forceH, det, va, n);
    return TRUE;
}

// ===========================================================================
// 4) 独占消除：把 sub_598EF0(独占初始化) 入口 tail-jump 到 sub_598C30(窗口初始化)
//    纯数据 patch，detour 是游戏自己的函数，不调用本 DLL 任何代码 -> 不会像
//    SCL inline hook 那样在显示初始化早期崩溃。带 ini 开关可一键回退。
// ===========================================================================
static BOOL InstallNoExclusiveRedirect()
{
    DWORD va  = g_base + RVA_FULLINIT;
    DWORD dst = g_base + RVA_WINDOWINIT;
    BYTE* p = (BYTE*)va;
    Log("[DEXCL] prologue @0x%08X: %02X %02X %02X %02X %02X %02X -> dst 0x%08X",
        va, p[0], p[1], p[2], p[3], p[4], p[5], dst);
    if (memcmp(p, FULLINIT_PROLOGUE, 6) != 0) {
        Log("[DEXCL] prologue mismatch -> skip (no modification)");
        return FALSE;
    }

    BYTE patch[6];
    patch[0] = 0xE9;
    LONG rel = (LONG)(dst - (va + 5));   // E9 rel32: 目标 = 下条指令(va+5) + rel
    memcpy(patch + 1, &rel, 4);
    patch[5] = 0x90;
    DWORD old = 0;
    if (!VirtualProtect(p, 6, PAGE_EXECUTE_READWRITE, &old)) {
        Log("[DEXCL] VirtualProtect failed");
        return FALSE;
    }
    memcpy(p, patch, 6);
    DWORD tmp = 0;
    VirtualProtect(p, 6, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), p, 6);
    Log("[DEXCL] INSTALLED sub_598EF0 -> sub_598C30 (rel=%ld): no SCL(17)", rel);
    return TRUE;
}

// ===========================================================================
// 7) present 拉伸：hook gdi32!BitBlt (IAT @0x26F054)
//    实机调查(mc2stretch 静态 + 计数器动态)证实：当前 dword_74BD70(DDraw primary)=0，
//    sub_599540 走 GDI 路径：BitBlt(窗口DC, 0,0,wSrc,cy, backbufDC, 0,0, SRCCOPY)
//    —— 1:1 拷贝，画面贴左上角。sub_5CA1C0(DDraw Blt)只在启动调3次，非 present 主路。
//    这里把"目标是主窗口DC + 尺寸恰为 wSrc×cy"的 BitBlt 改调 StretchBlt，
//    拉伸到客户区(2560x1440)铺满。其余 BitBlt(游戏内部控件/离屏)一律放行。
// ===========================================================================
typedef BOOL (WINAPI *PFN_BitBlt)(HDC,int,int,int,int,HDC,int,int,DWORD);
typedef BOOL (WINAPI *PFN_StretchBlt)(HDC,int,int,int,int,HDC,int,int,int,int,DWORD);
static IatSlot g_slotBitBlt;
static PFN_StretchBlt g_pfnStretchBlt = NULL;
static int g_bltStretched = 0;
static BOOL WINAPI HookBitBlt(HDC hdcDest, int xDest, int yDest, int wDest, int hDest,
                              HDC hdcSrc, int xSrc, int ySrc, DWORD rop)
{
    HWND gameHwnd = GetGameHwnd();
    int wantW = *(int*)(g_base + RVA_wSrc);
    int wantH = *(int*)(g_base + RVA_cy);
    // 判定 present：目标 DC 属于游戏主窗口，且拷贝尺寸 == 当前 backbuffer 尺寸
    if (g_stretch && g_pfnStretchBlt && gameHwnd && hdcDest &&
        wDest == wantW && hDest == wantH && WindowFromDC(hdcDest) == gameHwnd)
    {
        int cw = g_primaryMonitor.right - g_primaryMonitor.left;
        int ch = g_primaryMonitor.bottom - g_primaryMonitor.top;
        if (g_bltStretched < 8)
            Log("[STRETCH] BitBlt %dx%d -> StretchBlt %dx%d caller=0x%08X",
                wDest, hDest, cw, ch, (DWORD)(DWORD_PTR)_ReturnAddress());
        g_bltStretched++;
        return g_pfnStretchBlt(hdcDest, 0, 0, cw, ch, hdcSrc, xSrc, ySrc, wantW, wantH, rop);
    }
    PFN_BitBlt orig = (PFN_BitBlt)g_slotBitBlt.orig;
    return orig ? orig(hdcDest, xDest, yDest, wDest, hDest, hdcSrc, xSrc, ySrc, rop) : FALSE;
}

// ---- 入口 ----
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        if (!IsTargetExe()) return TRUE;
        g_t0 = g_tLast = GetTickCount();
        HMODULE mainMod = GetModuleHandleA(NULL);
        if (mainMod) g_base = (DWORD)mainMod;
        InitPaths(hModule);
        Log("==== MC2Hook 鼠标修复+显示诊断版启动 ====");
        Log("[init] module base = 0x%08X", g_base);
        ReadConfig();

        // 字体 IAT hook（保留）
        HookIat(g_slotCreateFont, RVA_IAT_CreateFont, "gdi32.dll",
                "CreateFontIndirectA", (void*)HookCreateFont);

        // 鼠标修复 IAT hook
        if (g_fixCursorNull)
            HookIat(g_slotSetCursor, RVA_IAT_SetCursor, "user32.dll",
                    "SetCursor", (void*)HookSetCursor);

        // 独占消除（核心）：游戏自带 sub_598C30 纯窗口初始化，稳定可用；
        // 把独占初始化 sub_598EF0 入口重定向过去，从源头不进 SCL(17)。
        if (g_noExclusive)
            InstallNoExclusiveRedirect();

        // 无边框铺满主屏：hook 主程序 SetWindowPos IAT。缓存主屏矩形。
        if (g_borderless) {
            CachePrimaryMonitor();
            HookIat(g_slotSetWindowPos, RVA_IAT_SetWindowPos, "user32.dll",
                    "SetWindowPos", (void*)HookSetWindowPos);
            Log("[BORDER] Borderless hook ON");
        }

        // 渲染分辨率覆盖：hook sub_598220 改写宽高参数（独立于 Borderless/NoExclusive）
        if (g_forceW > 0 && g_forceH > 0)
            InstallResHook();

        // present 拉伸：hook gdi32!BitBlt IAT，把 backbuffer 1:1 拷贝改 StretchBlt 铺满窗口
        if (g_stretch) {
            g_pfnStretchBlt = (PFN_StretchBlt)(void*)GetProcAddress(GetModuleHandleA("gdi32.dll"), "StretchBlt");
            HookIat(g_slotBitBlt, RVA_IAT_BitBlt, "gdi32.dll", "BitBlt", (void*)HookBitBlt);
            Log("[STRETCH] BitBlt IAT hook ON (StretchBlt=%p)", (void*)g_pfnStretchBlt);
        }


        // 只读诊断：4 类独立开关，便于二分定位（默认按 ini，全 0 = 不装任何诊断）
        if (g_diagClip) {
            HookIat(g_slotClipCursor, RVA_IAT_ClipCursor, "user32.dll",
                    "ClipCursor", (void*)HookClipCursor);
            Log("[init] diag ClipCursor ON");
        }
        if (g_diagBink) {
            HookIat(g_slotBinkOpen, RVA_IAT_BinkOpen, "binkw32.dll",
                    "_BinkOpen@8", (void*)HookBinkOpen);
            Log("[init] diag BinkOpen ON");
        }
        if (g_diagScl) {
            InstallSCLHook();
            Log("[init] diag SCL ON");
        }
        if (g_diagCds) {
            InstallCDSHooks();
            Log("[init] diag CDS ON");
        }

        Log("[init] 就绪：字体 + 鼠标修复(=%d) | diag clip=%d bink=%d scl=%d cds=%d",
            g_fixCursorNull, g_diagClip, g_diagBink, g_diagScl, g_diagCds);
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_log) { fclose(g_log); g_log = NULL; }
    }
    return TRUE;
}
