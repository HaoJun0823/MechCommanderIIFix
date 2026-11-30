# MechCommander II 现代化适配与修复 — 技术方案

> 工作区：`G:/Projects/MechCommanderIIFix`
> 参照工程：`G:/Projects/PanzerGeneral3Fixer`（PG3Fix）
> 目标游戏：`I:/LocalGames/Mech_Commander_2`
> 日期：2026-11-30
> 状态：方案评审稿（尚未进入实现）

本方案回答三个问题：**乱码怎么修**、**崩溃/无法启动怎么兜底**、**无边框全屏怎么做**，并特别评估用户提出的 **TTF 动态渲染接管文本** 的可行性。所有结论基于 IDA Pro 对 `Mc2Rel.exe`（带完整 PDB）与 `Mc2Rel_Crack.exe`（脱壳明文）的静态分析，以及 `Language.dll` / `.d3f` 资源的二进制解析。

---

## 0. 结论摘要（先看这里）

| 问题 | 根因判断 | 推荐方案 | 风险 |
|---|---|---|---|
| 菜单乱码 | 游戏是繁体 Big5 文本，在新系统被按 ACP=936(GBK) 解读字节边界 | 第一阶段 hook 代码页/区域设置让游戏按 CP950 解读；第二阶段 TTF 接管 | 低 → 中 |
| 崩溃/无法启动 | 老 D3D7/DDraw 全屏模式在现代驱动上初始化失败；`vidcard.csv` 白名单 | hook 显示模式参数 + 启动失败兜底（照抄 PG3 的 `[Crash]` 思路） | 中 |
| 无边框全屏 | 游戏**原生支持窗口化**（`FullScreen=0`） | 走原生窗口模式 + `CreateWindowExA` 改 `WS_POPUP` 铺满，ini 控制三档 | 低 |
| 简中显示 | 文本资源是 Big5，`_FontInfo` 有 `hFontTTF`，可 TTF 现烤 | **可行**，但工作量约为 CP950 修复的 5～8 倍，建议分阶段 | 高 |

**关键好消息**：游戏字体系统不是纯烘焙位图。`_FontInfo` 结构带 `hFontTTF` 字段，`.d3f` 文件有 `D3F4` 格式——内嵌字体名（如 `Agency FB` / `Arial`），由 GDI `CreateFontIndirectA` 从系统 TTF **现烤**字模再上传纹理。这意味着"TTF 动态渲染接管"不是从零造轮子，而是**改造游戏已有的 TTF 管线**。

---

## 1. 调查发现

### 1.1 两个 exe 的关系

| | `Mc2Rel.exe`（原版） | `Mc2Rel_Crack.exe` |
|---|---|---|
| 大小 | 4,380,577 B | 4,381,195 B |
| PE 时间戳 | `0x3B461CC4`（2001-07-07） | `0x3B382558`（2001-06-28） |
| 入口 | `0x44F04A`（`stxt371` 段自修改壳桩） | `0x666B0C`（回到 `.text`） |
| 代码 | `.text` 为密文，运行时解密 | 明文可读 |
| 符号 | **完整 PDB**：8163 函数 / 8059 命名 | 符号丢失（仅 676 命名） |
| 导入表 | 15 个函数（含 `WINMM!timeKillEvent`） | 重建过，200+ 函数 |
| 节表 | `.text/.rdata/.data/.rsrc/.reloc/stxt774/stxt371` | 同上，`.idata` 位置不同 |

**PCR（原版）的壳桩逻辑**（`0x84F04A` 起）：`pusha` → 计算 OEP → 在入口写入 `E9` 跳转 → 调用解密函数 `sub_84F0BE` → 失败则写 `C2 0C00` 平衡栈退出 → `popa` → 跳到真实入口。典型 SafeDisc/自解压保护。

**这决定了策略**：
- 符号地图只在原版上有；hook 代码要落在**原版**上（用户要求"原版 exe + dll hook 实现 crack 效果"）。
- 原版 `.text` 磁盘上是密文，运行时由壳解密到内存。**静态特征码扫描必须延迟到壳解密之后**，否则扫到的是密文。
- `winmm.dll` 代理 ASI loader 链路成立：原版静态导入含 `WINMM!timeKillEvent`。
- 两个 exe 函数布局有偏移（`.data` 差 `+0x180`），**RVA 不能跨 exe 直接套用**，需按"原版 PDB 地址 + 特征码校验"迁移。

