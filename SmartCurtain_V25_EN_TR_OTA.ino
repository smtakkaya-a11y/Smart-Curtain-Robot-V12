/*
  Smart Curtain Robot V25 (EN / TR Bilingual Web UI, % Slider, Battery ADC & Wi-Fi OTA)
  Hardware: ESP32-C3 SuperMini + DRV8833 + 2x MT3608 (6.0V Motor, 5.0V ESP32) + TP4056 + KCD1-101

  Verified Pinout:
    - GPIO4 -> DRV8833 BIN1 (Channel B)
    - GPIO5 -> DRV8833 BIN2 (Channel B)
    - GPIO6 -> DRV8833 STBY (EEP) + 5k (4.7k-10k) Pull-Down Resistor to GND (anti-twitch!)
    - GPIO3 -> 1:2 Battery Voltage Divider (+BATT --[100k]-- GPIO3 --[100k]-- GND)
    - DRV8833 VM -> MT3608 #1 (6.0V) | BO1/BO2 -> 6V 250 RPM Yellow TT Motor
    - ESP32 5V   -> MT3608 #2 (5.0V) + 470uF // 100nF (104) decoupling capacitors
    - Common Star GND at TP4056 OUT-.
*/
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <ESPmDNS.h>
#include <Update.h>

// === DEFAULT CREDENTIALS (Change before flashing if desired!) ===
constexpr char AP_SSID[]      = "SmartCurtain";
constexpr char AP_PASSWORD[]  = "12345678";   // Min 8 chars for WPA2 AP
constexpr char WEB_USER[]     = "admin";      // Web UI & OTA username
constexpr char WEB_PASSWORD[] = "12345678";   // Web UI & OTA password
constexpr char MDNS_NAME[]    = "curtain";    // http://curtain.local

constexpr uint8_t PIN_IN1 = 4, PIN_IN2 = 5, PIN_STBY = 6;
constexpr uint8_t PIN_BAT_ADC = 3; // 100k / 100k 1:2 gerilim bolucu (ADC1_CH3)

constexpr uint32_t PWM_HZ = 1000, DEFAULT_RAMP_UP_MS = 500, MIN_RAMP_UP_MS = 50, MAX_RAMP_UP_MS = 1500;
constexpr uint32_t DEFAULT_JOG_SEC = 10, MIN_JOG_SEC = 3, MAX_JOG_SEC = 60;
constexpr uint32_t CALIBRATION_LIMIT_MS = 90000, MIN_CALIBRATION_MS = 300;
constexpr uint8_t PWM_BITS = 8, DEFAULT_MOTOR_PWM = 255, MIN_MOTOR_PWM = 100;
constexpr uint32_t BAT_SAMPLE_INTERVAL_MS = 10000;
constexpr float DEFAULT_BAT_RATIO = 2.00f;
constexpr float BAT_LOW_VOLTS = 3.40f;

WebServer server(80);
DNSServer dns;
Preferences prefs;
String homeSsid, homePassword;
String motorStatus = "Hazır", lastMessage = "Kalibrasyon gerekli";

enum MoveMode : uint8_t { MOVE_IDLE, MOVE_JOG, MOVE_AUTO, MOVE_CALIBRATION };
MoveMode moveMode = MOVE_IDLE;
int8_t activeDirection = 0; // +1 ac, -1 kapat
uint32_t startedAt = 0, activeRunMs = 0;
uint32_t openTravelMs = 0, closeTravelMs = 0;
float curtainPosition = 0.0f; // 0.0 acik (%0), 1.0 kapali (%100)
float moveStartPosition = 0.0f;
float moveTargetPosition = 0.0f;
bool moveStartPositionKnown = false;
bool positionKnown = false;

uint32_t wifiRetryAt = 0, staConnectedAt = 0, staLostAt = 0;
bool apActive = true;
bool mdnsReady = false;

uint8_t motorPwm = DEFAULT_MOTOR_PWM;
uint32_t rampUpMs = DEFAULT_RAMP_UP_MS;
uint32_t jogLimitMs = DEFAULT_JOG_SEC * 1000UL;
bool invertMotor = false;
bool autoOffAp = false; // Varsayilan KAPALI (istege bagli pil tasarrufu)

float batRatio = DEFAULT_BAT_RATIO;
float batVolts = 0.0f;
int batPercent = 0;
uint32_t lastBatReadAt = 0;

bool otaAuthorized = false, otaWriteOK = false, otaSucceeded = false;
String otaErrorMessage = "OTA başlamadı";
const char* otaRequestHeaders[] = {"Origin", "Host"};

int liIonPercent(float v) {
  struct Pt { float v; int p; };
  static constexpr Pt lut[] = {
    {4.20f, 100}, {4.12f, 95}, {4.05f, 88}, {3.96f, 75},
    {3.85f, 60},  {3.76f, 45}, {3.68f, 30}, {3.58f, 15},
    {3.45f, 5},   {3.30f, 0}
  };
  if (v >= lut[0].v) return 100;
  constexpr size_t N = sizeof(lut) / sizeof(lut[0]);
  if (v <= lut[N - 1].v) return 0;
  for (size_t i = 0; i < N - 1; ++i) {
    if (v <= lut[i].v && v >= lut[i + 1].v) {
      float t = (v - lut[i + 1].v) / (lut[i].v - lut[i + 1].v);
      return (int)lroundf(lut[i + 1].p + t * (lut[i].p - lut[i + 1].p));
    }
  }
  return 0;
}

void updateBatteryReading() {
  uint32_t sumMv = 0;
  for (int i = 0; i < 16; ++i) {
    sumMv += analogReadMilliVolts(PIN_BAT_ADC);
    delayMicroseconds(250);
  }
  batVolts = (sumMv / 16000.0f) * batRatio;
  batPercent = (batVolts < 2.0f) ? 0 : liIonPercent(batVolts);
  lastBatReadAt = millis();
}

bool authorized() {
  if (server.client().localIP() == WiFi.softAPIP()) return true;
  if (server.authenticate(WEB_USER, WEB_PASSWORD)) return true;
  server.requestAuthentication(BASIC_AUTH, "Smart Curtain");
  return false;
}

String jsonEscape(const String& s) {
  String out;
  for (size_t i = 0; i < s.length(); ++i) {
    const char c = s[i];
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if ((uint8_t)c >= 32) out += c;
  }
  return out;
}

void savePosition() {
  prefs.begin("perde", false);
  prefs.putFloat("position", curtainPosition);
  prefs.putBool("pos_known", positionKnown);
  prefs.end();
}

void setEndpointPosition(int8_t dir) {
  curtainPosition = (dir > 0) ? 0.0f : 1.0f;
  positionKnown = true;
  savePosition();
}

void updateEstimatedPosition(uint32_t elapsedMs) {
  if (!moveStartPositionKnown || activeRunMs == 0) { positionKnown = false; return; }
  positionKnown = true;
  const float fraction = constrain((float)elapsedMs / (float)activeRunMs, 0.0f, 1.0f);
  curtainPosition = moveStartPosition + (moveTargetPosition - moveStartPosition) * fraction;
  curtainPosition = constrain(curtainPosition, 0.0f, 1.0f);
}

