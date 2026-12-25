/*
 * wifi_setup.cpp —— AP 热点 + Web 配置页配网
 * ---------------------------------------------------------------------------
 * 页面是纯手写 HTML，零外部资源（不能依赖 CDN —— 配网时设备还没连上外网）。
 * WebServer 只在配网模式 begin()，配网结束 stop()，避免常驻吃 RAM。
 */
#include <Arduino.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiUdp.h>

#include "config.h"
#include "ui.h"
#include "wifi_setup.h"

// secrets.h 是可选的编译期兜底（配网成功后 NVS 优先）
#if __has_include("secrets.h")
  #include "secrets.h"
#else
  #define WIFI_SSID ""
  #define WIFI_PASS ""
#endif

#define NVS_NAMESPACE  "futuboard"
#define STA_TIMEOUT_MS 15000      // 单次连接尝试超时
#define CONFIG_TIMEOUT_MS (30UL * 60UL * 1000UL)   // 配网模式最长 30 分钟（且有客户端时不计时）
#define MAX_FAIL_BEFORE_CONFIG 3  // 连续失败几次就自动进配网
#define SCAN_MS_PER_CHAN 300      // 每信道扫描时长；13 信道约 4~7 秒。调小更快但可能漏 AP

// AP 是否加密。
// 注意：开放热点在 Android 上可能被判为“无互联网”而自动切回移动数据/家里 WiFi，
// 表现为「连了一下就断」。密码是一种解法，但我们不用密码 ——
// 改用 DNS 通配 + captive-portal 探测端点（见 handleGenerate204 等），
// 让手机认为这个网络“正常”，从而稳定保持连接。
#define AP_USE_PASSWORD 0
#define AP_PASSWORD     "CHANGE_ME_AP_PASSWORD"   // 仅在 AP_USE_PASSWORD=1 时生效，请改为随机强密码

static Preferences prefs;
static WebServer   server(80);
static DNSServer   dnsServer;      // 通配 DNS：所有域名解析到 192.168.4.1

static WifiMode g_mode       = WIFI_MODE_STA_CONNECTING;
static char     g_ssid[33]   = { 0 };
static char     g_pass[65]   = { 0 };
static char     g_apSsid[24] = { 0 };
static char     g_apIp[16]   = "192.168.4.1";

static uint32_t g_retryAt     = 0;
static uint32_t g_backoff     = 5000;
static uint8_t  g_failCount   = 0;
static uint32_t g_connectAt   = 0;
static uint32_t g_configSince = 0;
static uint32_t g_lastCfgLog   = 0;
static uint32_t g_cfgEnteredAt = 0;

// 扫描结果缓存为 HTML 片段。
// 为什么缓存：ESP32 在 AP 模式下扫描会让已连上的客户端掉线（信道切换），
// 所以只在“进配网时（还没人连）”扫一次，页面直接用手动缓存；
// 用户要重新扫描就点按钮，主动触发并接受短暂断连。
static String g_optionsHtml;
static String g_scanList;           // 扫描到的 SSID 列表，格式 "\nSSID1\nSSID2\n"
static int    g_lastScanN = -999;   // 最近一次扫描返回码（诊断用）

// 保存前的零成本校验：名字是否在刚才的扫描结果里。
// 为什么不直接 WiFi.begin() 验证：C3 只有一个射频，连接时要切信道，
// AP 必须跟着跳 → 手机必掉线。AP 配网体验优先，所以
// 只在扫描结果里查名字（不到 1ms、不切信道），密码交给重启后验证。
static bool ssidInScanList(const String &s) {
  if (!s.length() || g_scanList.length() < 2) return false;
  return g_scanList.indexOf("\n" + s + "\n") >= 0;
}
static String g_lastSaveError;      // 上次保存/验证失败原因（显示在配网页上）

static void serialConfigTimeoutCheck();   // 定义在文件末尾的串口配网区，这里先声明