### 1.2 编码链路（乱码根因）

`sub_591860`（原版 VA `0x591860`）反编译结果：

```c
*dword_7479E4 = sub_591A00("Language.dll");
v0 = sub_591DB0(*dword_7479E4, 0);
strncpy(Locale, v0, 0x103);
setlocale(0 /*LC_ALL*/, Locale);
if ( !strcmp(Locale, "English") && GetACP() != 1252 )
{
    ACP = GetACP();
    sprintf(Buffer, ".%d", ACP);
    setlocale(2 /*LC_CTYPE*/, Buffer);      // ← 关键：用系统 ACP 覆盖 locale
}
for ( i = 0; i < 256; ++i )
    byte_7478E4[i] = isleadbyte(i) != 0;   // ← 关键：按系统 ACP 建双字节边界表
```

`sub_591A00` 加载顺序：`游戏目录\Language.dll` → `游戏目录\Language.dll` → `游戏目录\Assets\Binaries\Language.dll`（实际存在，36,864 B）。

**资源内容**：`assets/Binaries/Language.dll` 含 **631 处 Big5 双字节字符串候选**；`mc2res.dll` 含 **16,943 处**。语言文件 `00000404.*` 是 **640×480 的位图**（LCID 0x404 = 繁体中文），`00000409.*` 对应英文——这些是启动画面/语言选择图，不是文本。

**结论**：游戏文本本体是 Big5。`byte_7478E4` 这张 256 项 lead-byte 表决定了后续所有字符串切分是"单字节"还是"双字节"。在简体系统（ACP=936）上按 GBK 建表 → Big5 字节边界判断错误 → 菜单乱码。在旧繁体系统（ACP=950）上一切正常，与用户描述吻合。

### 1.3 字体系统（`_FontInfo` / `.d3f`）

PDB 中的 `_FontInfo` 结构（size 1920）关键字段：

| 偏移 | 字段 | 说明 |
|---|---|---|
| `0x00` | `MagicNumber` | |
| `0x0C` | `FontFile[260]` | 字体文件名 |
| `0x110` | `StartLine` | |
| `0x114` | `CharCount` | 字符数 |
| `0x124/0x128` | `Width/Height` | 字形尺寸 |
| `0x138`~`0x678` | `BlankPixels/UsedPixels/TopU/TopV/TopOffset/RealHeight/TextureHandle` | 每字形 224 字节元数据（对应 224 字符槽位） |
| `0x758` | `NumberOfTextures` | |
| **`0x75C`** | **`hFontTTF`** | **HFONT —— GDI TTF 句柄，证明存在 TTF 现烤路径** |
| `0x760` | `Texture[8]` | D3D 纹理句柄 |

PDB 中的 `D3DFontData1` 结构（size 1621）关键字段：

| 偏移 | 字段 | 说明 |
|---|---|---|
| `0x00` | `dwSig` | `D3F4` 或 `D3DF` |
| `0x04` | `szFaceName[64]` | 字体名，如 `Agency FB` |
| `0x44` | `iSize` | 字号（负值表示像素高） |
| `0x48` | `bItalic` | |
| `0x49` | `iWeight` | 字重 |
| `0x4D` | `iTextureCount` | |
| `0x51` | `dwFontHeight` | |
| `0x55`~`0x655` | `bTexture/bX/bY/bW/cA/cC [256]` | 每字符 256 槽位元数据 |

28 个 `.d3f` 中：

- **15 个 `D3F4`**（内嵌 TTF 字体名，现烤）：`AgencyFB*.d3f`（7 个）、`arial*.d3f`、`ArialBlack*.d3f`、`Blade11.d3f`、`Impact20.d3f` 等
- **13 个 `D3DF`**（纯烘焙像素）：`abbey*.d3f`、`Impact7~18.d3f`、`LucidaConsol7.d3f`

`gos_LoadFont(FontFile, StartLine, CharCount, TextureHandle)`（原版 VA `0x5232B0`，size `0xB60`）的 PDB 局部变量明确包含 `pFontData: D3DFontData1*`、`LockedTexture`、`CharCount`、`pData`——证实它读取 `D3F4` 头 → 取 `szFaceName/iSize/iWeight` → 调 GDI `CreateFontIndirectA` → 渲染到锁定纹理 → 填充 `_FontInfo` 的 224 字节/字形元数据。

