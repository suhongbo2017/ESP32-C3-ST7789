#!/usr/bin/env python3
"""
安全地往 ESP32-C3-SuperMini 串口发一条命令, 然后被动读取回应。

与 capture.py 用同样的 DTR/RTS 处理 (不误复位、finally 必定释放),
区别是本脚本会先写入一条命令再读日志。

为什么需要它:
    README 里提过「capture.py 只读, 要发命令得自己开串口写」——
    直接在别的工具里打开串口很容易把芯片按在复位态, 所以补上这个工具。

用法:
    python tools/serial_cmd.py t 15          # 发 't', 读 15 秒
    python tools/serial_cmd.py i 8           # 发 'i', 读 8 秒
    python tools/serial_cmd.py p 5 COM5      # 指定串口
"""

import sys
import time

import serial

DEFAULT_PORT = "COM5"
BAUD = 115200

# 设备支持的单字符命令（避免误发把设备搞乱）
KNOWN = {
    "p": "下一页", "n": "自动轮播", "r": "刷新行情", "m": "演示模式",
    "d": "视觉自检", "s": "诊断扫描", "i": "设备状态", "t": "HTTP 自测",
    "w": "进配网", "W": "清凭据配网", "c": "重连", "h": "帮助",
    "1": "色彩配置1", "2": "色彩配置2", "3": "色彩配置3", "4": "色彩配置4",
}


def pick_port(preferred: str) -> str:
    from serial.tools import list_ports

    ports = [p.device for p in list_ports.comports()]
    if preferred in ports:
        return preferred
    if ports:
        print(f"[warn] {preferred} 不在线, 回退到 {ports[0]}")
        return ports[0]
    raise SystemExit(
        f"[error] 没有找到任何串口。\n"
        f"        如果 {preferred} 不见了, 请拔插一次 USB 线或按板子上的 RST 键。"
    )


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2

    cmd = sys.argv[1]
    seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 10.0
    wanted = sys.argv[3] if len(sys.argv) > 3 else DEFAULT_PORT

    if len(cmd) == 1 and cmd not in KNOWN:
        print(f"[error] 未知命令 {cmd!r}; 已知命令: {', '.join(sorted(KNOWN))}")
        return 2

    port = pick_port(wanted)

    s = serial.Serial()
    s.port = port
    s.baudrate = BAUD
    s.timeout = 1
    s.dtr = False          # 关键: 先别让驱动乱拉线
    s.rts = False
    s.open()
    s.dtr = False          # 有些驱动会忽略 open 前的设置, 再确认一次
    s.rts = False

    desc = KNOWN.get(cmd, "多字符输入")
    print(f"[info] {port} @ {BAUD}  发送 {cmd!r} ({desc}), 然后读 {seconds:.0f} 秒")
    print("-" * 60)

    lines = 0
    try:
        time.sleep(0.3)
        s.reset_input_buffer()          # 丢掉发送前的残留
        s.write(cmd.encode("ascii"))
        s.flush()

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
            lines += 1
            text = raw.decode("utf-8", "replace").rstrip("\r\n")
            sys.stdout.buffer.write(text.encode("utf-8", "replace") + b"\n")
            sys.stdout.buffer.flush()
    except KeyboardInterrupt:
        print("\n[info] 用户中断")
    finally:
        try:
            s.dtr = False
            s.rts = False
            s.close()
        except Exception:
            pass

    print("-" * 60)
    print(f"[info] 结束, 共收到 {lines} 行")
    return 0


if __name__ == "__main__":
    sys.exit(main())