void motorStop(const String& requestedMessage, bool safetyTimeout = false) {
  const MoveMode stoppedMode = moveMode;
  const int8_t stoppedDirection = activeDirection;
  const uint32_t elapsed = (activeDirection != 0) ? millis() - startedAt : 0;
  ledcWrite(PIN_IN1, 0);
  ledcWrite(PIN_IN2, 0);
  digitalWrite(PIN_STBY, LOW);

  if (stoppedMode == MOVE_CALIBRATION) {
    if (safetyTimeout || elapsed < MIN_CALIBRATION_MS) {
      positionKnown = false;
      savePosition();
      lastMessage = safetyTimeout
        ? "Kalibrasyon güvenlik sınırında durdu; süre kaydedilmedi"
        : "Süre çok kısa; kalibrasyon kaydedilmedi";
    } else {
      if (stoppedDirection > 0) openTravelMs = elapsed;
      else closeTravelMs = elapsed;
      prefs.begin("perde", false);
      if (stoppedDirection > 0) prefs.putUInt("open_ms", openTravelMs);
      else prefs.putUInt("close_ms", closeTravelMs);
      prefs.end();
      setEndpointPosition(stoppedDirection);
      lastMessage = String(stoppedDirection > 0 ? "Açılış" : "Kapanış") +
                    " süresi kaydedildi: " + String(elapsed / 1000.0f, 1) + " sn";
    }
  } else if (stoppedMode == MOVE_AUTO) {
    if (safetyTimeout || elapsed >= activeRunMs) {
      curtainPosition = constrain(moveTargetPosition, 0.0f, 1.0f);
      positionKnown = true;
      savePosition();
    } else {
      updateEstimatedPosition(elapsed);
      savePosition();
    }
    lastMessage = safetyTimeout ? "Güvenlik süresi doldu; hareket kesildi" : requestedMessage;
  } else if (stoppedMode == MOVE_JOG) {
    positionKnown = false;
    lastMessage = requestedMessage;
  } else {
    lastMessage = requestedMessage;
  }

  activeDirection = 0;
  activeRunMs = 0;
  moveMode = MOVE_IDLE;
  motorStatus = "Hazır";
  lastBatReadAt = millis() - (BAT_SAMPLE_INTERVAL_MS - 1000);
}

void motorStart(int8_t dir, MoveMode mode, uint32_t durationMs, const String& msg, float targetPos = -1.0f) {
  activeDirection = dir;
  moveMode = mode;
  startedAt = millis();
  activeRunMs = durationMs;
  moveStartPosition = curtainPosition;
  moveStartPositionKnown = positionKnown;
  moveTargetPosition = (targetPos >= 0.0f) ? constrain(targetPos, 0.0f, 1.0f) : ((dir > 0) ? 0.0f : 1.0f);
  if (mode == MOVE_CALIBRATION) {
    curtainPosition = (dir > 0) ? 1.0f : 0.0f;
    moveStartPosition = curtainPosition;
    positionKnown = false;
  } else if (mode == MOVE_JOG || mode == MOVE_AUTO) {
    positionKnown = false;
  }
  savePosition();
  ledcWrite(PIN_IN1, 0);
  ledcWrite(PIN_IN2, 0);
  digitalWrite(PIN_STBY, HIGH);
  motorStatus = (dir > 0) ? "Perde açılıyor" : "Perde kapanıyor";
  lastMessage = msg;
}

void sendResult(bool ok, const String& msg, uint32_t runMs = 0) {
  lastMessage = msg;
  String json = String("{\"ok\":") + (ok ? "true" : "false") +
                ",\"message\":\"" + jsonEscape(msg) +
                "\",\"runMs\":" + String(runMs) + "}";
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json; charset=utf-8", json);
}

String calibrationSummary() {
  if (openTravelMs == 0 || closeTravelMs == 0) return "Kalibrasyon gerekli";
  return "Açılış " + String(openTravelMs / 1000.0f, 1) + " sn · Kapanış " +
         String(closeTravelMs / 1000.0f, 1) + " sn";
}

void statusRoute() {
  if (!authorized()) return;
  if (!activeDirection && millis() - lastBatReadAt > 2000) updateBatteryReading();
  const bool connected = WiFi.status() == WL_CONNECTED;
  const bool batLow = (batVolts >= 2.0f && batVolts <= BAT_LOW_VOLTS);
  const bool calibrated = (openTravelMs > 0 && closeTravelMs > 0);
  int livePosPct = (int)lroundf(curtainPosition * 100.0f);
  if (activeDirection && moveMode == MOVE_AUTO && activeRunMs > 0) {
    float frac = constrain((float)(millis() - startedAt) / (float)activeRunMs, 0.0f, 1.0f);
    livePosPct = (int)lroundf((moveStartPosition + (moveTargetPosition - moveStartPosition) * frac) * 100.0f);
  }
  String json = String("{\"status\":\"") + jsonEscape(motorStatus) +
    "\",\"message\":\"" + jsonEscape(lastMessage) + "\",\"wifi\":\"";
  json += connected ? WiFi.localIP().toString() + " (" + String(WiFi.RSSI()) + " dBm)"
                    : "SmartCurtain AP (192.168.4.1)";
  json += "\",\"ssid\":\"" + jsonEscape(homeSsid) +
          "\",\"calibration\":\"" + jsonEscape(calibrationSummary()) +
          "\",\"calibrated\":" + String(calibrated ? "true" : "false") +
          ",\"posKnown\":" + String((positionKnown || (activeDirection && moveMode == MOVE_AUTO)) ? "true" : "false") +
          ",\"posPct\":" + String(livePosPct) +
          ",\"moving\":" + String(activeDirection != 0 ? "true" : "false") +
          ",\"apActive\":" + String(((WiFi.getMode() & WIFI_MODE_AP) != 0) ? "true" : "false") +
          ",\"motorPwm\":" + String(motorPwm) +
          ",\"rampUpMs\":" + String(rampUpMs) +
          ",\"jogSec\":" + String(jogLimitMs / 1000UL) +
          ",\"invertMotor\":" + String(invertMotor ? "true" : "false") +
          ",\"autoOffAp\":" + String(autoOffAp ? "true" : "false") +
          ",\"batV\":" + String(batVolts, 2) +
          ",\"batPct\":" + String(batPercent) +
          ",\"batLow\":" + String(batLow ? "true" : "false") +
          ",\"batRatio\":" + String(batRatio, 3) +
          ",\"uptimeSec\":" + String(millis() / 1000UL) + "}";
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json; charset=utf-8", json);
}

