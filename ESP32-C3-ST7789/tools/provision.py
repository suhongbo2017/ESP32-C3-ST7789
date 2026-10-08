#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
串口配网 —— 完全绕过 AP 热点和手机，只用 USB 线。

为什么需要它:
    网页配网要依赖「手机能搜到热点」+「浏览器能打开页面」。手机侧一旦有
    玄学问题（WiFi 列表缓存、省电扫描限制、随机 MAC、自动切回移动数据…）
    整个配网就卡住了。串口配网没有这些变量。

用法:
    python tools/provision.py                    # 交互式，会问 SSID 和密码
    python tools/provision.py --port COM5
    python tools/provision.py --ssid MyWiFi --pass 12345678     # 非交互（脚本/自动化）
    python tools/provision.py --ssid MyWiFi --pass ""           # 开放网络

流程:
    PC 发 'C' -> 设备问 SSID -> PC 发 SSID -> 设备问密码 -> PC 发密码
    -> 设备验证（最多 20 秒）-> 成功则写入 NVS 并重启
"""

import argparse
import re
import sys
import time
import serial

DEFAULT_PORT = "COM5"
BAUD = 115200


def pick_port(preferred: str) -> str:
    from serial.tools import list_ports

    ports = [p.device for p in list_ports.comports()]
    if preferred in ports:
        return preferred
    if ports:
        print(f"[warn] {preferred} 不在线, 回退到 {ports[0]}")
        return ports[0]
    raise SystemExit(
        f"[error] 没找到任何串口。\n"
        f"        如果 {preferred} 不见了, 拔插一次 USB 线或按板子 RST 键。"
    )


def out(text: str) -> None:
    """按 UTF-8 直接写, 绕开 Windows 控制台 GBK 编码"""
    sys.stdout.buffer.write(text.encode("utf-8", "replace") + b"\n")
    sys.stdout.buffer.flush()


def read_until(s, markers, timeout: float, show=True):
    """读串口直到出现任一 marker 或超时。返回 (累积文本, 是否命中)"""
    buf = ""
    end = time.time() + timeout
    while time.time() < end:
        try:
            raw = s.readline()
        except serial.SerialException as e:
            out(f"[error] 读取失败: {e}  (若 COM 口消失, 拔插 USB 线)")
            return buf, False
        if not raw:
            continue
        text = raw.decode("utf-8", "replace").rstrip("\r\n")
        if show and text:
            out("  " + text)
        buf += text + "\n"
        if any(m in text for m in markers):
            return buf, True
    return buf, False


# 设备启动过程中的日志特征（全用 ASCII，避免编码问题）
BOOT_MARKERS = ["[SCAN] start", "[MKT] path", "[WIFI] enter config mode"]
READY_MARKERS = ["config mode ready", "ap_ip="]


def wait_device_ready(s) -> None:
    """
    等设备就绪。

    为什么需要：ESP32-C3 的 USB 直通 USB-Serial/JTAG，主机打开串口时
    有可能把芯片复位。如果不管这一点，刚连接就发命令，命令会落在
    “设备还没启动完”的窗口里直接丢掉 —— 第一次写这个脚本就踩到了。
    """
    probe, _ = read_until(s, READY_MARKERS, 2.5)
    booting = any(m in probe for m in BOOT_MARKERS)
    if booting:
        out("[info] 设备刚被复位/正在启动，等它就绪（含 WiFi 扫描，最多 30 秒）...")
        _, ok = read_until(s, READY_MARKERS, 30)
        if not ok:
            out("[warn] 没等到就绪日志，仍然继续尝试")
    else:
        out("[info] 设备已在运行")


def list_aps(s):
    """让设备做一次诊断扫描，把它扫到的 WiFi 列出来。

    为什么要这一步：配网失败最常见的原因就是 SSID 拼错。
    让用户从设备自己扫到的列表里选编号，就不可能拼错，
    而且完全不需要手机去搜热点。
    """
    s.reset_input_buffer()
    s.write(b"s")
    s.flush()
    buf, _ = read_until(s, ["[SCAN] end"], 20, show=False)

    aps = []
    pat = re.compile(r'ssid="([^"]*)" rssi=(-?\d+) ch=(\d+) enc=(\d+)')
    for m in pat.finditer(buf):
        aps.append((m.group(1), int(m.group(2)), int(m.group(3)), int(m.group(4))))

    if not aps:
        out("[warn] 设备没扫到任何 WiFi（不代表热点有问题，只是扫描失败）")
        return []

    out(f"设备扫到的 WiFi（共 {len(aps)} 个）:")
    for i, (name, rssi, ch, enc) in enumerate(aps, 1):
        tag = "  ← 开放网络" if enc == 0 else ""
        out(f"  {i:>2}) {name:<26} {rssi:>4} dBm  ch{ch:<3}{tag}")
    return aps


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default=DEFAULT_PORT)
    ap.add_argument("--ssid", help="WiFi 名称（不传则交互输入）")
    ap.add_argument("--pass", dest="password", help="WiFi 密码（可传空字符串）")
    args = ap.parse_args()

    port = pick_port(args.port)

    s = serial.Serial()
    s.port = port
    s.baudrate = BAUD
    s.timeout = 1
    s.dtr = False          # 关键：别让驱动拉 DTR/RTS 把芯片按在复位态
    s.rts = False
    s.open()
    s.dtr = False
    s.rts = False

    out(f"[info] {port} @ {BAUD} 开始串口配网")
    out("-" * 60)

    try:
        time.sleep(0.3)
        s.reset_input_buffer()

        wait_device_ready(s)

        # ---- 选 WiFi ----
        ssid = args.ssid
        if ssid is None:
            aps = list_aps(s)
            out("-" * 60)
            raw = input("输入编号选择，或直接输入 WiFi 名称: ").strip()
            if raw.isdigit() and aps and 1 <= int(raw) <= len(aps):
                ssid = aps[int(raw) - 1][0]
                out(f"[info] 选中: {ssid}")
            else:
                ssid = raw

        if not ssid:
            out("[error] 没有指定 WiFi 名称")
            return 2

        # ---- 输入密码（终端里不回显）----
        password = args.password
        if password is None:
            if sys.stdin.isatty():
                try:
                    import getpass
                    password = getpass.getpass("WiFi 密码（不回显；开放网络直接回车）: ")
                except Exception:
                    password = input("WiFi 密码: ")
            else:
                # 非交互（管道/自动化）：必须直接读 stdin。
                # getpass 在非 tty 下会去抓控制台（Windows 上是 msvcrt），导致挂死。
                password = input("WiFi 密码: ")

        s.reset_input_buffer()

        # 单行协议：C<ssid>\t<pass>\n
        # 只需一次往返 —— 不再依赖设备先打印提示再回答。
        # （ESP32-C3 的 USB CDC 无流控会丢输出，实测提示行整行丢掉，
        #   逐步交互的脚本会永久卡住。）
        payload = f"C{ssid}\t{password}\n".encode("utf-8")
        s.write(payload)
        s.flush()

        out("[info] 已发送凭据，等待设备验证（最多 30 秒）...")
        buf, _ = read_until(s, ["[PROV] OK", "[PROV] FAIL"], 30)

        if "[PROV] OK" in buf:
            out("[info] 设备报告保存成功，等它重启...")
            time.sleep(9)
        else:
            out("[info] 没读到明确结果（USB CDC 可能丢了输出），用状态查询确认")
            time.sleep(2)

        # ---- 不依赖上面输出的最终确认：直接查 NVS 里的 saved_ssid ----
        got = None
        for attempt in range(3):
            s.reset_input_buffer()
            s.write(b"i")
            s.flush()
            st, _ = read_until(s, ["saved_ssid"], 8, show=False)
            m = re.search(r'saved_ssid="([^"]*)"', st)
            if m:
                got = m.group(1)
                break
            time.sleep(1)

        out("-" * 60)
        if got is None:
            out("[warn] 连状态查询都没读到，无法确认。请手动跑:")
            out("       python tools/serial_cmd.py i 8")
            return 1

        out(f"[info] 设备 NVS 里的 SSID = \"{got}\"")
        if got == ssid:
            out("[OK] 配网成功 ✓  凭据已落盘，设备会连上后开始显示行情。")
            return 0

        out("[FAIL] NVS 里没有这组凭据 → 配网未成功（验证没过）。")
        if "FAIL" in buf:
            for line in buf.splitlines():
                if "[PROV] FAIL" in line:
                    out("       设备原因: " + line.strip())
        out("       常见原因：SSID 拼错 / 密码错 / 该 WiFi 是 5GHz 专用（ESP32 只支持 2.4G）")
        return 1

    except KeyboardInterrupt:
        out("\n[info] 用户中断")
        return 130
    finally:
        try:
            s.dtr = False
            s.rts = False
            s.close()
        except Exception:
            pass


if __name__ == "__main__":
    sys.exit(main())