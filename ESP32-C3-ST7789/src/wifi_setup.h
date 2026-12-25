#pragma once
/*
 * wifi_setup.h —— WiFi 配网（AP 热点 + Web 配置页，凭据存 NVS）
 * ---------------------------------------------------------------------------
 * 凭据优先级：
 *   1. NVS 里已保存的 SSID/密码（上次网页配网的结果）
 *   2. src/secrets.h（可选，编译期兜底）
 *   3. 都没有 -> 进入 AP 配网模式
 *
 * 配网模式：开一个热点 FutuBoard-XXXX（密码见 wifi_setup.cpp 的 AP_PASSWORD 配置，屏上会显示），
 *            浏览器打开 http://192.168.4.1 填写。
 *   - 屏上显示热点名/密码/网址，不用猜
 *   - 扫描在“纯 STA 独占射频”时做（AP 在跑时扫描不可靠，实测过）
 *   - 30 分钟无客户端连接才超时，超时直接重启（保证热点重新广播）
 *   - STA 连续失败 3 次也会自动进配网，不用长按任何键
 *
 * 内部用 ESP32 内置 WebServer（同步式），只在配网模式下 begin()，
 * 配网结束立刻 stop() —— 避免常驻占用 RAM（C3 只有 320KB）。
 */
#include <stdint.h>

enum WifiMode : uint8_t {
  WIFI_MODE_STA_OK = 0,      // 已连上
  WIFI_MODE_STA_CONNECTING,  // 正在连
  WIFI_MODE_STA_FAIL,        // 连不上（退避重试中）
  WIFI_MODE_CONFIG,          // AP 配网模式
};

void        wfBegin();             // 读凭据并启动 STA（无凭据则进配网）
void        wfPoll();              // 主循环里调用：驱动状态机 + 配网时处理 HTTP
WifiMode    wfMode();
bool        wfConnected();
const char *wfSsid();              // 当前使用/已保存的 SSID
const char *wfApSsid();            // 配网热点名（FutuBoard-XXXX）
const char *wfApIpText();          // "192.168.4.1"
void        wfEnterConfigMode();   // 手动进配网（串口 'w'）
void        wfForgetAndConfig();   // 清空凭据并进配网（BOOT 长按 3 秒 / 串口 'W'）
void        wfReconnect();         // 退出配网并重连已保存的 WiFi（串口 'c'）
void        wfDiagScan();          // 诊断扫描：逐条打印 AP/信道/RSSI（串口 's'）
void        wfPrintStatus();       // 打印完整设备状态（串口 'i'）
void        wfSelfTest();          // HTTP 自测：请求自己的配网页（串口 't'）

// 串口配网：完全绕过 AP 热点和手机，USB 线 + PC 即可（最可靠的配网方式）
void        wfSerialConfigStart(); // 进入串口配网（等同串口发 'C'）
bool        wfSerialConfigActive();
void        wfSerialConfigFeed(char c);   // 把串口收到的字符喂进来
int8_t      wfRssi();