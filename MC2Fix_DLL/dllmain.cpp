// MC2Hook.asi — 诊断版：只记录，不修改任何游戏行为
// 非官方个人作品，未获游戏官方授权；禁止商业使用。
// ============================================================================
// 目标：Mc2Rel_Crack.exe（明文构建，ImageBase 0x00400000）
//
// 目的：查明"菜单九个字"到底走哪条文本入口、用什么字体渲染。
//   - Hook sub_591DB0 (0x591DB0)：所有文本读取的总入口，记录 uID + 返回字节 hex
//   - Hook CreateFontIndirectA (IAT 0x26F05C)：记录每个字体的名字/charset/height
//
// 严格约束：不改字体、不改字节、不改 lead-byte 表、不碰显示链路。
//           两个 hook 都调用原函数后原样返回，零副作用。
// ============================================================================
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <intrin.h>

// ---- 地址（crack 版 VA）----
static const DWORD VA_TEXTKEY        = 0x00591DB0;  // sub_591DB0(a1,uID)->char*
static const DWORD RVA_IAT_CreateFont = 0x0026F05C;  // gdi32!CreateFontIndirectA
static const DWORD RVA_IAT_FindRes    = 0x0026F184;  // kernel32!FindResourceA

// ---- 类型 ----
typedef char* (__stdcall *PFN_TEXTKEY)(void*, UINT);
typedef HFONT (WINAPI *PFN_CreateFontIndirectA)(const LOGFONTA*);
typedef HRSRC (WINAPI *PFN_FindResourceA)(HMODULE, LPCSTR, LPCSTR);

// ---- 全局 ----
static FILE* g_log = NULL;
static wchar_t g_logPath[MAX_PATH] = { 0 };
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

static void InitLogPath(HMODULE hMod)
{
    GetModuleFileNameW(hMod, g_logPath, MAX_PATH);
    wchar_t* p = wcsrchr(g_logPath, L'\\');
    if (p) *(p + 1) = L'\0';
    wcscat_s(g_logPath, MAX_PATH, L"MC2Hook.log");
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

// ---- Inline hook 基础设施（5-byte E9）----
struct InlineHook {
    DWORD addr;
    BYTE  saved[16];
    BYTE* tramp;
    BOOL  ok;
};
static InlineHook g_textHook;

static BOOL InstallInline5(DWORD va, void* detour, InlineHook& h)
{
    BYTE* p = (BYTE*)va;
    h.addr = va;
    memcpy(h.saved, p, 16);
    h.tramp = (BYTE*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!h.tramp) return FALSE;
    memcpy(h.tramp, h.saved, 5);
    h.tramp[5] = 0xE9;
    DWORD back = (DWORD)((DWORD_PTR)(p + 5) - (DWORD_PTR)(h.tramp + 5 + 5));
    memcpy(h.tramp + 6, &back, 4);

    DWORD old = 0;
    if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old)) return FALSE;
    p[0] = 0xE9;
    DWORD rel = (DWORD)((DWORD_PTR)detour - (DWORD_PTR)(p + 5));
    memcpy(p + 1, &rel, 4);
    DWORD tmp = 0;
    VirtualProtect(p, 5, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), p, 5);
    h.ok = TRUE;
    return TRUE;
}

// ---- 文本键 detour：只记录，不改 ----
static int g_txtCount = 0;
static char* __stdcall HookTextKey(void* a1, UINT uID)
{
    PFN_TEXTKEY orig = (PFN_TEXTKEY)g_textHook.tramp;
    char* buf = orig ? orig(a1, uID) : NULL;

    if (buf && g_txtCount < 8000) {
        g_txtCount++;
        // 计算可见长度（DBCS 字符串以 0 结尾，最多打 64 字节）
        int n = 0;
        while (n < 64 && buf[n] != 0) n++;
        // 字节 hex（最多 48 字节）
        char hex[130] = { 0 };
        int hmax = n < 48 ? n : 48;
        for (int i = 0; i < hmax; i++) {
            char tmp[4];
            sprintf_s(tmp, sizeof(tmp), "%02X", (unsigned char)buf[i]);
            strcat_s(hex, sizeof(hex), tmp);
        }
        // caller 返回地址
        void* ret = _ReturnAddress();
        Log("[txt] #%d a1=%p uID=%u len=%d caller=0x%08X hex=%s",
            g_txtCount, a1, uID, n, (DWORD)(DWORD_PTR)ret, hex);
    }
    return buf;  // 原样返回，一个字节都不改
}

