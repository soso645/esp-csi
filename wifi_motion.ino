// Wi-Fi motion sensor: one ESP32 + your normal router.
// The ESP32 pings the router, and measures how each reply was distorted on the
// way back (CSI). Moving bodies change that distortion.
//
// First start: join the setup hotspot below from a phone and type in the Wi-Fi
// password. It is stored on the board only. Hold BOOT for 3 s to redo setup.

#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <ESPmDNS.h>
#include <math.h>
#include "esp_wifi.h"
#include "ping/ping_sock.h"

const char* DEFAULT_WIFI = "";   // pre-filled on the setup page
const char* SETUP_AP = "ESP32-Motion-Setup";
const char* SETUP_PASS = "29686263";

const uint32_t PING_EVERY_MS = 40;     // about 25 measurements a second
const float SENSITIVITY = 4.0;         // lower = more sensitive
const uint32_t HOLD_MS = 1500;         // keep "motion" on this long
const uint32_t CAL_WAIT_MS = 10000;    // time to walk away
const uint32_t CAL_MS = 15000;         // time spent learning the still room

const int MAX_SC = 64;
struct Packet { uint16_t len; int8_t data[MAX_SC * 2]; };

QueueHandle_t packets;
uint8_t routerMac[6];
WebServer server(80);
Preferences prefs;

float fastAvg[MAX_SC], slowAvg[MAX_SC];
bool primed = false;
uint16_t lockedLen = 0;
int mismatches = 0;

float score = 0, threshold = 0;
bool motion = false;
uint32_t lastMotion = 0, packetCount = 0, rate = 0, rateTimer = 0;

enum CalState { WAITING, LEARNING, READY };
CalState cal = WAITING;
uint32_t calTimer = 0, calN = 0;
double calSum = 0, calSq = 0;

// Runs inside the Wi-Fi task, so it only copies the data and leaves.
void onCsi(void*, wifi_csi_info_t* info) {
  if (!info || !info->buf || memcmp(info->mac, routerMac, 6) != 0) return;
  Packet p;
  p.len = info->len;
  int n = min((int)info->len, MAX_SC * 2);
  memset(p.data, 0, sizeof(p.data));
  memcpy(p.data, info->buf, n);
  if (info->first_word_invalid) memset(p.data, 0, 4);
  xQueueSend(packets, &p, 0);
}

void startCalibration() {
  cal = WAITING;
  calTimer = millis();
  calN = 0;
  calSum = calSq = 0;
  motion = false;
}

void processPacket(const Packet& p) {
  // Different frame types have different layouts, so stick to one.
  if (p.len != lockedLen) {
    if (lockedLen != 0 && ++mismatches < 50) return;
    lockedLen = p.len;
    primed = false;
    startCalibration();
  }
  mismatches = 0;
  packetCount++;

  int n = min((int)p.len / 2, MAX_SC);
  float amp[MAX_SC], total = 0;
  for (int i = 0; i < n; i++) {
    float im = p.data[2 * i], re = p.data[2 * i + 1];
    amp[i] = sqrtf(im * im + re * re);
    total += amp[i];
  }
  if (n == 0 || total < 1) return;

  // Dividing by the average cancels the receiver's automatic volume control.
  float mean = total / n, diff = 0;
  for (int i = 0; i < n; i++) {
    float a = amp[i] / mean;
    if (!primed) fastAvg[i] = slowAvg[i] = a;
    fastAvg[i] += 0.30f * (a - fastAvg[i]);
    slowAvg[i] += 0.03f * (a - slowAvg[i]);
    diff += fabsf(fastAvg[i] - slowAvg[i]);
  }
  primed = true;
  score += 0.2f * (100.0f * diff / n - score);

  if (cal == LEARNING) {
    calN++;
    calSum += score;
    calSq += (double)score * score;
  } else if (cal == READY && score > threshold) {
    motion = true;
    lastMotion = millis();
  }
}