// ============================ 配网页面（在 flash 里，不占 RAM）============================
static const char PAGE_HTML[] = R"HTML(<!DOCTYPE html>
<html lang="zh-CN"><head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>FutuBoard 配网</title>
<style>
 :root{color-scheme:dark}
 body{font-family:-apple-system,system-ui,"Segoe UI",sans-serif;background:#12151c;color:#e6e6e6;
      margin:0;padding:24px;display:flex;justify-content:center}
 .card{width:100%;max-width:420px;background:#1b2029;border-radius:14px;padding:22px;
       box-shadow:0 8px 30px #0008}
 h1{font-size:19px;margin:0 0 4px}
 p.sub{color:#8b93a3;font-size:13px;margin:0 0 18px;line-height:1.6}
 label{display:block;font-size:13px;color:#9aa3b2;margin:14px 0 6px}
 select,input{width:100%;box-sizing:border-box;padding:11px;border-radius:9px;
              border:1px solid #2d3442;background:#0e1116;color:#e6e6e6;font-size:15px}
 button{width:100%;margin-top:20px;padding:13px;border:0;border-radius:9px;font-size:16px;
        background:#2f6df6;color:#fff;font-weight:600}
 button.ghost{background:transparent;color:#8b93a3;border:1px solid #2d3442;
              font-weight:400;margin-top:10px}
 .hint{font-size:12px;color:#6b7383;margin-top:18px;line-height:1.7}
 .chk{display:flex;gap:8px;align-items:center;font-size:14px;color:#c9d1de;
      margin-top:18px}
 .chk input{width:auto;margin:0}
 .ok{background:#12351f;border:1px solid #1f6b3d;padding:16px;border-radius:9px;color:#7fe0a0;
     line-height:1.6}
 .err{background:#3a1414;border:1px solid #7a2a2a;padding:14px;border-radius:9px;color:#ff9c9c;
      line-height:1.7;margin:0 0 16px;font-size:13px}
 b{color:#e6e6e6}
</style></head><body>
<div class="card">
  <h1>FutuBoard 配网</h1>
  <p class="sub">选择你的 WiFi 并输入密码，保存后设备会自动重启并开始显示行情。验证通过才会保存。</p>
  %ERROR%
  <form method="POST" action="/save">
    <label>附近的 WiFi</label>
    <select name="ssid">%OPTIONS%</select>
    <label>或手动输入名称（隐藏网络）</label>
    <input name="ssid_manual" placeholder="留空则用上面的选择" autocomplete="off">
    <label>密码</label>
    <input type="password" name="pass" placeholder="没有密码就留空" autocomplete="off">
    <label class="chk"><input type="checkbox" name="verify">
      保存前先试连一次</label>
    <p class="hint" style="margin:6px 0 0">
      <b>不勾选（推荐）：不会掉线。</b>保存后设备重启自己连；
      连不上会自动退回配网，并在本页顶部告诉你原因。<br>
      <b>勾选：</b>能立刻知道密码对不对，但 C3 只有一个射频，
      连目标 WiFi 会切信道，<b>热点会掉 20 秒左右</b>，需要重连后刷新。</p>
    <button type="submit">保存并重启</button>
  </form>
  <form method="POST" action="/reset" onsubmit="return confirm('清除已保存的 WiFi？')">
    <button class="ghost" type="submit">清除已保存的 WiFi</button>
  </form>
  <p class="hint">设备热点：<b>%APSSID%</b>（无密码）<br>当前已保存：<b>%CURRENT%</b><br>
    <a href="/scan" style="color:#7fa6ff">重新扫描附近的 WiFi</a>
    （扫描时热点会短暂断连，刷新页面即恢复）<br>
    系统若提示「无法访问互联网」是正常的（设备本身没接外网），选「保持连接」即可。</p>
</div></body></html>)HTML";

static const char PAGE_VERIFYING[] = R"HTML(<!DOCTYPE html>
<html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta http-equiv="refresh" content="25;url=/">
<title>正在验证</title>
<style>:root{color-scheme:dark}body{font-family:system-ui,sans-serif;background:#12151c;
color:#e6e6e6;padding:32px;display:flex;justify-content:center}
.card{max-width:400px;background:#16202e;border:1px solid #2c4a6b;border-radius:14px;
padding:22px;line-height:1.9}b{color:#8fc2ff}</style></head><body>
<div class="card"><b>正在用 &ldquo;%SSID%&rdquo; 试连 WiFi…</b><br>
最多等 20 秒，验证通过才会保存。<br><br>
⚠️ <b>你的手机会从 %APSSID% 掉线，这是正常的</b> —— C3 只有一个射频，
连目标 WiFi 时要切信道，热点会跟着跳过去。<br><br>
<b>请等 20 秒后重新连上 %APSSID%，再刷新本页</b>，
就会看到验证成功还是失败（页面 25 秒后也会自动刷新）。</div>
</body></html>)HTML";

static const char PAGE_SAVED[] = R"HTML(<!DOCTYPE html>
<html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>已保存</title>
<style>:root{color-scheme:dark}body{font-family:system-ui,sans-serif;background:#12151c;
color:#e6e6e6;padding:32px;display:flex;justify-content:center}
.card{max-width:380px;background:#12351f;border:1px solid #1f6b3d;border-radius:14px;
padding:22px;line-height:1.8}b{color:#fff}</style></head><body>
<div class="card">已保存 <b>%SSID%</b><br>设备正在重启，几秒后开始拉取行情。</div>
</body></html>)HTML";

static const char PAGE_SCANNING[] = R"HTML(<!DOCTYPE html>
<html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta http-equiv="refresh" content="12;url=/">
<title>扫描中</title>
<style>:root{color-scheme:dark}body{font-family:system-ui,sans-serif;background:#12151c;
color:#e6e6e6;padding:32px;display:flex;justify-content:center}
.card{max-width:400px;background:#2a2213;border:1px solid #6b5220;border-radius:14px;
padding:22px;line-height:1.9}b{color:#ffd479}</style></head><body>
<div class="card"><b>正在扫描附近的 WiFi…</b><br>
扫描需要独占无线射频，所以<b>热点会断开约 5~10 秒</b>。<br><br>
等手机重新连上 <b>%APSSID%</b> 后，本页会自动刷新显示结果。</div>
</body></html>)HTML";

// ============================ 工具 ============================
static String htmlEscape(const String &in) {
  String out;
  out.reserve(in.length() + 16);
  for (size_t i = 0; i < in.length(); ++i) {
    char c = in[i];
    switch (c) {
      case '&':  out += F("&amp;");  break;
      case '<':  out += F("&lt;");   break;
      case '>':  out += F("&gt;");   break;
      case '"':  out += F("&quot;"); break;
      case '\'': out += F("&#39;");  break;
      default:   out += c;           break;
    }
  }
  return out;
}

static void buildApSsid() {
  uint8_t mac[6] = { 0 };
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(g_apSsid, sizeof(g_apSsid), "FutuBoard-%02X%02X", mac[4], mac[5]);
}

// 开热点。统一入口，必带日志（排查时看串口就知道 AP 到底开没开成功）
static bool startAp() {
  bool ok = WiFi.softAP(g_apSsid, AP_USE_PASSWORD ? AP_PASSWORD : nullptr);
  Serial.printf("[CFG] softAP ssid=\"%s\" pwd=%s -> %s ip=%s ch=%d clients=%d\n",
                g_apSsid, AP_USE_PASSWORD ? "yes" : "no", ok ? "ok" : "FAIL",
                WiFi.softAPIP().toString().c_str(), WiFi.channel(),
                WiFi.softAPgetStationNum());
  return ok;
}

// AP 自愈：万一热点掉了（历史 bug / 异常），检查并开回来
static void ensureApAlive() {
  if ((WiFi.getMode() & WIFI_MODE_AP) && (uint32_t)WiFi.softAPIP() != 0) return;

  Serial.printf("[CFG] AP 异常! mode=%d ap_ip=%s -> 重新开启热点\n",
                (int)WiFi.getMode(), WiFi.softAPIP().toString().c_str());
  WiFi.mode(WIFI_AP_STA);
  startAp();
}

// ============================ 配网画面 ============================
// 扫描要 7 秒左右（13 个信道），这段时间热点还没开。
// 必须先告诉用户「正在扫描」，否则他会以为设备死了。
static void drawScanningScreen() {
  tft.fillScreen(COLOR_BG);
  uiDrawCnText(8, 8, "配网模式", ST77XX_WHITE, 4);
  uiDrawCnText(8, 70, "正在扫描", ST77XX_WHITE, 4);
  uiDrawCnText(8, 100, "附近的 WiFi", ST77XX_WHITE, 8);
  uiDrawCnText(8, 160, "约需十秒", COLOR_DIM, 4);
  uiDrawCnText(8, 190, "完成后开热点", COLOR_DIM, 6);
}

static void drawConfigScreen() {
  tft.fillScreen(COLOR_BG);

  uiDrawCnText(8, 8, "配网模式", ST77XX_WHITE, 4);

  uiDrawCnText(8, 40, "热点", COLOR_DIM, 2);
  tft.setTextSize(2);
  tft.setTextColor(ST77XX_YELLOW, COLOR_BG);
  tft.setCursor(8, 58);
  tft.print(g_apSsid);

  uiDrawCnText(8, 88, AP_USE_PASSWORD ? "密码" : "无密码", COLOR_DIM, 3);
  tft.setTextSize(2);
  tft.setTextColor(tft.color565(255, 200, 90), COLOR_BG);
  tft.setCursor(8, 106);
  tft.print(AP_USE_PASSWORD ? AP_PASSWORD : "open");

  uiDrawCnText(8, 136, "浏览器打开", COLOR_DIM, 5);
  tft.setTextSize(2);
  tft.setTextColor(tft.color565(80, 230, 130), COLOR_BG);
  tft.setCursor(8, 154);
  tft.print("http://");
  tft.setCursor(8, 172);
  tft.print(g_apIp);

  uiDrawCnText(8, 202, "选 WiFi 输密码保存", ST77XX_WHITE, 10);
  uiDrawCnText(8, 226, "然后设备会重启", COLOR_DIM, 8);
  uiDrawCnText(8, 254, "十分钟无客户端", COLOR_DIM, 7);
  uiDrawCnText(8, 274, "会自动重启", COLOR_DIM, 5);
}

// 扫描并缓存。verbose=true 时逐条打印（排查用，全部用 ASCII 避免串口抓取乱码）
static int doScanAndCache(bool verbose) {
  g_optionsHtml = "";
  g_scanList = "\n";

  int clients = WiFi.softAPgetStationNum();
  Serial.printf("[SCAN] start mode=%d ap_clients=%d ch=%d heap=%u\n",
                (int)WiFi.getMode(), clients, WiFi.channel(),
                (unsigned)ESP.getFreeHeap());

  uint32_t t0 = millis();
  // 同步主动扫描，每信道最多 SCAN_MS_PER_CHAN 毫秒
  int n = WiFi.scanNetworks(false /*async*/, false /*hidden*/, false /*passive*/, SCAN_MS_PER_CHAN);
  uint32_t dt = millis() - t0;

  const char *err = (n == WIFI_SCAN_RUNNING) ? "RUNNING"
                  : (n == WIFI_SCAN_FAILED)  ? "FAILED"
                  : (n < 0)                  ? "UNKNOWN"
                                             : "OK";
  Serial.printf("[SCAN] result n=%d (%s) dt=%lums\n", n, err, (unsigned long)dt);

  if (n > 0) {
    for (int i = 0; i < n; ++i) {
      String s = WiFi.SSID(i);
      if (verbose) {
        Serial.printf("[SCAN]   %2d) ssid=\"%s\" rssi=%d ch=%d enc=%d\n", i, s.c_str(),
                      WiFi.RSSI(i), WiFi.channel(i), (int)WiFi.encryptionType(i));
      }
      if (!s.length()) continue;
      g_scanList += s + "\n";
      String e = htmlEscape(s);
      g_optionsHtml += F("<option value=\"");
      g_optionsHtml += e;
      g_optionsHtml += F("\">");
      g_optionsHtml += e;
      g_optionsHtml += F(" (");
      g_optionsHtml += String(WiFi.RSSI(i));
      g_optionsHtml += F(" dBm)</option>");
    }
    WiFi.scanDelete();
  } else {
    Serial.printf("[SCAN] 无结果（返回码 %d）—— 原因排查见 README 配网排障\n", n);
  }

  Serial.printf("[SCAN] end   mode=%d ap_clients=%d ch=%d\n",
                (int)WiFi.getMode(), WiFi.softAPgetStationNum(), WiFi.channel());

  g_lastScanN = n;
  return n;
}

static void scanAndCache() {
  doScanAndCache(false);
  if (!g_optionsHtml.length()) {
    g_optionsHtml = F("<option value=\"\">（未扫描到，请手动输入下方名称）</option>");
  }
}

// 串口 's' 的诊断扫描：不改 AP 状态（会短暂踢掉客户端）
void wfDiagScan() {
  Serial.println(F("[SCAN] ===== 诊断扫描 ====="));
  doScanAndCache(true);
  Serial.printf("[SCAN] cached options = %u bytes\n", (unsigned)g_optionsHtml.length());
}

// ============================ Captive portal 探测端点 ============================
// 为什么要这个：开放热点在 Android/iOS/Windows 上会被探测“能不能上网”。
// 探测失败时 Android 会把这个 WiFi 标成“无互联网”并自动切回移动数据/家里 WiFi，
// 用户看到的就是「连了一下就断」。
// 配上通配 DNS（所有域名都指向 192.168.4.1），这些探测请求会打到我们这里。
// 只要按各平台期望的格式回应，系统就认为网络正常，会稳定保持连接。
static void handleGenerate204() {          // Android / ChromeOS
  server.send(204, "text/plain", "");
}
static void handleAppleDetect() {          // iOS / macOS
  server.send(200, "text/html",
              F("<HTML><HEAD><TITLE>Success</TITLE></HEAD><BODY>Success</BODY></HTML>"));
}
static void handleWindowsDetect() {        // Windows
  server.send(200, "text/plain", "Microsoft Connect Test");
}

static void handleRoot() {
  g_configSince = millis();   // 有人访问就算"有操作"，延长配网窗口

  // 故意不在这里自动扫描：AP 上已有客户端时扫描会踢掉它，
  // 而且多半会失败。列表由“进配网时的预扫”提供，重新扫描走 /scan。
  if (!g_optionsHtml.length()) {
    g_optionsHtml = F("<option value=\"\">（未扫描到，请手动输入下方名称）</option>");
  }

  String page = PAGE_HTML;
  page.replace("%OPTIONS%", g_optionsHtml);
  page.replace("%APSSID%", g_apSsid);
  page.replace("%CURRENT%", g_ssid[0] ? htmlEscape(String(g_ssid)) : String("（无）"));
  page.replace("%ERROR%", g_lastSaveError.length()
                              ? ("<div class=\"err\">上次未保存成功：" +
                                 htmlEscape(g_lastSaveError) + "</div>")
                              : String(""));

  server.send(200, "text/html; charset=utf-8", page);
}

// 重新扫描：
// ⚠️ 不动 AP！早期版本为了扫描可靠会临时关掉 AP，结果热点消失 5~10 秒，
//    用户以为设备坏了（“无法扫描到 AP”）。
//    现在接受“AP 在跑时扫描结果可能不全”，但热点永远不会消失。
static void handleScan() {
  g_configSince = millis();
  doScanAndCache(true);
  server.sendHeader("Location", "/");
  server.send(302, "text/plain", "");
}

// ---- 断开原因码 ----
// WiFi.status() 只能给出笼统的 DISCONNECTED，看不出是密码错还是信号问题。
// ESP-IDF 的事件里带了精确原因码：202/15/204 = 密码错，201 = 找不到 AP。
static volatile int g_discReason = 0;

static const char *reasonName(int r) {
  switch (r) {
    case 201: return "NO_AP_FOUND 找不到该 AP";
    case 202: return "AUTH_FAIL 认证失败（多半是密码错）";
    case 203: return "ASSOC_FAIL 关联失败";
    case 204: return "HANDSHAKE_TIMEOUT 握手超时（多半是密码错）";
    case 205: return "CONNECTION_FAIL 连接失败（AP 拒绝）";
    case 15:  return "4WAY_HANDSHAKE_TIMEOUT（多半是密码错）";
    case 2:   return "AUTH_EXPIRE 认证过期";
    case 200: return "BEACON_TIMEOUT 信号丢了";
    default:  return "UNKNOWN";
  }
}

static void onWifiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
  if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    g_discReason = info.wifi_sta_disconnected.reason;
    Serial.printf("[WIFI-EVT] disconnect reason=%d (%s)\n", g_discReason,
                  reasonName(g_discReason));
  }
}

// 把 wl_status_t 变成可读符号，排查连接失败时最关键的一行日志
static const char *staStatusName(wl_status_t s) {
  switch (s) {
    case WL_IDLE_STATUS:     return "IDLE";
    case WL_NO_SSID_AVAIL:   return "NO_SSID_AVAIL";    // 找不到这个 SSID
    case WL_SCAN_COMPLETED:  return "SCAN_COMPLETED";
    case WL_CONNECTED:       return "CONNECTED";
    case WL_CONNECT_FAILED:  return "CONNECT_FAILED";   // 多半是密码错
    case WL_CONNECTION_LOST: return "CONNECTION_LOST";
    case WL_DISCONNECTED:    return "DISCONNECTED";
    default:                 return "?";
  }
}

// 写凭据到 NVS。
// ⚠️ 关键：必须 end() 关掉句柄（= 提交落盘），否则后面的 ESP.restart()
//    可能让写入丢掉 —— 表现为“明明保存了，重启后却没有凭据”。
//    写完立即回读校验，不信任写操作。
static bool saveCreds(const String &ssid, const String &pass) {
  Preferences w;
  if (!w.begin(NVS_NAMESPACE, false)) {
    Serial.println(F("[CFG] nvs write: begin FAIL"));
    return false;
  }
  size_t a = w.putString("ssid", ssid);
  size_t b = w.putString("pass", pass);
  w.end();
  Serial.printf("[CFG] nvs write: ssid=%u pass=%u bytes; handle closed (committed)\n",
                (unsigned)a, (unsigned)b);

  Preferences r;
  r.begin(NVS_NAMESPACE, true);
  String back = r.getString("ssid", "");
  r.end();

  bool ok = (back == ssid);
  Serial.printf("[CFG] nvs readback: \"%s\" -> %s\n", back.c_str(), ok ? "MATCH" : "MISMATCH");
  return ok;
}

// 用这组凭据实际连一次。连上了才允许保存 —— 避免存下错密码，
// 然后重启后连不上、用户还得重新配网（这就是之前“配网没成功”的典型体验）。
static bool verifyCreds(const String &ssid, const String &pass, String &whyOut) {
  Serial.printf("[CFG] verify ssid=\"%s\" pass_len=%u (max 20s)\n", ssid.c_str(),
                (unsigned)pass.length());

  // 先断开上一次的 STA 尝试（false = 不关射频，AP/配网页不受影响）
  WiFi.disconnect(false, false);
  delay(150);
  WiFi.mode(WIFI_AP_STA);        // 保持 AP，配网页不会断

  wl_status_t before = WiFi.status();
  g_discReason = 0;
  WiFi.begin(ssid.c_str(), pass.c_str());
  Serial.printf("[CFG] begin done, status_before=%d(%s)\n", (int)before,
                staStatusName(before));

  uint32_t t0 = millis();
  while (millis() - t0 < 20000) {
    wl_status_t st = WiFi.status();
    uint32_t el = millis() - t0;

    if (st == WL_CONNECTED) {
      Serial.printf("[CFG] verify OK: ip=%s rssi=%d ch=%d after %lums\n",
                    WiFi.localIP().toString().c_str(), WiFi.RSSI(), WiFi.channel(),
                    (unsigned long)el);
      whyOut = "";
      return true;
    }

    // ⚠️ WiFi.begin() 是异步的：它不会立即重置 status，第一次读到的往往是
    //    上一次连接失败的残留值。实测 0ms 就报 NO_SSID_AVAIL，把一个扫得到、
    //    信号 -35dBm 的网络误判成“找不到”。因此前 3 秒只等、不判定失败。
    if (el > 3000) {
      if (st == WL_NO_SSID_AVAIL) {
        whyOut = "找不到这个 WiFi（名字拼错，或超出信号范围）";
        break;
      }
      if (st == WL_CONNECT_FAILED) {
        whyOut = "连接被拒（八成是密码错了）";
        break;
      }
    }
    delay(100);
  }

  wl_status_t fin = WiFi.status();
  if (!whyOut.length()) {
    if (g_discReason) whyOut = String("连接失败：") + reasonName(g_discReason);
    else              whyOut = "连接超时（信号太弱、密码错或该 WiFi 是 5GHz 专用）";
  }
  Serial.printf("[CFG] verify FAIL: %s  status=%d(%s) reason=%d(%s) elapsed=%lums\n",
                whyOut.c_str(), (int)fin, staStatusName(fin), g_discReason,
                reasonName(g_discReason), (unsigned long)(millis() - t0));
  WiFi.disconnect(false, false);   // 不断射频，AP 继续服务
  return false;
}

// 把“上次为何没连上”写进 NVS，下次进配网时显示在页面上。
// 用途：用户选择“跳过验证直接保存”时，失败原因只能在重启后才知道。
static void saveLastError(const String &msg) {
  Preferences w;
  if (!w.begin(NVS_NAMESPACE, false)) return;
  w.putString("last_err", msg);
  w.end();
}

// 验证结束后把 AP 恢复到初始信道（1），让手机更容易重连上
static void restoreApChannel() {
  WiFi.softAPdisconnect(false);
  startAp();
  dnsServer.stop();
  dnsServer.start(53, "*", WiFi.softAPIP());
}

static void handleSave() {
  g_configSince = millis();

  String ssid = server.hasArg("ssid_manual") ? server.arg("ssid_manual") : String();
  ssid.trim();
  bool manual = ssid.length() > 0;   // 手动输入 = 可能是隐藏网络，不能硬拦
  if (!manual) ssid = server.arg("ssid");
  ssid.trim();

  String pass = server.hasArg("pass") ? server.arg("pass") : String();

  if (!ssid.length()) {
    server.send(400, "text/html; charset=utf-8",
                F("<meta charset=\"utf-8\">SSID 不能为空，请返回重填。"));
    return;
  }

  // 2) 零成本检查：名字是否在刚才的扫描结果里（不切信道、不掉线）
  //    这是 AP 配网不掉线的关键 —— 把“验证”从设备侧移到重启之后。
  //    注意：手动输入的不硬拦（隐藏网络扫不到 SSID），只提醒。
  if (!ssidInScanList(ssid)) {
    if (manual) {
      Serial.printf("[CFG] 手动输入的 SSID \"%s\" 不在扫描列表，仍然允许保存（可能是隐藏网络）\n",
                    ssid.c_str());
    } else if (g_scanList.length() > 1) {
      g_lastSaveError = "扫描列表里没有 \"" + ssid +
                        "\" —— 确认拼写（大小写敏感）；注意 ESP32 只支持 2.4GHz";
      saveLastError(g_lastSaveError);
      Serial.printf("[CFG] SSID \"%s\" 不在扫描列表里，拒绝保存\n", ssid.c_str());
      // 必须回一个响应，否则浏览器会一直转圈直到超时
      server.sendHeader("Location", "/");
      server.send(303, "text/plain", "");
      return;                        // 首页会显示这个错误
    } else {
      Serial.println(F("[CFG] 扫描列表为空，跳过名字检查"));
    }
  }

  // 3) 可选：用户主动要求“先试连一次”（会掉线，但能立刻知道密码对不对）
  if (server.hasArg("verify")) {
    // 先把“正在验证”页发出去。验证会切信道、手机必掉线，
    // 所以用户需要先看到这个页面（它 25 秒后会自动刷新回首页）。
    String wait = PAGE_VERIFYING;
    wait.replace("%SSID%", htmlEscape(ssid));
    wait.replace("%APSSID%", g_apSsid);
    server.send(200, "text/html; charset=utf-8", wait);
    delay(300);

    String why;
    if (!verifyCreds(ssid, pass, why)) {
      g_lastSaveError = why;
      saveLastError(why);
      Serial.println(F("[CFG] 凭据未通过验证，不写入 NVS"));
      restoreApChannel();   // 验证把信道带歪了，恢复一下，方便手机重连
      return;               // 首页会自动刷新并显示这个错误
    }
    restoreApChannel();
  } else {
    Serial.println(F("[CFG] 直接保存，不在设备上验证（不切信道，不会掉线）"));
  }

  // 4) 写入 NVS 并回读校验
  if (!saveCreds(ssid, pass)) {
    g_lastSaveError = "写入 NVS 失败（回读校验不一致）";
    saveLastError(g_lastSaveError);
    Serial.println(F("[CFG] NVS 写入失败"));
    server.sendHeader("Location", "/");
    server.send(303, "text/plain", "");
    return;
  }
  saveLastError("");
  // 保存成功：清掉“上次失败原因”，并让配网页下次不显示旧错误
  g_lastSaveError = "";

  String page = PAGE_SAVED;
  page.replace("%SSID%", htmlEscape(ssid));
  server.send(200, "text/html; charset=utf-8", page);

  delay(1200);      // 让浏览器把响应收完
  ESP.restart();
}

static void handleReset() {
  prefs.remove("ssid");
  prefs.remove("pass");
  Serial.println(F("[WIFI] 已清除保存的凭据"));
  server.send(200, "text/html; charset=utf-8",
              F("<meta charset=\"utf-8\">已清除，设备正在重启。<meta http-equiv=\"refresh\" "
                "content=\"3;url=/\">"));
  delay(1200);
  ESP.restart();
}

static void handleStatus() {
  String j = F("{\"mode\":\"");
  j += (g_mode == WIFI_MODE_CONFIG ? "config" : "sta");
  j += F("\",\"connected\":");
  j += (WiFi.status() == WL_CONNECTED ? "true" : "false");
  j += F(",\"ip\":\"");
  j += (g_mode == WIFI_MODE_CONFIG ? g_apIp : WiFi.localIP().toString().c_str());
  j += F("\",\"saved_ssid\":\"");
  j += htmlEscape(String(g_ssid));
  j += F("\",\"rssi\":");
  j += String(WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0);
  j += F(",\"ap_clients\":");
  j += String(WiFi.softAPgetStationNum());
  j += F(",\"channel\":");
  j += String(WiFi.channel());
  j += F(",\"last_scan_n\":");
  j += String(g_lastScanN);
  j += F(",\"scan_options\":");
  j += String((unsigned)g_optionsHtml.length());
  j += F("}");
  server.send(200, "application/json; charset=utf-8", j);
}

static void handleNotFound() {
  // 通配 DNS 会把任意域名指到设备，所以任何未知路径都引导回配置页
  // （用户随手输个网址也能到配网页，这是 captive portal 的标准做法）
  server.sendHeader("Location", "/");
  server.send(302, "text/plain", "");
}

// ============================ 模式切换 ============================
static void startSta() {
  WiFi.disconnect(false, false);   // 清掉上一次的 STA 尝试（不动射频）
  delay(100);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);          // 常供电看板：关省电换低延迟
  WiFi.begin(g_ssid, g_pass);
  g_mode      = WIFI_MODE_STA_CONNECTING;
  g_connectAt = millis();
  Serial.printf("[WIFI] 连接 \"%s\" ...\n", g_ssid);
}

void wfEnterConfigMode() {
  if (g_mode == WIFI_MODE_CONFIG) return;

  Serial.printf("[WIFI] enter config mode: ap=\"%s\" url=http://%s\n", g_apSsid, g_apIp);

  // 1) 先画「正在扫描」——扫描要几秒，热点这期间还没开，不能让用户干等黑屏
  drawScanningScreen();
  uiSetWifi(false);
  uiSetStatus("配网模式");

  // 2) 关键顺序：先以纯 STA 模式扫描（此时没有 AP，射频空闲，扫描最可靠），
  //    扫完缓存在内存里，再开 AP。AP+客户端同时在时扫描会失败/踢连接。
  WiFi.disconnect(true);
  WiFi.mode(WIFI_STA);
  delay(120);
  g_optionsHtml = "";
  int scanned = doScanAndCache(true);

  // 3) 再开 AP + 起 HTTP 服务
  WiFi.mode(WIFI_AP_STA);
  startAp();
  ensureApAlive();

  server.on("/",       HTTP_GET,  handleRoot);
  server.on("/scan",   HTTP_GET,  handleScan);
  server.on("/save",   HTTP_POST, handleSave);
  server.on("/reset",  HTTP_POST, handleReset);
  server.on("/status", HTTP_GET,  handleStatus);
  // 各平台的联网探测端点（见 handleGenerate204 注释）
  server.on("/generate_204",             HTTP_GET, handleGenerate204);
  server.on("/gen_204",                  HTTP_GET, handleGenerate204);
  server.on("/hotspot-detect.html",      HTTP_GET, handleAppleDetect);
  server.on("/library/test/success.html", HTTP_GET, handleAppleDetect);
  server.on("/connecttest.txt",          HTTP_GET, handleWindowsDetect);
  server.on("/ncsi.txt",                 HTTP_GET, handleWindowsDetect);
  server.onNotFound(handleNotFound);
  server.begin();

  // 通配 DNS：连上热点的手机不管查什么域名都得到 192.168.4.1，
  // 这样探测请求会打到配网页，且用户随手输个网址也能到配网页。
  dnsServer.start(53, "*", WiFi.softAPIP());
  Serial.printf("[CFG] dns wildcard -> %s\n", WiFi.softAPIP().toString().c_str());

  g_mode        = WIFI_MODE_CONFIG;
  g_configSince = millis();
  g_cfgEnteredAt = millis();
  g_lastCfgLog   = 0;
  g_failCount   = 0;

  // 4) 热点已开，换成完整配网画面
  drawConfigScreen();

  Serial.printf("[WIFI] config mode ready: scanned=%d heap=%u\n", scanned,
                (unsigned)ESP.getFreeHeap());
}

// 退出配网模式。
// ⚠️ 这里必须重置 g_mode：wifi_setup.cpp 里所有“进配网”入口都有
//    `if (g_mode == WIFI_MODE_CONFIG) return;` 的短路保护，
//    如果退出时不改 g_mode，热点关掉后就永远开不回来了（已踩过这个坑）。
static void leaveConfigMode() {
  server.stop();
  dnsServer.stop();
  WiFi.softAPdisconnect(false);   // false = 只关 AP，不动整块射频
  WiFi.mode(WIFI_STA);
  g_mode = WIFI_MODE_STA_FAIL;
  Serial.println(F("[CFG] leave config mode; g_mode reset to STA_FAIL"));
}

void wfForgetAndConfig() {
  prefs.remove("ssid");
  prefs.remove("pass");
  g_ssid[0] = '\0';
  g_pass[0] = '\0';
  Serial.println(F("[WIFI] 凭据已清除"));
  wfEnterConfigMode();
}

void wfReconnect() {
  if (g_mode == WIFI_MODE_CONFIG) leaveConfigMode();
  if (g_ssid[0]) {
    g_backoff   = 5000;
    g_failCount = 0;
    startSta();
  } else {
    wfEnterConfigMode();
  }
}

// ============================ 主流程 ============================
void wfBegin() {
  buildApSsid();
  prefs.begin(NVS_NAMESPACE, false);

  // 注册 WiFi 事件：捕获精确的断开原因码（诊断连接失败的关键）
  WiFi.onEvent(onWifiEvent);

  // isKey 先判断，否则 Preferences 会在键不存在时打 E 级日志（难看但无害）
  String s = prefs.isKey("ssid") ? prefs.getString("ssid", "") : String();
  String p = prefs.isKey("pass") ? prefs.getString("pass", "") : String();
  // 上次连不上（或验证失败）的原因，显示在配网页上
  g_lastSaveError = prefs.isKey("last_err") ? prefs.getString("last_err", "") : String();
  if (g_lastSaveError.length()) {
    Serial.printf("[WIFI] 上次失败原因: %s\n", g_lastSaveError.c_str());
  }
  if (s.length()) {
    strncpy(g_ssid, s.c_str(), sizeof(g_ssid) - 1);
    strncpy(g_pass, p.c_str(), sizeof(g_pass) - 1);
    Serial.printf("[WIFI] 使用 NVS 里的凭据: \"%s\"\n", g_ssid);
  } else if (strlen(WIFI_SSID) > 0) {
    strncpy(g_ssid, WIFI_SSID, sizeof(g_ssid) - 1);
    strncpy(g_pass, WIFI_PASS, sizeof(g_pass) - 1);
    Serial.printf("[WIFI] 使用 secrets.h 里的凭据: \"%s\"\n", g_ssid);
  }

  if (!g_ssid[0]) {
    Serial.println(F("[WIFI] 没有可用凭据 -> 直接进配网模式"));
    wfEnterConfigMode();
    return;
  }
  startSta();
}

void wfPoll() {
  serialConfigTimeoutCheck();   // 不论什么模式都要做（'C' 在 STA 模式下也能用）

  // ---- 配网模式 ----
  if (g_mode == WIFI_MODE_CONFIG) {
    ensureApAlive();          // 先确保热点在线，再服务请求
    server.handleClient();
    dnsServer.processNextRequest();   // 通配 DNS 需要每轮驱动

    int clients = WiFi.softAPgetStationNum();

    // 周期状态日志：排查配网问题就看这一行
    if (millis() - g_lastCfgLog >= 5000) {
      g_lastCfgLog = millis();
      Serial.printf("[CFG] up=%lus mode=%d ap_ip=%s clients=%d ch=%d scan_n=%d opts=%u heap=%u\n",
                    (unsigned long)((millis() - g_cfgEnteredAt) / 1000), (int)WiFi.getMode(),
                    WiFi.softAPIP().toString().c_str(), clients, WiFi.channel(),
                    g_lastScanN, (unsigned)g_optionsHtml.length(),
                    (unsigned)ESP.getFreeHeap());
    }

    // 有客户端在用就一直续期（不能让用户输密码输到一半被超时）；
    // 真的超时就直接重启 —— 重启后没凭据会重新进配网，热点必定重新广播，
    // 比“退出配网”安全得多（后者曾因为 g_mode 未重置而永久失去热点）。
    if (clients > 0) g_configSince = millis();
    if (millis() - g_configSince > CONFIG_TIMEOUT_MS) {
      Serial.printf("[CFG] 配网超时（%lu 分钟无客户端），重启以重新广播热点\n",
                    (unsigned long)(CONFIG_TIMEOUT_MS / 60000));
      delay(100);
      ESP.restart();
    }
    return;
  }

  // ---- STA 模式 ----
  if (WiFi.status() == WL_CONNECTED) {
    if (g_mode != WIFI_MODE_STA_OK) {
      g_mode      = WIFI_MODE_STA_OK;
      g_backoff   = 5000;
      g_failCount = 0;
      Serial.printf("[WIFI] 已连接  IP=%s  RSSI=%d dBm  SSID=\"%s\"\n",
                    WiFi.localIP().toString().c_str(), WiFi.RSSI(), WiFi.SSID().c_str());
    }
    return;
  }

  if (g_mode == WIFI_MODE_STA_CONNECTING) {
    if (millis() - g_connectAt > STA_TIMEOUT_MS) {
      ++g_failCount;
      g_mode = WIFI_MODE_STA_FAIL;
      g_retryAt = millis() + g_backoff;
      wl_status_t st = WiFi.status();
      Serial.printf("[WIFI] 连接超时（第 %u 次），%lu 秒后重试 | status=%d(%s)\n",
                    g_failCount, (unsigned long)(g_backoff / 1000), (int)st,
                    staStatusName(st));
      g_backoff = min(g_backoff * 2, (uint32_t)60000);

      if (g_failCount >= MAX_FAIL_BEFORE_CONFIG) {
        Serial.println(F("[WIFI] 连续失败，自动进配网模式（不用按键）"));
        saveLastError(String("连接 \"") + g_ssid + "\" 失败：" + staStatusName(WiFi.status()));
        leaveConfigMode();       // 幂等：确保 AP/server 状态干净
        wfEnterConfigMode();
      }
    }
    return;
  }

  // STA_FAIL：到点重试
  if (millis() >= g_retryAt) startSta();
}

WifiMode wfMode()      { return g_mode; }
bool     wfConnected() { return WiFi.status() == WL_CONNECTED; }
const char *wfSsid()   { return g_ssid; }
const char *wfApSsid() { return g_apSsid; }
const char *wfApIpText() { return g_apIp; }
int8_t   wfRssi()      { return WiFi.status() == WL_CONNECTED ? (int8_t)WiFi.RSSI() : 0; }

// ============================ HTTP 自测（串口 't'）============================
// 为什么需要：PC 常常没有无线网卡、手机不在手边，没法验证“配网页到底能不能打开”。
// 这里让 ESP32 用 WiFiClient 请求自己的 AP IP，
// 并在等待期间调 server.handleClient()（WebServer 是同步的，不驱动就永远不会响应）。
static void httpGetTest(const char *path) {
  WiFiClient c;
  uint32_t t0 = millis();
  if (!c.connect(WiFi.softAPIP(), 80)) {
    Serial.printf("[TEST] %-8s connect FAIL (ap_ip=%s)\n", path,
                  WiFi.softAPIP().toString().c_str());
    return;
  }
  c.printf("GET %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n", path, g_apIp);

  String all;
  all.reserve(3000);
  uint32_t deadline = millis() + 6000;
  while (millis() < deadline) {
    server.handleClient();                  // 关键：自己驱动 WebServer
    while (c.available()) all += (char)c.read();
    if (!c.connected() && !c.available()) break;
    delay(2);
  }
  c.stop();

  int nl = all.indexOf("\r\n");
  String first = (nl > 0) ? all.substring(0, nl) : all.substring(0, 40);

  int optCount = 0;
  for (int i = 0; (i = all.indexOf(F("<option"), i)) >= 0; i += 7) ++optCount;

  Serial.printf("[TEST] %-8s %s | %u bytes | <option> x%d | %lums\n", path, first.c_str(),
                (unsigned)all.length(), optCount, (unsigned long)(millis() - t0));

  // 占位符残留检查：漏替换会让页面上出现 %XXX% 字样
  static const char *kPh[] = { "%OPTIONS%", "%APSSID%", "%CURRENT%", "%ERROR%", "%SSID%" };
  for (const char *p : kPh) {
    if (all.indexOf(p) >= 0) Serial.printf("[TEST] !! 未替换占位符 %s\n", p);
  }

  if (path[1] == '\0' && optCount == 0) {
    Serial.println(F("[TEST] !! 首页没有任何 WiFi 选项 —— 列表是空的"));
  }
}

// 通配 DNS 自测：自己发一个 DNS 查询到 192.168.4.1:53，看有没有回应。
// 这是 captive portal 的关键环节（探测请求得先解析到我们这里）。
// 同样需要自己驱动 dnsServer.processNextRequest()。
static void dnsTest() {
  WiFiUDP udp;
  if (!udp.begin(53421)) {
    Serial.println(F("[TEST] dns: udp.begin FAIL"));
    return;
  }

  // 最小合法 A 查询：单标签主机名 "a"
  const uint8_t q[] = { 0x12, 0x34, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
                        0x00, 0x00, 0x01, 'a',  0x00, 0x00, 0x01, 0x00, 0x01 };
  udp.beginPacket(WiFi.softAPIP(), 53);
  udp.write(q, sizeof(q));
  udp.endPacket();

  uint32_t t0 = millis();
  while (millis() - t0 < 2000) {
    dnsServer.processNextRequest();
    int sz = udp.parsePacket();
    if (sz > 0) {
      Serial.printf("[TEST] dns: reply %d bytes | wildcard DNS OK\n", sz);
      udp.stop();
      return;
    }
    delay(10);
  }
  udp.stop();
  Serial.println(F("[TEST] dns: NO reply (wildcard DNS not working)"));
}

// POST 自测：验证保存路径。用不存在的 SSID 应当被安全拒绝（不写 NVS）。
static void httpPostTest(const char *path, const String &body, const char *what) {
  WiFiClient c;
  uint32_t t0 = millis();
  if (!c.connect(WiFi.softAPIP(), 80)) {
    Serial.printf("[TEST] POST %s connect FAIL\n", path);
    return;
  }
  c.printf("POST %s HTTP/1.1\r\nHost: %s\r\nContent-Type: application/x-www-form-urlencoded\r\n"
           "Content-Length: %u\r\nConnection: close\r\n\r\n",
           path, g_apIp, (unsigned)body.length());
  c.print(body);

  String all;
  uint32_t deadline = millis() + 25000;   // 保存路径可能要等验证
  while (millis() < deadline) {
    server.handleClient();
    while (c.available()) all += (char)c.read();
    if (!c.connected() && !c.available()) break;
    delay(2);
  }
  c.stop();

  int nl = all.indexOf("\r\n");
  String first = (nl > 0) ? all.substring(0, nl) : String("(empty)");
  Serial.printf("[TEST] POST %-6s %s | %u bytes | %lums | %s\n", path, first.c_str(),
                (unsigned)all.length(), (unsigned long)(millis() - t0), what);
}

void wfSelfTest() {
  Serial.println(F("[TEST] ===== HTTP selftest ====="));
  if (!(WiFi.getMode() & WIFI_MODE_AP) || (uint32_t)WiFi.softAPIP() == 0) {
    Serial.println(F("[TEST] AP 不在线，跳过（先发 w 进配网模式）"));
    return;
  }
  Serial.printf("[TEST] ap_ip=%s clients=%d scan_n=%d pwd=%s\n",
                WiFi.softAPIP().toString().c_str(), WiFi.softAPgetStationNum(), g_lastScanN,
                AP_USE_PASSWORD ? "yes" : "open");
  httpGetTest("/");
  httpGetTest("/status");
  httpGetTest("/generate_204");    // Android 联网探测
  httpGetTest("/hotspot-detect.html");
  dnsTest();

  // 用不存在的 SSID 走一次 POST /save：应当被名字检查拦下，且不写 NVS。
  // 这样能不断网、不用手机就验证“保存失败不会污染凭据”。
  httpPostTest("/save", "ssid=__no_such_ap_selftest__&pass=xx", "expect REJECT");
  {
    Preferences r;
    r.begin(NVS_NAMESPACE, true);
    String cur = r.isKey("ssid") ? r.getString("ssid", "") : String();
    r.end();
    Serial.printf("[TEST] nvs ssid=\"%s\" -> %s\n", cur.c_str(),
                  cur.length() ? "!! POLLUTED" : "clean OK");
  }

  Serial.println(F("[TEST] ===== selftest done ====="));
  ensureApAlive();     // 自测后确认热点仍在
}

// ============================ 串口配网 ============================
// 为什么需要：配网要依赖手机搜到热点、浏览器打开页面，一旦手机侧有玄学问题
// （缓存、省电限制、随机 MAC…）用户就卡死了。串口配网只用 USB 线，
// 而且流程可以被脚本自动验证，是最可靠的一条路。
//
// 协议（纯文本，逐行）：
//   PC: C\n            -> 进入串口配网
//   DEV: SSID?         -> PC: <ssid>\n
//   DEV: PASS?         -> PC: <pass>\n
//   DEV: 验证结果 + 保存/重启
static uint8_t g_spState = 0;      // 0=idle 1=等 SSID 2=等密码 3=验证中
static char    g_spSsid[33] = { 0 };
static char    g_spPass[65] = { 0 };
static String  g_spBuf;
static uint32_t g_spLastInput = 0;
#define SP_TIMEOUT_MS 120000UL   // 2 分钟无输入自动退出

// 在 wfPoll 里定期调用：串口配网不能永久挂着。
// 踩过的坑：上次配网失败后设备停在“等待输入 SSID”状态，
// 下次脚本发的 'C' 被当成 SSID 的第一个字符，表象是“设备不响应命令”。
static void serialConfigTimeoutCheck() {
  if (g_spState == 0) return;
  if (millis() - g_spLastInput < SP_TIMEOUT_MS) return;
  g_spState = 0;
  g_spBuf = "";
  Serial.println(F("[PROV] timeout (2 min no input), exit serial provisioning"));
}

void wfSerialConfigStart() {
  g_spState = 1;
  g_spBuf = "";
  g_spLastInput = millis();
  Serial.println(F("[PROV] ===== serial provisioning ====="));
  Serial.println(F("[PROV] 输入 WiFi 名称 (SSID) 后回车（输 ! 退出）:"));
  Serial.flush();
}

bool wfSerialConfigActive() { return g_spState != 0; }

// 验证 + 保存 + 重启。串口配网和网页配网共用这段。
static void spVerifyAndSave(const String &ssid, const String &pass) {
  Serial.printf("[PROV] try ssid=\"%s\" pass_len=%u\n", ssid.c_str(), (unsigned)pass.length());
  Serial.flush();

  String why;
  if (verifyCreds(ssid, pass, why)) {
    if (saveCreds(ssid, pass)) {
      Serial.printf("[PROV] OK saved \"%s\"\n", ssid.c_str());
      Serial.flush();
      delay(2500);
      ESP.restart();
    }
    Serial.println(F("[PROV] FAIL nvs write rejected"));
  } else {
    Serial.printf("[PROV] FAIL %s\n", why.c_str());
  }
  Serial.flush();
}

void wfSerialConfigFeed(char c) {
  if (g_spState == 0) return;
  if (c == '\r') return;

  g_spLastInput = millis();

  if (c != '\n') {
    if (g_spBuf.length() < 70) g_spBuf += c;
    return;
  }

  String raw = g_spBuf;
  g_spBuf = "";

  // ---- 单行协议：C<ssid>\t<pass>\n ----
  // 为什么要它：逐步交互需要设备先打印提示、脚本再回答，
  // 但 ESP32-C3 的 USB CDC 无流控、会丢输出（实测提示行整个丢掉），
  // 脚本就会永久卡住。改成一次往返，就不会被丢输出拖死。
  int tab = raw.indexOf('\t');
  if (tab >= 0) {
    String ssid = raw.substring(0, tab);
    ssid.trim();
    String pass = raw.substring(tab + 1);
    pass.replace("\r", "");

    g_spState = 0;
    if (!ssid.length()) {
      Serial.println(F("[PROV] FAIL empty ssid"));
      return;
    }
    spVerifyAndSave(ssid, pass);
    return;
  }

  String line = raw;
  line.trim();

  // 整行就是一个 ! ：SSID/密码阶段都当作“退出”
  if ((g_spState == 1 || g_spState == 2) && line == "!") {
    g_spState = 0;
    Serial.println(F("[PROV] exited serial provisioning"));
    return;
  }

  if (g_spState == 1) {
    if (!line.length()) {
      Serial.println(F("[PROV] SSID 不能为空，重新输入（输 ! 退出）:"));
      return;
    }
    strncpy(g_spSsid, line.c_str(), sizeof(g_spSsid) - 1);
    g_spSsid[sizeof(g_spSsid) - 1] = '\0';
    g_spState = 2;
    Serial.printf("[PROV] SSID = \"%s\"\n[PROV] 输入密码后回车（开放网络直接回车）:\n", g_spSsid);
    Serial.flush();
    return;
  }

  if (g_spState == 2) {
    strncpy(g_spPass, line.c_str(), sizeof(g_spPass) - 1);
    g_spPass[sizeof(g_spPass) - 1] = '\0';
    g_spState = 0;
    Serial.printf("[PROV] 密码 %u 字符，开始验证（最多 20 秒）...\n", (unsigned)strlen(g_spPass));
    Serial.flush();
    spVerifyAndSave(String(g_spSsid), String(g_spPass));
    Serial.println(F("[PROV] 重新输入 SSID（输 ! 退出）:"));
    Serial.flush();
    g_spState = 1;
    g_spBuf = "";
  }
}

// 串口 'i'：把设备真实状态一次打全（排查时不用猜）
void wfPrintStatus() {
  bool sta = (WiFi.status() == WL_CONNECTED);
  Serial.println(F("[STATUS] ===== device status ====="));
  Serial.printf("[STATUS] fw_mode=%d (0=STA_OK 1=CONNECTING 2=STA_FAIL 3=CONFIG)\n", (int)g_mode);
  Serial.printf("[STATUS] wifi_mode=%d sta_status=%d saved_ssid=\"%s\"\n", (int)WiFi.getMode(),
                (int)WiFi.status(), g_ssid);
  Serial.printf("[STATUS] sta ip=%s rssi=%d\n",
                sta ? WiFi.localIP().toString().c_str() : "-", sta ? WiFi.RSSI() : 0);
  Serial.printf("[STATUS] ap ssid=\"%s\" pwd=%s ap_ip=%s clients=%d ch=%d\n", g_apSsid,
                AP_USE_PASSWORD ? AP_PASSWORD : "(open)",
                WiFi.softAPIP().toString().c_str(), WiFi.softAPgetStationNum(),
                WiFi.channel());
  Serial.printf("[STATUS] last_scan_n=%d scan_opts=%u heap=%u uptime=%lus\n", g_lastScanN,
                (unsigned)g_optionsHtml.length(), (unsigned)ESP.getFreeHeap(),
                (unsigned long)(millis() / 1000));
  // 滚动状态：连发两次 i 对比 slots，就能确认滚动与内容推进是否正常
  Serial.printf("[STATUS] scroll on=%d base=%u off=%d phase=%d invert=%d\n",
                uiScrollEnabled() ? 1 : 0, (unsigned)uiScrollBase(), (int)uiScrollOffset(),
                uiScrollPhaseActive() ? 1 : 0, uiScrollInvert() ? 1 : 0);
  Serial.printf("[STATUS] slots=%u,%u,%u,%u,%u,%u\n", (unsigned)uiSlotAt(0),
                (unsigned)uiSlotAt(1), (unsigned)uiSlotAt(2), (unsigned)uiSlotAt(3),
                (unsigned)uiSlotAt(4), (unsigned)uiSlotAt(5));
}