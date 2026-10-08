#!/usr/bin/env python3
"""
安全抓取 ESP32-C3-SuperMini 的串口输出。

为什么要专门写个脚本:
    在 ESP32-C3 上, USB 的 DTR/RTS 直通芯片内置的 USB-Serial-JTAG 复位电路。
    用 pyserial 打开串口时默认会把 DTR/RTS 拉高, 这会让芯片复位;
    更糟的是脚本异常退出时如果线还被按着, 芯片会卡在复位态,
    USB 设备直接从系统里消失 (COM5 不见了)。

    所以本脚本的做法是:
      1. 打开串口后立刻把 DTR/RTS 拉低 (deassert), 避免误复位
      2. 不主动做任何复位动作, 只被动读数据
      3. finally 里一定关闭串口并释放线

用法:
    python capture.py            # 抓 20 秒
    python capture.py 60         # 抓 60 秒
    python capture.py 30 COM5    # 指定串口
"""

import sys
import time

import serial

DEFAULT_PORT = "COM5"
DEFAULT_SECONDS = 20
BAUD = 115200


def pick_port(preferred: str) -> str:
    """优先用指定串口, 不存在则回退到第一个可用串口。"""
    from serial.tools import list_ports

    ports = [p.device for p in list_ports.comports()]
    if preferred in ports:
        return preferred
    if ports:
        print(f"[warn] {preferred} 不在线, 回退到 {ports[0]}")
        print(f"[warn] 当前在线串口: {', '.join(ports)}")
        return ports[0]
    raise SystemExit(
        f"[error] 没有找到任何串口。\n"
        f"        如果 {preferred} 不见了, 请拔插一次 USB 线或按板子上的 RST 键。"
    )


def main() -> int:
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_SECONDS
    wanted = sys.argv[2] if len(sys.argv) > 2 else DEFAULT_PORT
    port = pick_port(wanted)

    s = serial.Serial()
    s.port = port
    s.baudrate = BAUD
    s.timeout = 1
    # 关键: 打开时先别让驱动乱拉线
    s.dtr = False
    s.rts = False
    s.open()
    # 再确认一次, 有些驱动会忽略 open 之前设置的值
    s.dtr = False
    s.rts = False

    print(f"[info] 已连接 {port} @ {BAUD}, 被动读取 {seconds:.0f} 秒 (不做复位)")
    print("-" * 60)

    count = 0
    try:
        end = time.time() + seconds
        while time.time() < end:
            try:
                raw = s.readline()
            except serial.SerialException as e:
                print(f"\n[error] 读取失败: {e}")
                print("[error] 如果 COM 口消失了, 拔插 USB 线恢复")
                return 1
            if not raw:
                continue
            count += 1
            # 直接按 utf-8 解码, 不要用 Windows 的 GBK 控制台编码,
            # 否则中文会抛 UnicodeEncodeError 把脚本打断。
            text = raw.decode("utf-8", "replace").rstrip("\r\n")
            sys.stdout.buffer.write(text.encode("utf-8", "replace") + b"\n")
            sys.stdout.buffer.flush()
    except KeyboardInterrupt:
        print("\n[info] 用户中断")
    finally:
        # 一定要走到这里, 否则线可能被按着不放
        try:
            s.dtr = False
            s.rts = False
            s.close()
        except Exception:
            pass

    print("-" * 60)
    print(f"[info] 结束, 共收到 {count} 行")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())