void updateState() {
  uint32_t now = millis();
  if (cal == WAITING && now - calTimer > CAL_WAIT_MS) {
    cal = LEARNING;
    calTimer = now;
  } else if (cal == LEARNING && now - calTimer > CAL_MS) {
    if (calN < 50) { startCalibration(); return; }  // not enough data, retry
    double m = calSum / calN;
    double sd = sqrt(max(0.0, calSq / calN - m * m));
    threshold = max(m + SENSITIVITY * sd, m * 1.3);
    cal = READY;
    Serial.printf("Calibrated. Threshold: %.2f\n", threshold);
  }
  if (motion && now - lastMotion > HOLD_MS) motion = false;
  if (now - rateTimer >= 1000) {
    rate = packetCount * 1000 / (now - rateTimer);
    packetCount = 0;
    rateTimer = now;
  }
}

const char PAGE[] PROGMEM = R"HTML(<!DOCTYPE html><html lang="en"><head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Wi-Fi motion</title><style>
body{margin:0;background:#111816;color:#e8efec;font:17px system-ui,sans-serif}
main{max-width:640px;margin:auto;padding:24px}
#s{font-size:40px;font-weight:700;margin:12px 0}
canvas{width:100%;height:220px;background:#1a2421;border-radius:8px}
button{font:inherit;padding:12px 18px;border:0;border-radius:8px;background:#ffb84d;color:#111}
p{color:#a9b8b2}</style></head><body><main>
<div id="s" role="status">Connecting</div><canvas id="c" width="1200" height="440"></canvas>
<p id="i"></p><button id="b">Recalibrate</button>
<p>After pressing it, leave the area and stay out for 25 seconds.</p></main><script>
const $=x=>document.getElementById(x),g=$('c').getContext('2d');let h=[];
$('b').onclick=()=>fetch('/cal',{method:'POST'});
async function tick(){try{const d=await(await fetch('/data')).json();
h.push(d.score);if(h.length>150)h.shift();
$('s').textContent=d.cal==0?'Leave the area: '+d.left+'s':d.cal==1?'Learning still room: '+d.left+'s':d.motion?'Motion':'Still';
$('s').style.color=d.cal==2&&d.motion?'#ffb84d':'#e8efec';
$('i').textContent='Score '+d.score.toFixed(2)+' | Trigger '+d.threshold.toFixed(2)+' | '+d.rate+' readings/s';
const m=Math.max(1,d.threshold*2,...h)*1.1,y=v=>440-v/m*430;g.clearRect(0,0,1200,440);g.lineWidth=5;
g.strokeStyle='#6fd6b0';g.beginPath();h.forEach((v,i)=>g.lineTo(i*8,y(v)));g.stroke();
if(d.cal==2){g.lineWidth=3;g.strokeStyle='#ffb84d';g.beginPath();g.moveTo(0,y(d.threshold));g.lineTo(1200,y(d.threshold));g.stroke()}
}catch(e){$('s').textContent='Lost connection'}setTimeout(tick,200)}tick();
</script></body></html>)HTML";

void sendData() {
  uint32_t span = cal == WAITING ? CAL_WAIT_MS : CAL_MS;
  uint32_t gone = millis() - calTimer;
  int left = (cal == READY || gone >= span) ? 0 : (span - gone + 999) / 1000;
  char out[160];
  snprintf(out, sizeof(out),
           "{\"score\":%.3f,\"threshold\":%.3f,\"motion\":%s,\"cal\":%d,\"left\":%d,\"rate\":%lu}",
           score, threshold, motion ? "true" : "false", (int)cal, left, (unsigned long)rate);
  server.send(200, "application/json", out);
}

void startCsi() {
  wifi_csi_config_t c = {};
#if CONFIG_SOC_WIFI_HE_SUPPORT   // newer chips such as the C6
  c.enable = 1;
  c.acquire_csi_legacy = 1;
  c.acquire_csi_ht20 = 1;
#else                            // ESP32, S2, S3, C3
  c.lltf_en = true;
  c.ltf_merge_en = true;
#endif
  ESP_ERROR_CHECK(esp_wifi_set_csi_config(&c));
  ESP_ERROR_CHECK(esp_wifi_set_csi_rx_cb(onCsi, nullptr));
  ESP_ERROR_CHECK(esp_wifi_set_csi(true));
}

void startPing() {
  esp_ping_config_t c = ESP_PING_DEFAULT_CONFIG();
  IPAddress gw = WiFi.gatewayIP();
  ipaddr_aton(gw.toString().c_str(), &c.target_addr);
  c.count = ESP_PING_COUNT_INFINITE;
  c.interval_ms = PING_EVERY_MS;
  c.timeout_ms = 200;
  c.data_size = 8;
  esp_ping_callbacks_t cb = {};
  esp_ping_handle_t ping;
  ESP_ERROR_CHECK(esp_ping_new_session(&c, &cb, &ping));
  ESP_ERROR_CHECK(esp_ping_start(ping));
}

const char SETUP_PAGE[] PROGMEM = R"HTML(<!DOCTYPE html><html lang="en"><head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Motion sensor setup</title><style>
body{margin:0;background:#111816;color:#e8efec;font:17px system-ui,sans-serif}
form{max-width:420px;margin:auto;padding:24px}label{display:block;margin:16px 0 6px}
input{width:100%;box-sizing:border-box;font:inherit;padding:12px;border-radius:8px;border:1px solid #6b7d76}
button{font:inherit;margin-top:20px;padding:12px 18px;border:0;border-radius:8px;background:#ffb84d;color:#111}
</style></head><body><form method="post" action="/save"><h1>Motion sensor setup</h1>
<label for="n">Wi-Fi name (2.4 GHz)</label><input id="n" name="n" maxlength="32" required value="@@">
<label for="p">Wi-Fi password</label><input id="p" name="p" type="password" maxlength="63">
<button>Save</button></form></body></html>)HTML";

// Runs a temporary hotspot until the Wi-Fi details are saved, then restarts.
void runSetup() {
  WiFi.mode(WIFI_AP);
  WiFi.softAP(SETUP_AP, SETUP_PASS);
  delay(200);
  DNSServer dns;
  dns.start(53, "*", WiFi.softAPIP());   // makes the page pop up by itself
  bool saved = false;
  server.on("/save", HTTP_POST, [&] {
    prefs.putString("name", server.arg("n"));
    prefs.putString("pass", server.arg("p"));
    server.send(200, "text/html", "<h1>Saved. You can close this.</h1>");
    saved = true;
  });
  server.onNotFound([] {
    String page = FPSTR(SETUP_PAGE);
    page.replace("@@", DEFAULT_WIFI);
    server.send(200, "text/html", page);
  });
  server.begin();
  Serial.printf("SETUP: join %s, then open http://192.168.4.1\n", SETUP_AP);
  uint32_t opened = millis();
  while (!saved) {
    // If details are already stored, the router was probably just off: retry.
    if (prefs.isKey("name") && WiFi.softAPgetStationNum() == 0 && millis() - opened > 180000) break;
    dns.processNextRequest();
    server.handleClient();
    delay(2);
  }
  delay(1500);
  ESP.restart();
}

void setup() {
  Serial.begin(115200);
  delay(500);
  packets = xQueueCreate(16, sizeof(Packet));

  pinMode(BOOT_PIN, INPUT_PULLUP);
  prefs.begin("wifi", false);
  String name = prefs.getString("name", ""), pass = prefs.getString("pass", "");
  if (name.isEmpty()) runSetup();

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.begin(name.c_str(), pass.c_str());
  Serial.print("Connecting");
  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
    if (millis() - start > 30000) {
      Serial.println("\nCouldn't connect. Reopening setup.");
      runSetup();
    }
  }
  memcpy(routerMac, WiFi.BSSID(), 6);
  Serial.printf("\nOpen http://%s on your phone or computer\n", WiFi.localIP().toString().c_str());

  if (MDNS.begin("motion")) Serial.println("Or http://motion.local");

  startCsi();
  startPing();
  server.on("/", [] { server.send_P(200, "text/html", PAGE); });
  server.on("/data", sendData);
  server.on("/cal", HTTP_POST, [] { startCalibration(); server.send(204); });
  server.begin();
  startCalibration();
}

void loop() {
  static uint32_t held = 0;
  if (digitalRead(BOOT_PIN) == HIGH) held = millis();
  if (millis() - held > 3000) { prefs.clear(); ESP.restart(); }
  if (WiFi.status() != WL_CONNECTED) {   // simplest reliable recovery
    delay(5000);
    if (WiFi.status() != WL_CONNECTED) ESP.restart();
    memcpy(routerMac, WiFi.BSSID(), 6);
  }
  Packet p;
  while (xQueueReceive(packets, &p, 0) == pdTRUE) processPacket(p);
  updateState();
  server.handleClient();
  delay(2);
}