// ---- CreateFontIndirectA IAT hook：只记录，不改 ----
static PFN_CreateFontIndirectA g_origCreateFont = NULL;
static int g_fontCount = 0;
static HFONT WINAPI HookCreateFont(const LOGFONTA* lf)
{
    if (lf && g_fontCount < 200) {
        g_fontCount++;
        Log("[font] #%d name='%.32s' charset=%d height=%d width=%d weight=%d quality=%d italic=%d underline=%d caller=0x%08X",
            g_fontCount, lf->lfFaceName, lf->lfCharSet, lf->lfHeight, lf->lfWidth,
            lf->lfWeight, lf->lfQuality, lf->lfItalic, lf->lfUnderline,
            (DWORD)(DWORD_PTR)_ReturnAddress());
    }
    return g_origCreateFont ? g_origCreateFont(lf) : NULL;
}

// ---- FindResourceA IAT hook：记录从资源直接加载的文本 ----
static PFN_FindResourceA g_origFindRes = NULL;
static int g_resCount = 0;
static HRSRC WINAPI HookFindResourceA(HMODULE hMod, LPCSTR lpName, LPCSTR lpType)
{
    if (g_resCount < 200) {
        g_resCount++;
        // lpName 可能是 MAKEINTRESOURCE（低16位为ID，高16位为0）
        unsigned int nameId = (unsigned int)(DWORD_PTR)lpName;
        if ((nameId & 0xFFFF0000) == 0) {
            Log("[res] #%d FindResource(h=%p) type='%.24s' intID=%u caller=0x%08X",
                g_resCount, hMod, lpType ? lpType : "(null)", nameId & 0xFFFF,
                (DWORD)(DWORD_PTR)_ReturnAddress());
        } else {
            Log("[res] #%d FindResource(h=%p) type='%.24s' name='%.32s' caller=0x%08X",
                g_resCount, hMod, lpType ? lpType : "(null)", lpName,
                (DWORD)(DWORD_PTR)_ReturnAddress());
        }
    }
    return g_origFindRes ? g_origFindRes(hMod, lpName, lpType) : NULL;
}

// 通用 IAT 替换：从 crack 版 RVA 计算运行时 VA，校验后打补丁
static void HookIat(DWORD rva, void* expect, void* detour, DWORD* slotOut, const char* tag)
{
    HMODULE mod = GetModuleHandleA(NULL);
    DWORD iat = (DWORD)mod + rva;
    DWORD* slot = (DWORD*)iat;
    void* orig = (void*)*slot;
    Log("[init] IAT %s @0x%08X orig=%p expect=%p", tag, iat, orig, expect);
    if (!orig || (expect && orig != expect)) {
        Log("[init] !! %s IAT 值不符，跳过", tag);
        return;
    }
    DWORD old = 0;
    if (!VirtualProtect(slot, 4, PAGE_READWRITE, &old)) return;
    *slot = (DWORD)detour;
    DWORD tmp = 0;
    VirtualProtect(slot, 4, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), slot, 4);
    *slotOut = (DWORD)orig;
    Log("[init] %s hook 安装成功", tag);
}

static void InstallIatHook()
{
    HMODULE gdi = GetModuleHandleA("gdi32.dll");
    void* expFont = gdi ? (void*)GetProcAddress(gdi, "CreateFontIndirectA") : NULL;
    HookIat(RVA_IAT_CreateFont, expFont, HookCreateFont,
            (DWORD*)&g_origCreateFont, "CreateFontIndirectA");

    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    void* expRes = k32 ? (void*)GetProcAddress(k32, "FindResourceA") : NULL;
    HookIat(RVA_IAT_FindRes, expRes, HookFindResourceA,
            (DWORD*)&g_origFindRes, "FindResourceA");
}

// ---- 入口 ----
BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        if (!IsTargetExe()) return TRUE;
        g_t0 = g_tLast = GetTickCount();
        InitLogPath(hModule);
        Log("==== MC2Hook 纯诊断版（只记录不修改）启动 ====");
        Log("[legend] hex=文本键返回的原始字节; charset=字体字符集(134=GB2312,136=BIG5,0=ANSI)");

        // 校验序言字节：应为 a1 34 1e 6b 00
        BYTE* p = (BYTE*)((DWORD)GetModuleHandleA(NULL) + (VA_TEXTKEY - 0x400000));
        Log("[init] textkey 序言: %02X %02X %02X %02X %02X",
            p[0], p[1], p[2], p[3], p[4]);
        if (p[0] == 0xA1 && p[2] == 0x1E && p[3] == 0x6B) {
            if (InstallInline5((DWORD)p, HookTextKey, g_textHook))
                Log("[init] 文本键 hook 安装成功 @0x%08X", (DWORD)p);
            else
                Log("[init] !! 文本键 hook 安装失败");
        } else {
            Log("[init] !! 序言不匹配，跳过文本键 hook");
        }

        InstallIatHook();
        Log("[init] 诊断 hook 就绪");
    }
    return TRUE;
}