const char PAGE[] PROGMEM = R"HTML(<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1"><title>Smart Curtain</title>
<style>
:root{--bg:#eef2f7;--card:#ffffff;--soft:#f4f7fb;--line:#e2e8f0;--tx:#0f172a;--mut:#64748b;--acc:#2563eb;--ok:#16a34a;--okbg:#e8f8ee;--warn:#d97706;--wbg:#fef3c7;--err:#dc2626;--ebg:#fee2e2;--sh:0 12px 32px rgba(15,23,42,.08)}
[data-theme=dark]{--bg:#0b1120;--card:#111a2e;--soft:#19253f;--line:#24324d;--tx:#f1f5f9;--mut:#94a3b8;--acc:#3b82f6;--ok:#22c55e;--okbg:#0f2e1f;--warn:#f59e0b;--wbg:#35250b;--err:#ef4444;--ebg:#3b151a;--sh:0 16px 36px rgba(0,0,0,.45)}
*{box-sizing:border-box;-webkit-tap-highlight-color:transparent}
body{margin:0;min-height:100vh;background:var(--bg);color:var(--tx);font:15px/1.45 system-ui,-apple-system,Segoe UI,Roboto,sans-serif;display:flex;justify-content:center;padding:14px}
.app{width:min(100%,440px);display:flex;flex-direction:column;gap:12px}
.card{background:var(--card);border:1px solid var(--line);border-radius:22px;padding:18px;box-shadow:var(--sh)}
.hdr{display:flex;justify-content:space-between;align-items:center;gap:8px}
.brand h1{font-size:20px;margin:0;letter-spacing:-.2px}
.brand small{color:var(--mut);font-size:12px}
.pills{display:flex;align-items:center;gap:6px}
.pill{display:inline-flex;align-items:center;gap:6px;padding:6px 10px;border-radius:999px;font-size:12px;font-weight:700;background:var(--okbg);color:var(--ok);border:1px solid transparent}
.pill.warn{background:var(--wbg);color:var(--warn)}
.pill.low{background:var(--ebg);color:var(--err)}
.iconbtn{height:34px;min-width:34px;padding:0 8px;border-radius:999px;border:1px solid var(--line);background:var(--soft);color:var(--tx);cursor:pointer;font:700 12px system-ui;display:grid;place-items:center}
.bar{width:22px;height:11px;border:2px solid currentColor;border-radius:3px;padding:1px;display:inline-flex}
.bar i{display:block;height:100%;background:currentColor;border-radius:1px;transition:width .3s}
.viz{margin-top:14px;background:var(--soft);border:1px solid var(--line);border-radius:16px;padding:12px}
.win{position:relative;height:86px;border-radius:10px;background:linear-gradient(180deg,#bae6fd,#e0f2fe);overflow:hidden;border:2px solid var(--line)}
[data-theme=dark] .win{background:linear-gradient(180deg,#1e3a5f,#0f172a)}
.rail{position:absolute;top:0;left:0;right:0;height:6px;background:var(--mut);opacity:.45;z-index:3}
.curtain{position:absolute;top:6px;left:0;bottom:0;width:0%;background:repeating-linear-gradient(90deg,#3b82f6 0 11px,#2563eb 11px 16px);transition:width .35s ease;box-shadow:3px 0 12px rgba(0,0,0,.22);z-index:2}
.vrow{display:flex;justify-content:space-between;align-items:baseline;margin-top:10px}
.st{font-size:18px;font-weight:800}
.pct{font-size:14px;font-weight:700;color:var(--acc)}
.msg{font-size:13px;color:var(--mut);min-height:19px;margin-top:2px}
.slider-wrap{margin-top:14px}
input[type=range]{width:100%;accent-color:var(--acc);height:6px;cursor:pointer}
.presets{display:grid;grid-template-columns:repeat(3,1fr);gap:8px;margin-top:8px}
.pre{height:36px;border-radius:10px;border:1px solid var(--line);background:var(--soft);color:var(--tx);font:700 13px system-ui;cursor:pointer}
.pre:active{transform:scale(.97)}
.mainbtns{display:grid;grid-template-columns:1fr .85fr 1fr;gap:10px;margin-top:14px}
.mbtn{min-height:60px;border:0;border-radius:16px;font:800 15px system-ui;cursor:pointer;display:flex;flex-direction:column;align-items:center;justify-content:center;gap:2px;transition:transform .1s,opacity .15s}
.mbtn:active{transform:scale(.97)}
.mbtn:disabled,.sbtn:disabled,.pre:disabled{opacity:.48;cursor:not-allowed}
.b-open{background:var(--okbg);color:var(--ok)}
.b-stop{background:var(--ebg);color:var(--err)}
.b-close{background:rgba(37,99,235,.13);color:var(--acc)}
.tabs{display:grid;grid-template-columns:repeat(4,1fr);gap:6px;background:var(--soft);padding:5px;border-radius:14px;border:1px solid var(--line)}
.tab{border:0;background:transparent;color:var(--mut);font:700 12px system-ui;padding:9px 4px;border-radius:10px;cursor:pointer}
.tab.on{background:var(--card);color:var(--tx);box-shadow:0 2px 8px rgba(0,0,0,.08)}
.pane{display:none;margin-top:12px}
.pane.on{display:block}
.sbtn{width:100%;min-height:44px;border-radius:12px;border:1px solid var(--line);background:var(--soft);color:var(--tx);font:700 14px system-ui;cursor:pointer;margin-top:8px;padding:10px 12px}
.sbtn.pri{background:var(--acc);color:#fff;border-color:transparent}
.sbtn.dng{background:var(--ebg);color:var(--err);border-color:transparent}
.fld{margin:10px 0}
.fld label{display:flex;justify-content:space-between;font-size:13px;font-weight:600;margin-bottom:4px}
.fld input[type=text],.fld input[type=password],.fld input[type=number]{width:100%;height:42px;border-radius:10px;border:1px solid var(--line);background:var(--soft);color:var(--tx);padding:0 12px;font:inherit}
.sw{display:flex;justify-content:space-between;align-items:center;padding:10px 12px;border-radius:12px;background:var(--soft);border:1px solid var(--line);margin:8px 0;font-size:13px;font-weight:600;gap:10px}
.sw input{width:20px;height:20px;accent-color:var(--acc);flex-shrink:0}
.grid2{display:grid;grid-template-columns:1fr 1fr;gap:8px}
.meta{font-size:12px;color:var(--mut);display:flex;justify-content:space-between;flex-wrap:wrap;gap:6px;margin-top:10px;padding-top:10px;border-top:1px solid var(--line)}
.hint{font-size:12px;color:var(--mut);margin:4px 0 8px}
a.link{display:block;text-align:center;text-decoration:none}
</style></head><body><div class="app">
<section class="card">
  <div class="hdr">
    <div class="brand"><h1 data-i="title">Smart Curtain</h1><small id="calTxt">Loading…</small></div>
    <div class="pills">
      <div class="pill" id="batBadge"><span class="bar"><i id="batFill" style="width:0%"></i></span><span id="batTxt">--V</span></div>
      <button class="iconbtn" id="langBtn" onclick="toggleLang()" title="EN / TR">TR</button>
      <button class="iconbtn" id="themeBtn" onclick="toggleTheme()" title="Theme">🌙</button>
    </div>
  </div>
  <div class="viz">
    <div class="win"><div class="rail"></div><div class="curtain" id="curtainViz"></div></div>
    <div class="vrow"><span class="st" id="status">Ready</span><span class="pct" id="posTxt">Position unknown</span></div>
    <div class="msg" id="message">Connecting…</div>
  </div>
  <div class="slider-wrap">
    <input id="posRange" type="range" min="0" max="100" value="0" oninput="previewPos(this.value)" onchange="gotoPos(this.value)">
    <div class="presets">
      <button class="pre" id="p0" data-i="p0" onclick="gotoPos(0)">Open 0%</button>
      <button class="pre" id="p50" data-i="p50" onclick="gotoPos(50)">Half 50%</button>
      <button class="pre" id="p100" data-i="p100" onclick="gotoPos(100)">Closed 100%</button>
    </div>
  </div>
  <div class="mainbtns">
    <button id="rightBtn" class="mbtn b-open" onclick="cmd('/right')"><span>↑</span><span data-i="open">OPEN</span></button>
    <button id="stopBtn" class="mbtn b-stop" onclick="cmd('/stop')"><span>■</span><span data-i="stop">STOP</span></button>
    <button id="leftBtn" class="mbtn b-close" onclick="cmd('/left')"><span>↓</span><span data-i="close">CLOSE</span></button>
  </div>
</section>

<section class="card">
  <div class="tabs">
    <button class="tab on" data-i="tCal" onclick="openTab(0,this)">Calibrate</button>
    <button class="tab" data-i="tMot" onclick="openTab(1,this)">Motor</button>
    <button class="tab" data-i="tPwr" onclick="openTab(2,this)">Power</button>
    <button class="tab" data-i="tWifi" onclick="openTab(3,this)">Wi-Fi</button>
  </div>

  <div class="pane on" id="pane0">
    <p class="hint" data-i="calHint">1) Move curtain to full open. 2) Tap Measure Close and press STOP at closed end. 3) Tap Measure Open and press STOP at open end.</p>
    <div class="grid2">
      <button id="calCloseBtn" class="sbtn" data-i="calClose" onclick="cmd('/calibrate/close')">Measure Close</button>
      <button id="calOpenBtn" class="sbtn" data-i="calOpen" onclick="cmd('/calibrate/open')">Measure Open</button>
    </div>
    <div class="grid2">
      <button class="sbtn" data-i="setOpen" onclick="cmd('/set/open')">Set Full Open</button>
      <button class="sbtn" data-i="setClosed" onclick="cmd('/set/closed')">Set Full Closed</button>
    </div>
    <button class="sbtn" data-i="manualMode" onclick="cmd('/set/unknown')">Manual Jog Mode (Reset Pos)</button>
  </div>

  <div class="pane" id="pane1">
    <div class="fld"><label><span data-i="lblPwm">Motor Power (PWM)</span> <span id="pwmVal">255</span></label><input id="motorPwm" type="range" min="100" max="255" value="255" oninput="$('pwmVal').textContent=this.value"></div>
    <div class="fld"><label><span data-i="lblRamp">Soft Start Ramp</span> <span id="rampVal">500 ms</span></label><input id="rampMs" type="range" min="50" max="1500" step="50" value="500" oninput="$('rampVal').textContent=this.value+' ms'"></div>
    <div class="fld"><label><span data-i="lblJog">Manual Safety Timeout</span> <span id="jogVal">10 s</span></label><input id="jogSec" type="range" min="3" max="60" value="10" oninput="$('jogVal').textContent=this.value+(lang==='tr'?' sn':' s')"></div>
    <label class="sw"><span data-i="lblInv">Invert motor direction (Left/Right mount)</span><input id="invertMotor" type="checkbox"></label>
    <button id="motorSettingsBtn" class="sbtn pri" data-i="saveMot" onclick="saveSettings()">Save Motor Settings</button>
    <div class="msg" id="setMsg1"></div>
  </div>

  <div class="pane" id="pane2">
    <p class="hint" data-i="pwrHint">18650 voltage updates while motor is idle. Fine-tune the divider ratio with a multimeter if needed.</p>
    <label class="sw"><span data-i="lblAp">Turn off AP when home Wi-Fi connects (power save)</span><input id="autoOffAp" type="checkbox"></label>
    <div class="fld"><label data-i="lblRatio">Battery Divider Ratio (100k/100k = 2.00)</label><input id="batRatio" type="number" step="0.01" min="1.50" max="2.50" value="2.00"></div>
    <button id="pwrSettingsBtn" class="sbtn pri" data-i="savePwr" onclick="saveSettings()">Save Power Settings</button>
    <div class="msg" id="setMsg2"></div>
  </div>

  <div class="pane" id="pane3">
    <div class="fld"><label data-i="lblSsid">Home Wi-Fi Name (2.4 GHz)</label><input id="homeSsid" type="text" maxlength="32" autocomplete="off" placeholder="Wi-Fi SSID"></div>
    <div class="fld"><label data-i="lblPass">Wi-Fi Password</label><input id="homePass" type="password" maxlength="64" autocomplete="new-password" placeholder="Min 8 characters"></div>
    <button id="wifiBtn" class="sbtn pri" data-i="saveWifi" onclick="saveWifi()">Save Home Wi-Fi</button>
    <div class="msg" id="wifiMsg"></div>
    <div class="grid2" style="margin-top:8px">
      <a class="sbtn link" data-i="otaBtn" href="/firmware">OTA Update</a>
      <button class="sbtn dng" data-i="rstBtn" onclick="restartDev()">Restart</button>
    </div>
  </div>

  <div class="meta"><span id="wifiTxt">Net: --</span><span id="upTxt">Uptime: --</span></div>
</section>
</div>
<script>
const $=id=>document.getElementById(id);
const I18N={
  en:{title:'Smart Curtain',p0:'Open 0%',p50:'Half 50%',p100:'Closed 100%',open:'OPEN',stop:'STOP',close:'CLOSE',
      tCal:'Calibrate',tMot:'Motor',tPwr:'Power',tWifi:'Wi-Fi',
      calHint:'1) Move curtain to full open. 2) Tap Measure Close and press STOP at closed end. 3) Tap Measure Open and press STOP at open end.',
      calClose:'Measure Close',calOpen:'Measure Open',setOpen:'Set Full Open',setClosed:'Set Full Closed',manualMode:'Manual Jog Mode (Reset Pos)',
      lblPwm:'Motor Power (PWM)',lblRamp:'Soft Start Ramp',lblJog:'Manual Safety Timeout',lblInv:'Invert motor direction (Left/Right mount)',saveMot:'Save Motor Settings',
      pwrHint:'18650 voltage updates while motor is idle. Fine-tune the divider ratio with a multimeter if needed.',
      lblAp:'Turn off AP when home Wi-Fi connects (power save)',lblRatio:'Battery Divider Ratio (100k/100k = 2.00)',savePwr:'Save Power Settings',
      lblSsid:'Home Wi-Fi Name (2.4 GHz)',lblPass:'Wi-Fi Password',saveWifi:'Save Home Wi-Fi',otaBtn:'OTA Update',rstBtn:'Restart',
      ready:'Ready',opening:'Opening',closing:'Closing',moving:'Moving',stopped:'Stopped',noBat:'No battery',
      posUnk:'Position unknown',closed:'closed',target:'Target: ',apOn:' · AP On',apOff:' · AP Off',up:'Uptime: ',
      saving:'Saving…',saveErr:'Failed to save.',sending:'Sending…',cmdErr:'No response.',needCal:'Calibrate first',
      confirmRst:'Restart device?',restarting:'Restarting…',calReq:'Calibration needed'},
  tr:{title:'Perde Kontrol',p0:'Açık %0',p50:'Yarım %50',p100:'Kapalı %100',open:'AÇ',stop:'DUR',close:'KAPAT',
      tCal:'Kalibrasyon',tMot:'Motor',tPwr:'Pil & Güç',tWifi:'Wi-Fi',
      calHint:"1) Perdeyi tam açık uca getirin. 2) Kapanışı ölçüp kapalı uçta DUR'a basın. 3) Açılışı ölçüp açık uçta DUR'a basın.",
      calClose:'Kapanışı Ölç',calOpen:'Açılışı Ölç',setOpen:'Şu An Tam Açık',setClosed:'Şu An Tam Kapalı',manualMode:'Elle Hareket Modu (Konumu Sıfırla)',
      lblPwm:'Motor Gücü (PWM)',lblRamp:'Yumuşak Kalkış',lblJog:'Elle Hareket Güvenlik Süresi',lblInv:'Motor yönünü ters çevir (sağ/sol montaj)',saveMot:'Motor Ayarlarını Kaydet',
      pwrHint:'18650 pil ölçümü yalnızca motor dururken güncellenir. Multimetreyle birebir eşitlemek için çarpanı ayarlayabilirsiniz.',
      lblAp:'Ev ağına bağlanınca AP’yi kapat (pil tasarrufu)',lblRatio:'Pil Bölücü Çarpanı (100k/100k = 2.00)',savePwr:'Pil & Güç Ayarlarını Kaydet',
      lblSsid:'Ev Wi-Fi Adı (2.4 GHz)',lblPass:'Wi-Fi Parolası',saveWifi:'Ev Ağını Kaydet',otaBtn:'OTA Güncelle',rstBtn:'Yeniden Başlat',
      ready:'Hazır',opening:'Perde açılıyor',closing:'Perde kapanıyor',moving:'Perde hareket ediyor',stopped:'Durduruldu',noBat:'Pil yok',
      posUnk:'Konum belirsiz',closed:'kapalı',target:'Hedef: %',apOn:' · AP Açık',apOff:' · AP Kapalı',up:'Çalışma: ',
      saving:'Kaydediliyor…',saveErr:'Ayarlar kaydedilemedi.',sending:'Komut gönderiliyor…',cmdErr:'Komut yanıtı alınamadı.',needCal:'Önce kalibrasyon yapın',
      confirmRst:'Cihaz yeniden başlatılsın mı?',restarting:'Yeniden başlatılıyor…',calReq:'Kalibrasyon gerekli'}
};
let lang='en',busy=false,refreshTimer=0,isCal=false,isKnown=false,lastData=null;
function trStatus(s){if(lang==='tr')return s;const m={'Hazır':'Ready','Perde açılıyor':'Opening','Perde kapanıyor':'Closing','Kalibrasyon gerekli':'Calibration needed','Motor durduruldu':'Motor stopped','Perde hedef konuma ulaştı':'Target reached','Ayarlar kaydedildi':'Settings saved','Konum: tam açık (%0)':'Position: full open (0%)','Konum: tam kapalı (%100)':'Position: full closed (100%)','Elle hareket modu aktif':'Manual jog mode active','Perde konumu senkronize':'Position synced'};if(m[s])return m[s];return s.replace('Açılış','Open').replace('Kapanış','Close').replace(' sn','s')}
function applyLang(l){lang=(l==='tr')?'tr':'en';document.documentElement.lang=lang;const L=I18N[lang];document.title=L.title;$('langBtn').textContent=lang==='tr'?'EN':'TR';document.querySelectorAll('[data-i]').forEach(e=>{const k=e.getAttribute('data-i');if(L[k])e.textContent=L[k]});try{localStorage.setItem('plang',lang)}catch(e){}if(lastData)renderData(lastData)}
function toggleLang(){applyLang(lang==='tr'?'en':'tr')}
function applyTheme(t){document.documentElement.setAttribute('data-theme',t);$('themeBtn').textContent=t==='dark'?'☀️':'🌙';try{localStorage.setItem('ptheme',t)}catch(e){}}
function toggleTheme(){applyTheme(document.documentElement.getAttribute('data-theme')==='dark'?'light':'dark')}
try{applyTheme(localStorage.getItem('ptheme')||(matchMedia('(prefers-color-scheme:dark)').matches?'dark':'light'))}catch(e){}
try{applyLang(localStorage.getItem('plang')||((navigator.language||'').toLowerCase().startsWith('tr')?'tr':'en'))}catch(e){applyLang('en')}
function openTab(i,el){document.querySelectorAll('.tab').forEach(b=>b.classList.remove('on'));document.querySelectorAll('.pane').forEach(p=>p.classList.remove('on'));el.classList.add('on');$('pane'+i).classList.add('on')}
function lockButtons(v){['rightBtn','leftBtn','calCloseBtn','calOpenBtn','motorSettingsBtn','pwrSettingsBtn','p0','p50','p100'].forEach(id=>{const e=$(id);if(e)e.disabled=v})}
function previewPos(v){const L=I18N[lang];$('curtainViz').style.width=v+'%';$('posTxt').textContent=lang==='tr'?(L.target+v+' '+L.closed):(L.target+v+'% '+L.closed)}
function renderBat(d){const L=I18N[lang],b=$('batBadge'),t=$('batTxt'),f=$('batFill');if(!d||d.batV<2){t.textContent=L.noBat;f.style.width='0%';b.className='pill warn';return}t.textContent=d.batV.toFixed(2)+'V · '+(lang==='tr'?'%'+d.batPct:d.batPct+'%')+(d.batLow?' !':'');f.style.width=Math.max(4,d.batPct)+'%';b.className='pill'+(d.batLow?' low':(d.batPct<=25?' warn':''))}
function fmtUp(s){const h=Math.floor(s/3600),m=Math.floor((s%3600)/60);return lang==='tr'?(h>0?(h+'s '+m+'dk'):(m+'dk '+(s%60)+'sn')):(h>0?(h+'h '+m+'m'):(m+'m '+(s%60)+'s'))}
function renderData(d){lastData=d;const L=I18N[lang];isCal=!!d.calibrated;isKnown=!!d.posKnown;$('status').textContent=trStatus(d.status);$('message').textContent=trStatus(d.message);$('wifiTxt').textContent=d.wifi+(d.apActive?L.apOn:L.apOff);$('upTxt').textContent=L.up+fmtUp(d.uptimeSec||0);$('calTxt').textContent=trStatus(d.calibration);renderBat(d);$('curtainViz').style.width=(d.posKnown?d.posPct:0)+'%';$('posTxt').textContent=d.posKnown?(lang==='tr'?('%'+d.posPct+' '+L.closed):(d.posPct+'% '+L.closed)):L.posUnk;if(document.activeElement!==$('posRange')){$('posRange').value=d.posKnown?d.posPct:0;$('posRange').disabled=!(d.calibrated&&d.posKnown)}['p0','p50','p100'].forEach(id=>$(id).disabled=!(d.calibrated&&d.posKnown));if(!$('homeSsid').value)$('homeSsid').value=d.ssid||'';if(document.activeElement!==$('motorPwm')){$('motorPwm').value=d.motorPwm;$('pwmVal').textContent=d.motorPwm}if(document.activeElement!==$('rampMs')){$('rampMs').value=d.rampUpMs;$('rampVal').textContent=d.rampUpMs+' ms'}if(document.activeElement!==$('jogSec')){$('jogSec').value=d.jogSec;$('jogVal').textContent=d.jogSec+(lang==='tr'?' sn':' s')}if(document.activeElement!==$('batRatio'))$('batRatio').value=Number(d.batRatio).toFixed(2);$('invertMotor').checked=!!d.invertMotor;$('autoOffAp').checked=!!d.autoOffAp}
async function refreshStatus(){try{let d=await(await fetch('/status',{cache:'no-store'})).json();renderData(d)}catch(e){}}
async function saveSettings(){const L=I18N[lang],body=new URLSearchParams({pwm:$('motorPwm').value,ramp:$('rampMs').value,jogSec:$('jogSec').value,invert:$('invertMotor').checked?'1':'0',autoOffAp:$('autoOffAp').checked?'1':'0',batRatio:$('batRatio').value});$('setMsg1').textContent=$('setMsg2').textContent=L.saving;try{let r=await fetch('/motor-settings',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body});let d=await r.json();$('setMsg1').textContent=$('setMsg2').textContent=trStatus(d.message);refreshStatus()}catch(e){$('setMsg1').textContent=$('setMsg2').textContent=L.saveErr}}
async function saveWifi(){const L=I18N[lang],body=new URLSearchParams({ssid:$('homeSsid').value,password:$('homePass').value});$('wifiMsg').textContent=L.saving;try{let r=await fetch('/wifi',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body});let d=await r.json();$('wifiMsg').textContent=trStatus(d.message);if(d.ok)setTimeout(refreshStatus,12000)}catch(e){$('wifiMsg').textContent=L.cmdErr}}
async function gotoPos(p){if(!isCal||!isKnown){$('message').textContent=I18N[lang].needCal;return}cmd('/goto?pos='+encodeURIComponent(p))}
async function restartDev(){const L=I18N[lang];if(!confirm(L.confirmRst))return;try{await fetch('/restart',{method:'POST'});$('message').textContent=L.restarting;setTimeout(refreshStatus,6000)}catch(e){}}
async function cmd(path){const L=I18N[lang];if(busy&&path!=='/stop')return;busy=true;lockButtons(true);$('message').textContent=L.sending;const ctl=new AbortController(),timer=setTimeout(()=>ctl.abort(),4000);try{let r=await fetch(path,{method:'POST',signal:ctl.signal});let d=await r.json();$('message').textContent=trStatus(d.message);if(d.ok){if(path==='/right')$('status').textContent=L.opening;else if(path==='/left'||path.startsWith('/calibrate/')||path.startsWith('/goto'))$('status').textContent=L.moving;else if(path==='/stop')$('status').textContent=L.stopped}clearTimeout(refreshTimer);if(path==='/stop'||d.runMs>0)refreshTimer=setTimeout(refreshStatus,(d.runMs||0)+1100);else refreshStatus()}catch(e){$('message').textContent=L.cmdErr}finally{clearTimeout(timer);busy=false;lockButtons(false)}}
refreshStatus();setInterval(()=>{if(!busy)refreshStatus()},8000);
</script></body></html>)HTML";

const char OTA_PAGE[] PROGMEM = R"OTA(<!doctype html><html lang="tr"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Perde Kontrol - OTA</title><style>body{font:16px system-ui;max-width:520px;margin:30px auto;padding:16px;background:#eef2f7;color:#0f172a}main{background:#fff;border:1px solid #e2e8f0;border-radius:18px;padding:22px}button,input{font:inherit;padding:10px;margin:8px 0;width:100%;box-sizing:border-box}button{background:#2563eb;color:#fff;border:0;border-radius:10px;font-weight:700;cursor:pointer}progress{width:100%;height:20px}small{color:#64748b}</style></head><body><main><h1>Yazılım Güncelleme (OTA)</h1><p>Arduino IDE’den dışa aktardığınız <b>.ino.bin</b> dosyasını seçin. Yükleme sırasında gücü kesmeyin.</p><form id="f"><input id="file" type="file" accept=".bin,application/octet-stream" required><button id="go">Yazılımı Yükle</button></form><progress id="p" max="100" value="0"></progress><p id="m">Dosya bekleniyor</p><small>Yükleme bitince cihaz otomatik yeniden başlayacak.</small><p><a href="/">← Kontrol arayüzüne dön</a></p></main><script>const f=document.getElementById('f'),m=document.getElementById('m'),p=document.getElementById('p'),go=document.getElementById('go');f.onsubmit=e=>{e.preventDefault();const file=document.getElementById('file').files[0];if(!file)return;if(!file.name.toLowerCase().endsWith('.bin')){m.textContent='Yalnızca .bin dosyası seçin';return}go.disabled=true;m.textContent='Yükleniyor…';const data=new FormData();data.append('firmware',file);const x=new XMLHttpRequest();x.open('POST','/update');x.upload.onprogress=e=>{if(e.lengthComputable)p.value=Math.round(e.loaded*100/e.total)};x.onload=()=>{m.textContent=x.responseText||'Yanıt alınamadı';if(x.status!==200)go.disabled=false};x.onerror=()=>{m.textContent='Bağlantı kesildi; cihaz yeniden başlamış olabilir.';go.disabled=false};x.send(data)};</script></body></html>)OTA";

void startTargetMove(float targetPos) {
  targetPos = constrain(targetPos, 0.0f, 1.0f);
  if (!(openTravelMs > 0 && closeTravelMs > 0 && positionKnown)) {
    sendResult(false, "Önce kalibrasyon ve konum ayarı yapın");
    return;
  }
  const float delta = targetPos - curtainPosition;
  if (fabsf(delta) < 0.02f) {
    sendResult(true, "Perde zaten hedef konumda");
    return;
  }
  const int8_t dir = (delta < 0.0f) ? 1 : -1;
  const uint32_t duration = (dir > 0)
    ? (uint32_t)(openTravelMs * (-delta))
    : (uint32_t)(closeTravelMs * delta);
  if (duration < 100) {
    sendResult(true, "Perde zaten hedef konumda");
    return;
  }
  const int pct = (int)lroundf(targetPos * 100.0f);
  const String msg = (pct == 0) ? "Perde açılıyor" : ((pct == 100) ? "Perde kapanıyor" : ("Hedef: %" + String(pct) + " kapalı"));
  motorStart(dir, MOVE_AUTO, duration, msg, targetPos);
  sendResult(true, msg, duration);
}

void startNormalMove(int8_t dir) {
  if (openTravelMs > 0 && closeTravelMs > 0 && positionKnown) {
    startTargetMove((dir > 0) ? 0.0f : 1.0f);
  } else {
    motorStart(dir, MOVE_JOG, jogLimitMs,
               "Elle hareket (" + String(jogLimitMs / 1000UL) + " sn güvenlik)");
    sendResult(true, lastMessage, jogLimitMs);
  }
}

bool requireFirmwareAuth() {
  if (server.authenticate(WEB_USER, WEB_PASSWORD)) return true;
  server.requestAuthentication(BASIC_AUTH, "Perde Firmware");
  return false;
}

void routes() {
  auto home = []() {
    if (!authorized()) return;
    server.sendHeader("Cache-Control", "no-store");
    server.send_P(200, "text/html; charset=utf-8", PAGE);
  };
  server.on("/", HTTP_GET, home);
  server.on("/generate_204", HTTP_GET, home);
  server.on("/hotspot-detect.html", HTTP_GET, home);
  server.on("/status", HTTP_GET, statusRoute);

  server.on("/goto", HTTP_POST, []() {
    if (!authorized()) return;
    if (activeDirection) { sendResult(false, "Önce motoru durdurun"); return; }
    const int p = constrain(server.arg("pos").toInt(), 0, 100);
    startTargetMove(p / 100.0f);
  });

  server.on("/restart", HTTP_POST, []() {
    if (!authorized()) return;
    motorStop("Yeniden başlatılıyor");
    sendResult(true, "Cihaz yeniden başlatılıyor");
    delay(400);
    ESP.restart();
  });

  server.on("/motor-settings", HTTP_POST, []() {
    if (!authorized()) return;
    if (activeDirection) { sendResult(false, "Motor dururken ayar değiştirin"); return; }
    const int pwm = server.arg("pwm").toInt();
    const long ramp = server.arg("ramp").toInt();
    const long jsec = server.hasArg("jogSec") ? server.arg("jogSec").toInt() : (long)(jogLimitMs / 1000UL);
    const bool inv = (server.arg("invert") == "1");
    const bool offAp = (server.arg("autoOffAp") == "1");
    const float ratio = server.hasArg("batRatio") ? server.arg("batRatio").toFloat() : batRatio;
    if (pwm < MIN_MOTOR_PWM || pwm > 255 || ramp < MIN_RAMP_UP_MS || ramp > MAX_RAMP_UP_MS ||
        jsec < (long)MIN_JOG_SEC || jsec > (long)MAX_JOG_SEC || ratio < 1.50f || ratio > 2.50f) {
      sendResult(false, "Değer aralığı geçersiz"); return;
    }
    motorPwm = (uint8_t)pwm;
    rampUpMs = (uint32_t)ramp;
    jogLimitMs = (uint32_t)jsec * 1000UL;
    invertMotor = inv;
    autoOffAp = offAp;
    batRatio = ratio;
    prefs.begin("perde", false);
    prefs.putUInt("motor_pwm", motorPwm);
    prefs.putUInt("ramp_ms", rampUpMs);
    prefs.putUInt("jog_sec", (uint32_t)jsec);
    prefs.putBool("inv_motor", invertMotor);
    prefs.putBool("auto_off_ap", autoOffAp);
    prefs.putFloat("bat_ratio", batRatio);
    prefs.end();
    if (!autoOffAp && !apActive) {
      WiFi.mode(WIFI_AP_STA);
      WiFi.softAP(AP_SSID, AP_PASSWORD, 6, false, 4);
      dns.start(53, "*", WiFi.softAPIP());
      apActive = true;
    }
    updateBatteryReading();
    sendResult(true, "Ayarlar kaydedildi");
  });

  server.on("/firmware", HTTP_GET, []() {
    if (!requireFirmwareAuth()) return;
    server.sendHeader("Cache-Control", "no-store");
    server.send_P(200, "text/html; charset=utf-8", OTA_PAGE);
  });

  server.on("/update", HTTP_POST,
    []() {
      if (!requireFirmwareAuth()) return;
      server.sendHeader("Connection", "close");
      server.sendHeader("Cache-Control", "no-store");
      if (otaAuthorized && otaWriteOK && otaSucceeded && !Update.hasError()) {
        server.send(200, "text/plain; charset=utf-8", "Yükleme tamamlandı. Cihaz yeniden başlatılıyor.");
        delay(800);
        ESP.restart();
      } else {
        const String error = otaErrorMessage.isEmpty() ? "Güncelleme başarısız; mevcut yazılım korunuyor." : otaErrorMessage;
        server.send(500, "text/plain; charset=utf-8", error);
      }
    },
    []() {
      HTTPUpload& upload = server.upload();
      if (upload.status == UPLOAD_FILE_START) {
        otaAuthorized = server.authenticate(WEB_USER, WEB_PASSWORD);
        otaWriteOK = false;
        otaSucceeded = false;
        otaErrorMessage = "Güncelleme başlatılamadı";
        if (!otaAuthorized) { otaErrorMessage = "Web parolası doğrulanamadı"; return; }
        const String origin = server.header("Origin");
        const String host = server.header("Host");
        if (origin.isEmpty() || host.isEmpty() || origin != String("http://") + host) {
          otaErrorMessage = "İstek kaynağı doğrulanamadı"; return;
        }
        String filename = upload.filename;
        filename.toLowerCase();
        if (!filename.endsWith(".bin")) { otaErrorMessage = "Yalnızca .bin dosyası yüklenebilir"; return; }
        if (activeDirection) { otaErrorMessage = "Önce motoru durdurun"; return; }
        if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
          Update.printError(Serial);
          otaErrorMessage = "OTA bölümü yok veya alan yetersiz"; return;
        }
        otaWriteOK = true;
        otaErrorMessage = "Yazılım yükleniyor";
      } else if (upload.status == UPLOAD_FILE_WRITE) {
        if (otaAuthorized && otaWriteOK && Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
          Update.printError(Serial);
          Update.abort();
          otaWriteOK = false;
          otaErrorMessage = "Flash yazma hatası";
        }
      } else if (upload.status == UPLOAD_FILE_END) {
        if (otaAuthorized && otaWriteOK) {
          if (Update.end(true)) { otaSucceeded = true; otaErrorMessage = "Yükleme tamamlandı"; }
          else { Update.printError(Serial); otaErrorMessage = "Firmware doğrulanamadı"; }
        }
      } else if (upload.status == UPLOAD_FILE_ABORTED) {
        if (otaWriteOK) Update.abort();
        otaWriteOK = false;
        otaErrorMessage = "Yükleme iptal edildi";
      }
    });

  server.on("/right", HTTP_POST, []() {
    if (!authorized()) return;
    if (activeDirection) { sendResult(false, "Önce motoru durdurun"); return; }
    startNormalMove(1);
  });
  server.on("/left", HTTP_POST, []() {
    if (!authorized()) return;
    if (activeDirection) { sendResult(false, "Önce motoru durdurun"); return; }
    startNormalMove(-1);
  });
  server.on("/calibrate/close", HTTP_POST, []() {
    if (!authorized()) return;
    if (activeDirection) { sendResult(false, "Önce motoru durdurun"); return; }
    motorStart(-1, MOVE_CALIBRATION, CALIBRATION_LIMIT_MS,
               "Kapanış ölçülüyor; kapalı uçta DUR'a basın", 1.0f);
    sendResult(true, lastMessage);
  });
  server.on("/calibrate/open", HTTP_POST, []() {
    if (!authorized()) return;
    if (activeDirection) { sendResult(false, "Önce motoru durdurun"); return; }
    motorStart(1, MOVE_CALIBRATION, CALIBRATION_LIMIT_MS,
               "Açılış ölçülüyor; açık uçta DUR'a basın", 0.0f);
    sendResult(true, lastMessage);
  });
  server.on("/set/open", HTTP_POST, []() {
    if (!authorized()) return;
    if (activeDirection) { sendResult(false, "Önce motoru durdurun"); return; }
    setEndpointPosition(1);
    sendResult(true, "Konum: tam açık (%0)");
  });
  server.on("/set/closed", HTTP_POST, []() {
    if (!authorized()) return;
    if (activeDirection) { sendResult(false, "Önce motoru durdurun"); return; }
    setEndpointPosition(-1);
    sendResult(true, "Konum: tam kapalı (%100)");
  });
  server.on("/set/unknown", HTTP_POST, []() {
    if (!authorized()) return;
    if (activeDirection) { sendResult(false, "Önce motoru durdurun"); return; }
    positionKnown = false;
    savePosition();
    sendResult(true, "Elle hareket modu aktif");
  });
  server.on("/stop", HTTP_POST, []() {
    if (!authorized()) return;
    motorStop("Motor durduruldu");
    sendResult(true, lastMessage);
  });
  server.on("/wifi", HTTP_POST, []() {
    if (!authorized()) return;
    String ssid = server.arg("ssid"), pass = server.arg("password");
    ssid.trim();
    if (ssid.isEmpty() || ssid.length() > 32 || (!pass.isEmpty() && pass.length() < 8)) {
      sendResult(false, "Ağ adı gerekli; parola en az 8 karakter olmalı"); return;
    }
    prefs.begin("perde", false);
    prefs.putString("wifi_ssid", ssid);
    if (!pass.isEmpty()) prefs.putString("wifi_pass", pass);
    prefs.end();
    homeSsid = ssid;
    if (!pass.isEmpty()) homePassword = pass;
    WiFi.begin(homeSsid.c_str(), homePassword.c_str());
    sendResult(true, "Wi-Fi bağlantısı deneniyor");
  });
  server.onNotFound([]() {
    if (!authorized()) return;
    server.sendHeader("Location", "http://192.168.4.1/", true);
    server.send(302, "text/plain", "");
  });
}

void setup() {
  pinMode(PIN_STBY, OUTPUT);
  digitalWrite(PIN_STBY, LOW);
  pinMode(PIN_IN1, OUTPUT);
  digitalWrite(PIN_IN1, LOW);
  pinMode(PIN_IN2, OUTPUT);
  digitalWrite(PIN_IN2, LOW);

  Serial.begin(115200);
  ledcAttach(PIN_IN1, PWM_HZ, PWM_BITS);
  ledcAttach(PIN_IN2, PWM_HZ, PWM_BITS);

  analogReadResolution(12);
  analogSetPinAttenuation(PIN_BAT_ADC, ADC_11db);

  prefs.begin("perde", true);
  homeSsid = prefs.getString("wifi_ssid", "");
  homePassword = prefs.getString("wifi_pass", "");
  openTravelMs = prefs.getUInt("open_ms", 0);
  closeTravelMs = prefs.getUInt("close_ms", 0);
  curtainPosition = prefs.getFloat("position", 0.0f);
  positionKnown = prefs.getBool("pos_known", false);
  motorPwm = (uint8_t)constrain((int)prefs.getUInt("motor_pwm", DEFAULT_MOTOR_PWM), (int)MIN_MOTOR_PWM, 255);
  rampUpMs = constrain(prefs.getUInt("ramp_ms", DEFAULT_RAMP_UP_MS), MIN_RAMP_UP_MS, MAX_RAMP_UP_MS);
  jogLimitMs = constrain(prefs.getUInt("jog_sec", DEFAULT_JOG_SEC), MIN_JOG_SEC, MAX_JOG_SEC) * 1000UL;
  invertMotor = prefs.getBool("inv_motor", false);
  autoOffAp = prefs.getBool("auto_off_ap", false);
  batRatio = constrain(prefs.getFloat("bat_ratio", DEFAULT_BAT_RATIO), 1.50f, 2.50f);
  prefs.end();
  curtainPosition = constrain(curtainPosition, 0.0f, 1.0f);

  updateBatteryReading();

  WiFi.persistent(false);
  WiFi.mode(WIFI_AP_STA);
  WiFi.setTxPower(WIFI_POWER_8_5dBm); // Ev ici kullanimda ~%25-30 daha az pil tuketimi
  WiFi.setSleep(WIFI_PS_MIN_MODEM);
  WiFi.setAutoReconnect(true);
  WiFi.softAP(AP_SSID, AP_PASSWORD, 6, false, 4);
  apActive = true;
  delay(100);
  if (!homeSsid.isEmpty()) WiFi.begin(homeSsid.c_str(), homePassword.c_str());
  server.collectHeaders(otaRequestHeaders, 2);
  routes();
  dns.start(53, "*", WiFi.softAPIP());
  server.begin();
}

void loop() {
  if (apActive) dns.processNextRequest();
  server.handleClient();
  const uint32_t now = millis();

  if (activeDirection) {
    const uint32_t elapsed = now - startedAt;
    if (moveMode == MOVE_CALIBRATION && elapsed >= CALIBRATION_LIMIT_MS) {
      motorStop("Kalibrasyon güvenlik sınırında durdu", true);
    } else if (moveMode == MOVE_JOG && elapsed >= jogLimitMs) {
      motorStop("Güvenlik süresinde durdu", true);
    } else if (moveMode == MOVE_AUTO && elapsed >= activeRunMs) {
      motorStop("Perde hedef konuma ulaştı");
    } else {
      const uint32_t duty = (elapsed >= rampUpMs) ? motorPwm : (elapsed * motorPwm) / rampUpMs;
      const int8_t effDir = invertMotor ? -activeDirection : activeDirection;
      if (effDir > 0) { ledcWrite(PIN_IN1, duty); ledcWrite(PIN_IN2, 0); }
      else { ledcWrite(PIN_IN1, 0); ledcWrite(PIN_IN2, duty); }
    }
  } else if (now - lastBatReadAt >= BAT_SAMPLE_INTERVAL_MS) {
    updateBatteryReading();
  }

  const bool staUp = (WiFi.status() == WL_CONNECTED);
  if (staUp) {
    staLostAt = 0;
    if (staConnectedAt == 0) staConnectedAt = now;
    if (autoOffAp && apActive && (now - staConnectedAt >= 15000)) {
      dns.stop();
      WiFi.softAPdisconnect(true);
      WiFi.enableAP(false);
      WiFi.mode(WIFI_STA);
      WiFi.setSleep(WIFI_PS_MIN_MODEM);
      apActive = ((WiFi.getMode() & WIFI_MODE_AP) != 0);
    }
    if (!mdnsReady) {
      mdnsReady = MDNS.begin(MDNS_NAME);
      if (mdnsReady) MDNS.addService("http", "tcp", 80);
    }
  } else {
    staConnectedAt = 0;
    mdnsReady = false;
    if (!homeSsid.isEmpty() && now - wifiRetryAt >= 15000) {
      wifiRetryAt = now;
      WiFi.begin(homeSsid.c_str(), homePassword.c_str());
    }
    if (!apActive) {
      if (staLostAt == 0) staLostAt = now;
      else if (now - staLostAt >= 30000) {
        WiFi.mode(WIFI_AP_STA);
        WiFi.softAP(AP_SSID, AP_PASSWORD, 6, false, 4);
        dns.start(53, "*", WiFi.softAPIP());
        apActive = true;
      }
    }
  }
  delay(activeDirection ? 2 : 35);
}