**其他关键字体函数**（原版 VA）：

| 函数 | VA | 作用 |
|---|---|---|
| `gos_LoadFont` | `0x5232B0` | 加载/现烤字体 |
| `gos_DeleteFont` | `0x523E10` | 释放 |
| `Init3DFont` / `Destroy3DFont` | `0x523190` / `0x523200` | 初始化 |
| `FontDrawQuad` | `0x513010` | 提交字形 quad |
| `gos_ChrDraw` | `0x513EA0` | 单字符绘制 |
| `gos_TextDraw` / `gos_TextDrawV` | `0x5147C0` / `0x5147D0` | 文本绘制入口 |
| `gos_TextSetAttributes` | `0x512CF0` | 设置字体/颜色 |
| `gos_TextStringLength` | `0x512E80` | 文本宽度计算 |
| `SetupFontRenderstates` | `0x5146A0` | D3D render state |
| `drawShadowText`（3 个重载） | `0x6474E0` / `0x647520` / `0x6475D0` | 带阴影文本 |

### 1.4 窗口与显示模式

`options.cfg`：`b FullScreen = TRUE`、`l Resolution = 1`（800×600）、`c BitDepth = 0`。
`prefs.cfg` 注释明确：`b FullScreen = 0 // 1 = Full Screen, 0 = Window Mode` → **原生支持窗口化**。

配置读取链：
- `sub_50D5E0`（VA）：主初始化，读 `options.cfg`/`system.cfg`，调 `EnumDisplaySettingsA`，含 `DEVMODEA` 局部变量 → 显示模式决策点
- `sub_4C2620` / `sub_4C2AC0`：读 `Resolution`/`FullScreen`/`BitDepth` 到选项结构（`FullScreen` 在 `this+40`）
- `wSetDisplayMode`（VA `0x54D120`）：DirectDraw 显示模式设置封装
- `DirectDrawCreateAllBuffers`（VA `0x51E190`）：表面创建
- `CheckWindowed`（VA `0x542150`）、`CheckWindow`（VA `0x51BA60`）
- `CreateWindowExA` / `SetWindowLongA` / `SetWindowPos` / `AdjustWindowRect`：从 USER32 导入，窗口样式控制点

---

## 2. TTF 动态渲染接管可行性评估（重点回答）

### 2.1 短答案

**可行，而且比从零接管容易**。因为游戏自己就在用 TTF：`D3F4` 字体由 GDI 从系统字体现烤，`_FontInfo.hFontTTF` 就是那个 GDI 句柄。我们要做的是**在游戏的字体管线里插入自己的字形**，而不是绕开它。

### 2.2 三条可选路径

**路径 A — 改字体名（最低成本，建议先做）**

直接改 `D3F4` 文件里的 `szFaceName`（偏移 `0x04`，64 字节），把 `Agency FB` 换成系统存在的中文字体（繁体：`Microsoft JhengHei` / `PMingLiU`；简体：`Microsoft YaHei`）。游戏会用 GDI 从该 TTF 现烤。

- 优点：不改代码，只改资源；验证 GDI 现烤管线是否吃中文
- 限制：`D3DFontData1` 的字符槽位是 **256 个**，Big5 双字节字符需要两个槽位，且 `lfCharSet` 需设为 `CHINESEBIG5_CHARSET(136)` 或 `GB2312_CHARSET(134)`。单纯换字体名很可能只得到方框/问号
- 定位：用于 A/B 验证，不作为最终方案

**路径 B — hook `gos_LoadFont`，替换 `_FontInfo` 字形数据（中等成本，推荐主线）**

在 `gos_LoadFont` 返回前拦截 `_FontInfo*`，用 FreeType 直接渲染目标字符集（Big5 → Unicode 映射），重建 `Texture[0..7]` 与 224 字节/字形的元数据表（`TopU/TopV/TopOffset/RealHeight/TextureHandle`）。

- 优点：完全复用游戏的 `FontDrawQuad`/`gos_TextDraw` 渲染链，不需要重写绘制
- 难点：需要精确还原 224 字节元数据布局与纹理图集排布；`CharCount` 只有 224 槽位，中文常用字需按"运行时按需换页"或扩展槽位
- 目标：让简中/繁中字形进入游戏的既有纹理管线

**路径 C — hook `gos_TextDraw` / `gos_ChrDraw`，完全接管绘制（最高成本，兜底）**

