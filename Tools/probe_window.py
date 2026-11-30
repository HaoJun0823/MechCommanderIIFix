"""在运行中的 MC2 进程里枚举窗口，输出位置/尺寸/样式，用于诊断独占全屏。

用法：
    python Tools/probe_window.py <exe名> [等待秒数]
例：
    python Tools/probe_window.py Mc2Rel_Crack.exe 10
"""
import sys
import time
import ctypes
from ctypes import wintypes

user32 = ctypes.windll.user32
kernel32 = ctypes.windll.kernel32

EnumWindowsProc = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)


def get_window_info(hwnd):
    rect = wintypes.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(rect))
    style = user32.GetWindowLongA(hwnd, -16) & 0xFFFFFFFF
    exstyle = user32.GetWindowLongA(hwnd, -20) & 0xFFFFFFFF
    title_len = user32.GetWindowTextLengthA(hwnd)
    title_buf = ctypes.create_string_buffer(title_len + 1)
    user32.GetWindowTextA(hwnd, title_buf, title_len + 1)
    cls_buf = ctypes.create_string_buffer(256)
    user32.GetClassNameA(hwnd, cls_buf, 256)
    pid = wintypes.DWORD()
    user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
    visible = bool(user32.IsWindowVisible(hwnd))
    return {
        "hwnd": hwnd,
        "pid": pid.value,
        "class": cls_buf.value.decode("ascii", "replace"),
        "title": title_buf.value.decode("ascii", "replace"),
        "rect": (rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top),
        "style": style,
        "exstyle": exstyle,
        "visible": visible,
    }


def main():
    exe = sys.argv[1] if len(sys.argv) > 1 else "Mc2Rel_Crack.exe"
    wait = float(sys.argv[2]) if len(sys.argv) > 2 else 8.0

    print("screen:", user32.GetSystemMetrics(0), "x", user32.GetSystemMetrics(1))
    time.sleep(wait)

    import subprocess
    out = subprocess.run(["tasklist"], capture_output=True).stdout.decode("gbk", "replace")
    target_pid = None
    for line in out.splitlines():
        if exe.lower() in line.lower():
            parts = line.split()
            if len(parts) >= 2:
                try:
                    target_pid = int(parts[1])
                except ValueError:
                    pass
                break
    print("target pid:", target_pid)

    found = []

    @EnumWindowsProc
    def cb(hwnd, lparam):
        info = get_window_info(hwnd)
        # 只显示目标进程的窗口；若无目标进程则显示全部有标题的窗口
        if target_pid is not None:
            if info["pid"] == target_pid:
                found.append(info)
        elif info["title"]:
            found.append(info)
        return True

    user32.EnumWindows(cb, 0)

    print("windows:")
    for info in found:
        print("  hwnd=0x%08X pid=%d vis=%d %-24s %-40s" % (
            info["hwnd"], info["pid"], info["visible"], info["class"][:24], info["title"][:40]))
        print("    rect=(%d,%d,%dx%d) style=0x%08X ex=0x%08X" % (
            info["rect"][0], info["rect"][1], info["rect"][2], info["rect"][3],
            info["style"], info["exstyle"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