拦截文本绘制调用，用外部渲染层（GDI+ 或独立 D3D sprite）直接把 TTF 文本画到 backbuffer，跳过游戏字体系统。

- 优点：不受 224 槽位限制，任意 Unicode 都行
- 难点：要处理游戏的坐标变换、颜色/阴影、换行、裁剪区域，以及与 D3D7 的渲染状态同步；PG3 项目在"整段替换阴影函数"上踩过不少坑（见 `HOOK_NOTES.md` 第 15 节）
- 定位：仅在路径 B 无法满足简中时使用

### 2.3 "有符号表，简中是不是也能做了？"

**能做，但瓶颈不在符号表，在字符集与槽位。**

- PDB 让我们精确知道 `_FontInfo` / `D3DFontData1` 的字段布局、每个函数的参数与调用顺序，这确实把路径 B 从"盲猜"变成"照图施工"——这是可行的核心依据。
- 但阻碍简中的是两件事：
  1. **文本资源是 Big5 编码**，不是 Unicode。要让简中显示，需要一层 Big5 → 简体中文的字符映射（可用 `iconv`/自建表），把绘制时的字符串先转码。
  2. **字形槽位只有 224 个**（`_FontInfo` 的 224 字节数组）。中文常用字远超 224，必须做字形缓存/换页，或走路径 C 完全接管。
- 因此判断：简中在技术上可行，工作量约为"仅修 CP950 乱码"的 **5～8 倍**，且需要实机反复 A/B 验证纹理与 UV。建议作为**第二阶段**，不在首版交付。

### 2.4 推荐路线

```
第一阶段（首版交付）
  CP950 代码页修复 + 原生窗口模式 + 无边框全屏 + 启动崩溃兜底
        ↓ 实机验证通过
第二阶段
  路径 A 验证 GDI 现烤管线 → 路径 B 替换 _FontInfo 字形（繁中优化）
        ↓ 验证通过
第三阶段（可选）
  Big5→简体转码 + 字形缓存/换页，或路径 C 完全接管
```

---

## 3. 分阶段实施计划

### 阶段 1：工程骨架（可编译、可部署）

照搬 PG3Fix 结构，License 沿用其声明（"非官方个人作品，未获游戏官方授权；禁止商业使用"）：

```
MechCommanderIIFix/
├── LICENSE                     ← 沿用 PG3 声明
├── README.md
├── Documents/
│   ├── TECHNICAL_PROPOSAL.md   ← 本文档
│   └── HOOK_NOTES.md           ← 实施期间持续记录
├── MC2Fix_DLL/
│   ├── MC2Fix_DLL.vcxproj      ← v141 x86 DynamicLibrary
│   └── dllmain.cpp             ← 全部逻辑，单文件（与 PG3 一致）
├── Tools/build/
│   ├── build_dll.py            ← 从 PG3 复制，改路径/产物名
│   └── verify.py               ← 从 PG3 复制，改特征码
└── dist/common/
    ├── winmm.dll               ← 从 PG3 复制（Ultimate ASI Loader，5.4MB）
    └── MC2Fix.ini              ← 新写
```

工具链：VS2017 v141 x86 + Win10 SDK，`cl /LD /EHsc /Y- /utf-8 /O2`，不依赖 MinHook/NuGet（与 PG3 一致）。

### 阶段 2：延迟 hook 框架（解决加壳问题）

1. `winmm.dll` 代理加载 `MC2Fix.asi`，`DllMain` 只做配置读取和线程创建，**不碰 `.text`**。
2. 工作线程轮询：对 `Mc2Rel.exe` 映像的可执行段扫特征码，命中"壳已解密"的标志字节后再安装 hook。
3. 每个 hook 点做"原字节校验 + `VirtualProtect(PAGE_EXECUTE_READWRITE)` + 写 detour + `FlushInstructionCache` + 恢复保护"，与 PG3 一致。
4. 任何失败都只记日志、返回 TRUE，绝不让插件拖垮游戏启动。

### 阶段 3：编码修复（CP950）

- Hook `GetACP` / `setlocale` 相关路径，让 `byte_7478E4` lead-byte 表按 Big5 生成。
- 备选：直接 hook `sub_591860` 的 `setlocale(LC_CTYPE, ".%d")` 分支，把 ACP 参数替换为 950。
- ini 开关：`[Locale] CodePage=950`、`ForceLocale=`，可设 0 关闭对比。

### 阶段 4：无边框全屏

1. 强制 `options.cfg` 的 `FullScreen` 走窗口模式（hook `sub_4C2620`/`sub_4C2AC0` 或用 ini 覆盖）。
2. Hook `CreateWindowExA`：把窗口样式改为 `WS_POPUP`，尺寸设为屏宽×屏高。
3. Hook `SetWindowPos`/`MoveWindow`：启动时把窗口摆到 `(0,0)`。
4. 保留 `ClipCursor` 处理（PG3 的 `SkipClipCursor` 经验）。
5. ini 三档：`WindowMode=0` 独占全屏 / `1` 无边框窗口铺满 / `2` 普通窗口化。

### 阶段 5：崩溃兜底

- Hook `wSetDisplayMode` / `DirectDrawCreateAllBuffers`，失败时降级到窗口模式而非崩溃。
- 加 VEH 记录异常，写 `MC2Fix.log`（照抄 PG3 的 `analyze_dump.py` 思路，必要时可直接复用）。
- 启动失败清理路径加空指针判断（PG3 `FixStartupCleanup` 的同类问题）。

---

## 4. Hook 点清单（原版 VA，需按特征码迁移）

| # | 用途 | 函数/地址 | 备注 |
|---|---|---|---|
| 1 | 编码/locale | `sub_591860` `0x591860` | lead-byte 表与 setlocale |
| 2 | 语言 DLL | `sub_591A00` `0x591A00` | 资源加载 |
| 3 | 配置读取 | `sub_50D5E0` `0x50D5E0` | 显示模式决策 |
| 4 | 选项读取 | `sub_4C2620` `0x4C2620` | `FullScreen` @ `this+40` |
| 5 | 显示模式 | `wSetDisplayMode` `0x54D120` | DDraw 封装 |
| 6 | 表面创建 | `DirectDrawCreateAllBuffers` `0x51E190` | 崩溃高发点 |
| 7 | 窗口创建 | `CreateWindowExA`（IAT） | 样式改 `WS_POPUP` |
| 8 | 字体加载 | `gos_LoadFont` `0x5232B0` | 阶段 2 TTF 替换 |
| 9 | 文本绘制 | `gos_TextDraw` `0x5147C0` | 阶段 3 完全接管备选 |

**注意**：原版是加壳的，以上 VA 是"壳解密后内存中的地址"，磁盘上不可直接扫描；运行时需等待壳解密完成后再按特征码定位。

---

## 5. ini 设计（草案）

```ini
[MC2Fix]
Enabled=1
Debug=1
LogFile=MC2Fix.log

[Locale]
; 0=不改 950=Big5(繁中) 936=GBK 65001=UTF-8
CodePage=950
ForceLocale=

[Window]
; 0=独占全屏 1=无边框窗口铺满 2=普通窗口化
WindowMode=1
Borderless=1
Width=0
Height=0
X=0
Y=0
SkipClipCursor=1

[Crash]
FixDisplayMode=1
FixStartupCleanup=1
VEHLogging=1

[Font]          ; 阶段 2 启用
TTFOverride=0
FontFile=
FontSizeScale=1.0
```

---

## 6. 风险与限制

1. **加壳带来的不确定性**：原版壳可能在 DLL 加载后才完成解密，延迟 hook 的时机需要实机调试；若不稳定，回退方案是直接对 `Mc2Rel_Crack.exe` 做 hook（用户已表示可接受）。
2. **rva 跨版本失效**：两个 exe 函数布局有偏移，换版本必须重新抓取特征码。
3. **PG3 的教训**：PG3 实测"窗口化 → 3D 战场花屏"，但 MC2 引擎更新（原生支持窗口化），预计不踩同样的坑；仍需在战场场景实机验证。
4. **简中字形槽位**：`_FontInfo` 仅 224 槽位，简中需要换页或完全接管，是最大的工作量来源。
5. **License**：PG3 没有标准 LICENSE 文件，只有 README 中的免责声明；本项目将照此写一份 `LICENSE`，如有异议请在评审时提出。

---

## 7. 待用户确认事项

1. 阶段 1 是否先做 **CP950 修复 + 无边框全屏 + 崩溃兜底**（不含 TTF 接管）？
2. 简中显示是否作为明确目标，还是先只保证繁中正常？
3. 首发是否同时兼容原版与 crack 版，还是先做 crack 版验证？
