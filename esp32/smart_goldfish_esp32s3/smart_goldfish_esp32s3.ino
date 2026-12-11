/*
 * ============================================================================
 * Smart Goldfish Aquarium — ESP32 / ESP32-S3 Firmware
 * ============================================================================
 * Wi-Fi:
 *   - SSID: vivox200fe
 *   - PASS: 220152nan
 *
 * การต่อสายตามที่กำหนด:
 *   - เซ็นเซอร์อุณหภูมิ DS18B20       -> GPIO 19  [ต้องต่อ R 4.7k pull-up ไป 3.3V]
 *   - เซ็นเซอร์ TDS                   -> GPIO 1 (ADC1)
 *   - รีเลย์ควบคุมฮีตเตอร์ (แบบ 1 ช่อง) -> GPIO 20
 *   - เซ็นเซอร์ pH                    -> GPIO 2 (ADC1)
 *
 * คำเตือนสำคัญเรื่องขา Analog (ADC):
 *   - บนบอร์ด ESP32 (DevKit) และ ESP32-S3 ขา D21 (GPIO 21) และ D23 (GPIO 23)
 *     "ไม่มีวงจร ADC" สำหรับอ่านแรงดัน Analog จากเซ็นเซอร์ pH และ TDS
 *   - หากค่า pH / TDS อ่านไม่ขึ้น ให้ย้ายเฉพาะสายสัญญาณ Analog ไปที่ขา ADC1:
 *       * ถ้าใช้บอร์ด ESP32 DevKit ธรรมดา: ย้าย TDS -> D34 (GPIO 34), pH -> D35 (GPIO 35)
 *       * ถ้าใช้บอร์ด ESP32-S3:          ย้าย TDS -> GPIO 1, pH -> GPIO 2 (และย้าย DS18B20 จาก D19 -> GPIO 4 ถ้าใช้ USB-OTG)
 *
 * การอ้างอิงเกณฑ์จากเว็บไซต์ (22.0 - 26.0 °C | pH 7.0 - 7.5 | TDS 150 - 300 ppm):
 *   - ปรับโหมดการทำงานของรีเลย์ฮีตเตอร์ได้ที่ HEATER_TRIGGER_MODE ด้านล่าง
 * ============================================================================
 */

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <OneWire.h>
#include <DallasTemperature.h>

// ===================== 1. ตั้งค่า Wi-Fi & Telegram Bot =====================
const char* WIFI_SSID = "vivox200fe";
const char* WIFI_PASS = "220152nan";
const char* MDNS_HOST = "goldfish"; // http://goldfish.local

// Telegram Bot (@Goldfishnan_bot)
// ปล่อย telegramChatId ว่างไว้ บอร์ดจะดึง Chat ID อัตโนมัติเมื่อคุณกด Start (/start) ในแชทบอท
const char* TELEGRAM_BOT_TOKEN = "9180625746:AAHmb_Rf1C57ZF95ZG4zOo1jpiPK1hS9Lwg";
String      telegramChatId     = "";

// Firebase Realtime Database (สำหรับดูค่าและสั่งงานจากนอกบ้านผ่านเว็บ Vercel)
const char* FIREBASE_DB_URL = "https://glodfish-7be70-default-rtdb.asia-southeast1.firebasedatabase.app";

// ===================== 2. กำหนดขา GPIO ตามที่ต่อจริง =====================
constexpr int ONE_WIRE_BUS = 19; // GPIO 19 : เซ็นเซอร์อุณหภูมิ DS18B20
constexpr int TDS_PIN      = 1;  // GPIO 1  : เซ็นเซอร์ TDS (ADC1)
constexpr int HEATER_PIN   = 4; // GPIO 20 : รีเลย์แบบ 1 ช่อง ควบคุมฮีตเตอร์
constexpr int PH_PIN       = 2;  // GPIO 2  : เซ็นเซอร์ pH (ADC1)

// โมดูลรีเลย์ 1 ช่องบางรุ่นเป็น Active-HIGH และบางรุ่นเป็น Active-LOW
// หากต่อแล้วไฟรีเลย์ติดสลับด้าน (เช่น ควรเปิดแต่กลับปิด) ให้เปลี่ยนเป็น false
constexpr bool RELAY_ACTIVE_LOW = true;

// ===================== 3. โหมดและเกณฑ์ควบคุมอุณหภูมิ =====================
// โหมดการทำงานของรีเลย์ฮีตเตอร์ (GPIO 20):
//   1 = เปิดเมื่ออุณหภูมิต่ำกว่า 20.0°C, ปิดเมื่อถึง 25.0°C, และถ้าสูงกว่า 26.0°C ไม่ต้องทำอะไร (ปิด)
//   2 = เปิดเมื่ออุณหภูมิมากเกินเกณฑ์ (> TEMP_HIGH_THRESHOLD)
//   3 = เปิดเมื่ออุณหภูมิออกนอกช่วงปลอดภัย
int   heaterTriggerMode  = 1;
float tempLowThreshold   = 20.0f; // เปิดฮีตเตอร์เมื่ออุณหภูมิต่ำกว่า 20.0 °C
float heaterStopTemp     = 25.0f; // ปิดฮีตเตอร์เมื่ออุณหภูมิถึง 25.0 °C
float tempHighThreshold  = 26.0f; // ถ้าสูงกว่า 26.0 °C ไม่ต้องทำอะไร (ปิด)
float tempHysteresis     = 0.5f;  // ช่วงเผื่อกันรีเลย์ตัด-ต่อถี่เกินไป (ใช้ในโหมด 2/3)

// บังคับควบคุมจากหน้าเว็บ: "auto" | "on" | "off"
String heaterControlMode = "auto";

// ค่าปรับเทียบเซ็นเซอร์ pH และ TDS (ปรับจูนตามหัววัดจริง)
constexpr float PH_NEUTRAL_MV = 1500.0f;
constexpr float PH_SLOPE      = -59.16f;
constexpr float PH_OFFSET     = 0.00f;
constexpr float TDS_K_FACTOR  = 1.00f;

// รอบเวลาการทำงานแบบ Non-blocking
constexpr unsigned long SENSOR_INTERVAL_MS  = 2000;   // อ่านเซ็นเซอร์ทุก 2 วินาที
constexpr unsigned long HISTORY_INTERVAL_MS = 300000; // บันทึกประวัติทุก 5 นาที
constexpr unsigned long WIFI_RETRY_MS       = 10000;  // ตรวจ/ต่อ Wi-Fi ใหม่ทุก 10 วินาที
constexpr int           HISTORY_MAX_POINTS  = 24;

// ===================== 4. ออบเจ็กต์และตัวแปรสถานะ =====================
WebServer server(80);
OneWire oneWire(ONE_WIRE_BUS);
DallasTemperature ds18b20(&oneWire);

struct HistoryPoint {
  unsigned long uptimeSec;
  float temperature;
  float ph;
  int tds;
  bool valid;
};

HistoryPoint historyBuf[HISTORY_MAX_POINTS];
int historyHead  = 0;
int historyCount = 0;

float currentTemp     = 24.2f;
float currentPh       = 7.24f;
int   currentTds      = 215;
bool  tempSensorValid = false;
bool  phAdcValid      = false;
bool  tdsAdcValid     = false;
bool  heaterOn        = false;

unsigned long lastSensorMs          = 0;
unsigned long lastHistoryMs         = 0;
unsigned long lastWifiChkMs         = 0;
bool          wasWifiConnected      = false;

// สถานะ Telegram Bot
long          lastTelegramUpdateId     = 0;
unsigned long lastTelegramPollMs       = 0;
unsigned long lastTelegramAlertMs      = 0;
unsigned long lastTelegramReportMs     = 0;
bool          lastNotifiedHeaterOn     = false;
bool          telegramStateInitialized = false;
constexpr unsigned long TELEGRAM_POLL_MS            = 15000UL;                    // เช็กข้อความบอททุก 15 วินาที
constexpr unsigned long TELEGRAM_ALERT_COOLDOWN_MS  = 15UL * 60UL * 1000UL;       // แจ้งเตือนวิกฤตซ้ำทุก 15 นาที
constexpr unsigned long TELEGRAM_REPORT_INTERVAL_MS = 6UL * 60UL * 60UL * 1000UL; // รายงานสถานะปกติอัตโนมัติทุก 6 ชั่วโมง

// สถานะ Firebase Realtime Database
unsigned long lastFirebaseSyncMs   = 0;
String        lastFirebaseCmd      = "";
constexpr unsigned long FIREBASE_SYNC_MS = 4000UL; // ซิงก์ข้อมูลขึ้น Firebase ทุก 4 วินาที

// ===================== 5. ฟังก์ชันช่วยควบคุมรีเลย์ =====================
void setRelay(int pin, bool on) {
  int level = RELAY_ACTIVE_LOW ? (on ? LOW : HIGH) : (on ? HIGH : LOW);
  digitalWrite(pin, level);
}

bool hasAdcSupport(int pin) {
  return digitalPinToAnalogChannel(pin) >= 0;
}

// ===================== 6. อ่านค่า Analog แบบกรองสัญญาณรบกวน =====================
float readFilteredMillivolts(int pin, int samples = 21) {
  int buf[25];
  if (samples > 25) samples = 25;
  for (int i = 0; i < samples; i++) {
    buf[i] = analogReadMilliVolts(pin);
    delay(2);
  }
  for (int i = 0; i < samples - 1; i++) {
    for (int j = i + 1; j < samples; j++) {
      if (buf[j] < buf[i]) {
        int tmp = buf[i];
        buf[i] = buf[j];
        buf[j] = tmp;
      }
    }
  }
  long sum = 0;
  int trim = samples / 4;
  int count = 0;
  for (int i = trim; i < samples - trim; i++) {
    sum += buf[i];
    count++;
  }
  return count > 0 ? (float)sum / count : (float)buf[samples / 2];
}

// ===================== 7. อ่านเซ็นเซอร์ทั้ง 3 ตัว =====================
void readAllSensors() {
  // 1) DS18B20 อุณหภูมิ (D19)
  ds18b20.requestTemperatures();
  float t = ds18b20.getTempCByIndex(0);
  if (t != DEVICE_DISCONNECTED_C && t > -10.0f && t < 85.0f) {
    currentTemp = roundf(t * 10.0f) / 10.0f;
    tempSensorValid = true;
  } else {
    tempSensorValid = false;
  }

  // 2) Analog pH Sensor (D23) — ตรวจสอบ ADC ก่อนอ่านจริงเพื่อป้องกัน error
  phAdcValid = hasAdcSupport(PH_PIN);
  if (phAdcValid) {
    float phMv = readFilteredMillivolts(PH_PIN);
    float phVal = 7.0f + ((phMv - PH_NEUTRAL_MV) / PH_SLOPE) + PH_OFFSET;
    if (phVal < 0.0f) phVal = 0.0f;
    if (phVal > 14.0f) phVal = 14.0f;
    currentPh = roundf(phVal * 100.0f) / 100.0f;
  }

  // 3) Analog TDS Sensor (D21) — ชดเชยอุณหภูมิเทียบ 25°C
  tdsAdcValid = hasAdcSupport(TDS_PIN);
  if (tdsAdcValid) {
    float tdsMv = readFilteredMillivolts(TDS_PIN);
    float tdsVolt = tdsMv / 1000.0f;
    float compTemp = tempSensorValid ? currentTemp : 25.0f;
    float compensationCoeff = 1.0f + 0.02f * (compTemp - 25.0f);
    float compVolt = tdsVolt / compensationCoeff;
    float tdsVal = (133.42f * compVolt * compVolt * compVolt
                  - 255.86f * compVolt * compVolt
                  + 857.39f * compVolt) * 0.5f * TDS_K_FACTOR;
    if (tdsVal < 0.0f) tdsVal = 0.0f;
    currentTds = (int)roundf(tdsVal);
  }
}

// ===================== 8. ตรรกะสั่งงานรีเลย์ฮีตเตอร์ 1 ช่อง (GPIO 20) =====================
void updateHeaterRelay() {
  if (heaterControlMode == "on") {
    heaterOn = true;
    setRelay(HEATER_PIN, true);
    return;
  }
  if (heaterControlMode == "off") {
    heaterOn = false;
    setRelay(HEATER_PIN, false);
    return;
  }

  // โหมดอัตโนมัติ: หาก DS18B20 ขัดข้องให้ปิดรีเลย์เพื่อความปลอดภัย
  if (!tempSensorValid) {
    heaterOn = false;
    setRelay(HEATER_PIN, false);
    return;
  }

  if (heaterTriggerMode == 1) {
    // โหมด 1: เปิดเมื่ออุณหภูมิต่ำกว่า 20.0 °C, ปิดเมื่อถึง 25.0 °C, ถ้า > 26.0 °C ปิด/ไม่ต้องทำอะไร
    if (currentTemp > tempHighThreshold) {
      heaterOn = false;
    } else if (heaterOn) {
      if (currentTemp >= heaterStopTemp) heaterOn = false;
    } else if (currentTemp < tempLowThreshold) {
      heaterOn = true;
    }
  } else if (heaterTriggerMode == 2) {
    // โหมด 2: เปิดเมื่ออุณหภูมิมากเกินไป (> 26.0 °C), ปิดเมื่อลดลงมาที่ <= 25.5 °C
    if (heaterOn) {
      if (currentTemp <= tempHighThreshold - tempHysteresis) heaterOn = false;
    } else if (currentTemp > tempHighThreshold) {
      heaterOn = true;
    }
  } else {
    // โหมด 3: เปิดเมื่ออุณหภูมิออกนอกช่วง 22.0 - 26.0 °C
    bool outLow  = currentTemp < tempLowThreshold;
    bool outHigh = currentTemp > tempHighThreshold;
    if (heaterOn) {
      if (currentTemp >= tempLowThreshold + tempHysteresis &&
          currentTemp <= tempHighThreshold - tempHysteresis) {
        heaterOn = false;
      }
    } else if (outLow || outHigh) {
      heaterOn = true;
    }
  }

  setRelay(HEATER_PIN, heaterOn);
}

// ===================== 9. บันทึกประวัติย้อนหลัง =====================
void recordHistoryPoint() {
  historyBuf[historyHead] = {
    millis() / 1000UL,
    currentTemp,
    currentPh,
    currentTds,
    true
  };
  historyHead = (historyHead + 1) % HISTORY_MAX_POINTS;
  if (historyCount < HISTORY_MAX_POINTS) historyCount++;
}

// ===================== 10. HTTP API Endpoints =====================
void sendCorsHeaders() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
  server.sendHeader("Cache-Control", "no-store");
}

void handleOptions() {
  sendCorsHeaders();
  server.send(204);
}

void handleRoot() {
  sendCorsHeaders();
  String html = "<!DOCTYPE html><html lang='th'><head><meta charset='UTF-8'>"
                "<meta name='viewport' content='width=device-width,initial-scale=1'>"
                "<title>GoldfishCare ESP32 Live Monitor</title>"
                "<style>body{font-family:system-ui,sans-serif;background:#071223;color:#e6eef8;padding:20px;line-height:1.6}"
                ".card{background:#101a2c;border:1px solid #243656;border-radius:14px;padding:18px;max-width:480px;margin:auto}"
                ".row{display:flex;justify-content:space-between;padding:8px 0;border-bottom:1px solid #1d2d4a}"
                ".badge{padding:3px 10px;border-radius:99px;font-size:12px;font-weight:700}"
                ".on{background:#fb923c33;color:#fdba74;border:1px solid #fb923c}"
                ".off{background:#34d39922;color:#6ee7b7;border:1px solid #34d399}"
                ".warn{color:#fcd34d;font-size:12px;margin-top:8px}"
                "a{color:#22d3ee}</style></head><body><div class='card'>"
                "<h2>GoldfishCare ESP32 (Live)</h2>"
                "<div class='row'><span>IP Address</span><b>" + WiFi.localIP().toString() + "</b></div>"
                "<div class='row'><span>อุณหภูมิ (GPIO 19)</span><b id='t'>-- °C</b></div>"
                "<div class='row'><span>ค่า pH (GPIO 2)</span><b id='p'>--</b></div>"
                "<div class='row'><span>ค่า TDS (GPIO 1)</span><b id='d'>-- ppm</b></div>"
                "<div class='row'><span>รีเลย์ฮีตเตอร์ 1 ช่อง (GPIO 20)</span><span id='h' class='badge off'>--</span></div>"
                "<div class='warn' id='w'></div>"
                "<p style='font-size:12px;color:#9fb2c8'>เชื่อมต่อกับหน้าเว็บหลักได้ที่ช่อง <b>บอร์ดจริง (ESP32)</b> ด้วย IP ด้านบน | "
                "<a href='/api/status'>/api/status</a></p></div>"
                "<script>async function u(){try{const r=await fetch('/api/status');const j=await r.json();"
                "document.getElementById('t').innerText=j.sensors.temperature.toFixed(1)+' °C';"
                "document.getElementById('p').innerText=j.sensors.ph.toFixed(2);"
                "document.getElementById('d').innerText=j.sensors.tds+' ppm';"
                "const he=document.getElementById('h');he.innerText=j.actuators.heater?'ON (ทำงาน)':'OFF (สแตนด์บาย)';"
                "he.className='badge '+(j.actuators.heater?'on':'off');"
                "document.getElementById('w').innerText=(j.status_summary.alerts||[]).join(' | ');"
                "}catch(e){}}u();setInterval(u,2000);</script></body></html>";
  server.send(200, "text/html; charset=utf-8", html);
}

void handleApiStatus() {
  sendCorsHeaders();

  String overall = "NORMAL";
  String alerts = "[";
  bool firstAlert = true;
  auto pushAlert = [&](const String& msg) {
    if (!firstAlert) alerts += ",";
    alerts += "\"" + msg + "\"";
    firstAlert = false;
  };

  if (!tempSensorValid) {
    overall = "CRITICAL";
    pushAlert("DS18B20_DISCONNECTED_D19");
  } else if (currentTemp > 28.0f || currentTemp < 20.0f) {
    overall = "CRITICAL";
    pushAlert(currentTemp > 28.0f ? "TEMP_HIGH_CRITICAL" : "TEMP_LOW_CRITICAL");
  } else if (currentTemp > tempHighThreshold || currentTemp < tempLowThreshold) {
    overall = "WARN";
  }

  if (!phAdcValid) pushAlert("PH_PIN_D23_NO_ADC");
  if (!tdsAdcValid) pushAlert("TDS_PIN_D21_NO_ADC");

  if (currentPh < 6.8f || currentPh > 7.8f) {
    overall = "CRITICAL";
    pushAlert("PH_OUT_OF_RANGE");
  } else if (currentPh < 7.0f || currentPh > 7.5f) {
    if (overall == "NORMAL") overall = "WARN";
  }

  if (currentTds > 400) {
    overall = "CRITICAL";
    pushAlert("TDS_HIGH_CRITICAL");
  } else if (currentTds > 300) {
    if (overall == "NORMAL") overall = "WARN";
  }
  alerts += "]";

  String json = "{";
  json += "\"system\":{";
  json += "\"uptime_seconds\":" + String(millis() / 1000UL) + ",";
  json += "\"wifi_rssi\":" + String(WiFi.RSSI()) + ",";
  json += "\"free_heap\":" + String(ESP.getFreeHeap());
  json += "},";
  json += "\"sensors\":{";
  json += "\"temperature\":" + String(currentTemp, 1) + ",";
  json += "\"ph\":" + String(currentPh, 2) + ",";
  json += "\"tds\":" + String(currentTds) + ",";
  json += "\"temp_valid\":" + String(tempSensorValid ? "true" : "false") + ",";
  json += "\"ph_adc_valid\":" + String(phAdcValid ? "true" : "false") + ",";
  json += "\"tds_adc_valid\":" + String(tdsAdcValid ? "true" : "false");
  json += "},";
  json += "\"actuators\":{";
  json += "\"heater\":" + String(heaterOn ? "true" : "false") + ",";
  json += "\"cooling_fan\":false,";
  json += "\"air_pump_24h\":true";
  json += "},";
  json += "\"config\":{";
  json += "\"heater_mode\":" + String(heaterTriggerMode) + ",";
  json += "\"control\":\"" + heaterControlMode + "\",";
  json += "\"temp_low\":" + String(tempLowThreshold, 1) + ",";
  json += "\"temp_high\":" + String(tempHighThreshold, 1);
  json += "},";
  json += "\"status_summary\":{";
  json += "\"overall\":\"" + overall + "\",";
  json += "\"alerts\":" + alerts;
  json += "}";
  json += "}";

  server.send(200, "application/json; charset=utf-8", json);
}

void handleApiHistory() {
  sendCorsHeaders();
  String json = "{\"history\":[";
  int startIdx = (historyCount < HISTORY_MAX_POINTS) ? 0 : historyHead;
  for (int i = 0; i < historyCount; i++) {
    int idx = (startIdx + i) % HISTORY_MAX_POINTS;
    if (!historyBuf[idx].valid) continue;
    if (i > 0) json += ",";
    json += "{";
    json += "\"timestamp\":" + String(historyBuf[idx].uptimeSec) + ",";
    json += "\"temperature\":" + String(historyBuf[idx].temperature, 1) + ",";
    json += "\"ph\":" + String(historyBuf[idx].ph, 2) + ",";
    json += "\"tds\":" + String(historyBuf[idx].tds);
    json += "}";
  }
  json += "]}";
  server.send(200, "application/json; charset=utf-8", json);
}

// สั่งเปลี่ยนโหมดควบคุมจากหน้าเว็บ: /api/heater?state=auto|on|off
void handleApiHeater() {
  sendCorsHeaders();
  if (server.hasArg("state")) {
    String st = server.arg("state");
    if (st == "auto" || st == "on" || st == "off") {
      heaterControlMode = st;
      updateHeaterRelay();
    }
  }
  handleApiStatus();
}

// ปรับเกณฑ์อ้างอิงจากหน้าเว็บ: /api/config?mode=1|2|3&low=22.0&high=26.0
void handleApiConfig() {
  sendCorsHeaders();
  if (server.hasArg("mode")) {
    int m = server.arg("mode").toInt();
    if (m >= 1 && m <= 3) heaterTriggerMode = m;
  }
  if (server.hasArg("low")) {
    float l = server.arg("low").toFloat();
    if (l >= 10.0f && l <= 35.0f) tempLowThreshold = l;
  }
  if (server.hasArg("high")) {
    float h = server.arg("high").toFloat();
    if (h >= 10.0f && h <= 40.0f) tempHighThreshold = h;
  }
  if (server.hasArg("stop")) {
    float st = server.arg("stop").toFloat();
    if (st >= 10.0f && st <= 38.0f) heaterStopTemp = st;
  }
  updateHeaterRelay();
  handleApiStatus();
}

// ===================== 11. เชื่อมต่อ Wi-Fi =====================
void connectWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.setSleep(false);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("Connecting to WiFi: ");
  Serial.println(WIFI_SSID);

  unsigned long startAttempt = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - startAttempt < 15000) {
    delay(400);
    Serial.print(".");
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("WiFi connected!");
    Serial.print("ESP IP Address: ");
    Serial.println(WiFi.localIP());
    if (MDNS.begin(MDNS_HOST)) {
      Serial.print("mDNS active: http://");
      Serial.print(MDNS_HOST);
      Serial.println(".local");
    }
  } else {
    Serial.println("WiFi initial timeout - retrying in background.");
  }
}

// ===================== 11.5 แจ้งเตือนผ่าน Telegram Bot =====================
String urlEncode(const String& str) {
  String out = "";
  const char* hex = "0123456789ABCDEF";
  for (size_t i = 0; i < str.length(); i++) {
    unsigned char c = (unsigned char)str[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      out += (char)c;
    } else if (c == ' ') {
      out += "%20";
    } else {
      out += '%';
      out += hex[(c >> 4) & 0x0F];
      out += hex[c & 0x0F];
    }
  }
  return out;
}

String buildTelegramStatusText(const String& title) {
  String msg = title + "\n";
  msg += "อุณหภูมิน้ำ: " + (tempSensorValid ? String(currentTemp, 1) + " °C" : String("ไม่พบเซ็นเซอร์")) + "\n";
  msg += "ค่า pH: " + String(currentPh, 2) + "\n";
  msg += "ค่า TDS: " + String(currentTds) + " ppm\n";
  msg += "ฮีตเตอร์: " + String(heaterOn ? "กำลังทำงาน (ON)" : "ปิดอยู่ (OFF)") + " [" + heaterControlMode + "]\n";
  msg += "ปั๊มลม: ทำงานต่อเนื่อง 24 ชม.\n";
  msg += "IP บอร์ด: " + WiFi.localIP().toString();
  return msg;
}

bool sendTelegramMessage(const String& text) {
  if (WiFi.status() != WL_CONNECTED || telegramChatId.length() == 0) return false;

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  String url = "https://api.telegram.org/bot" + String(TELEGRAM_BOT_TOKEN) +
               "/sendMessage?chat_id=" + telegramChatId +
               "&text=" + urlEncode(text);
  http.setTimeout(4000);
  if (!http.begin(client, url)) return false;
  int code = http.GET();
  http.end();
  if (code == 200) {
    Serial.println("[Telegram] ส่งแจ้งเตือนสำเร็จ");
    return true;
  }
  Serial.printf("[Telegram] ส่งไม่สำเร็จ (HTTP %d)\n", code);
  return false;
}

void pollTelegramUpdates() {
  if (WiFi.status() != WL_CONNECTED) return;

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  String url = "https://api.telegram.org/bot" + String(TELEGRAM_BOT_TOKEN) + "/getUpdates?limit=1";
  if (lastTelegramUpdateId > 0) {
    url += "&offset=" + String(lastTelegramUpdateId + 1);
  }
  http.setTimeout(4000);
  if (!http.begin(client, url)) return;
  int code = http.GET();
  if (code != 200) {
    http.end();
    return;
  }
  String payload = http.getString();
  http.end();

  int updIdx = payload.indexOf("\"update_id\":");
  if (updIdx < 0) return;

  long updId = payload.substring(updIdx + 12).toInt();
  if (updId <= lastTelegramUpdateId) return;
  lastTelegramUpdateId = updId;

  int chatIdx = payload.indexOf("\"chat\":{\"id\":");
  if (chatIdx >= 0) {
    int idStart = chatIdx + 13;
    int idEnd = idStart;
    while (idEnd < (int)payload.length() && (payload[idEnd] == '-' || isDigit(payload[idEnd]))) {
      idEnd++;
    }
    String detectedId = payload.substring(idStart, idEnd);
    if (detectedId.length() > 0) {
      bool isNewChat = (telegramChatId != detectedId);
      telegramChatId = detectedId;
      Serial.println("[Telegram] ตรวจพบ Chat ID: " + telegramChatId);

      if (isNewChat || payload.indexOf("/start") >= 0 || payload.indexOf("/status") >= 0) {
        sendTelegramMessage(buildTelegramStatusText("🐟 สถานะตู้ปลาทองอัจฉริยะ"));
      }
    }
  }
}

void checkTelegramAlerts() {
  if (WiFi.status() != WL_CONNECTED || telegramChatId.length() == 0) return;

  if (!telegramStateInitialized) {
    telegramStateInitialized = true;
    lastNotifiedHeaterOn = heaterOn;
    lastTelegramReportMs = millis();
    return;
  }

  unsigned long now = millis();

  // 1) แจ้งเตือนทันทีเมื่อฮีตเตอร์เปลี่ยนสถานะ เปิด/ปิด
  if (heaterOn != lastNotifiedHeaterOn) {
    lastNotifiedHeaterOn = heaterOn;
    String title = heaterOn ? "🔥 ฮีตเตอร์เปิดทำงาน (น้ำเย็น)" : "✅ ฮีตเตอร์ปิดการทำงานแล้ว";
    sendTelegramMessage(buildTelegramStatusText(title));
  }

  // 2) รายงานสถานะปกติอัตโนมัติทุก 6 ชั่วโมง
  if (now - lastTelegramReportMs >= TELEGRAM_REPORT_INTERVAL_MS) {
    lastTelegramReportMs = now;
    sendTelegramMessage(buildTelegramStatusText("🕒 รายงานสถานะตู้ปลาประจำรอบ (ทุก 6 ชม.)"));
  }

  // 3) แจ้งเตือนค่าคุณภาพน้ำผิดปกติ (เตือนซ้ำทุก 15 นาทีหากยังผิดปกติค้างอยู่)
  if (lastTelegramAlertMs != 0 && now - lastTelegramAlertMs < TELEGRAM_ALERT_COOLDOWN_MS) return;

  String alertReasons = "";
  if (!tempSensorValid) {
    alertReasons += "- ไม่พบเซ็นเซอร์อุณหภูมิ DS18B20\n";
  } else if (currentTemp < 20.0f) {
    alertReasons += "- อุณหภูมิน้ำต่ำกว่า 20 °C\n";
  } else if (currentTemp > 28.0f) {
    alertReasons += "- อุณหภูมิน้ำสูงเกิน 28 °C\n";
  }
  if (currentPh < 6.8f || currentPh > 7.8f) {
    alertReasons += "- ค่า pH อยู่นอกช่วงปลอดภัย (6.8-7.8)\n";
  }
  if (currentTds > 400) {
    alertReasons += "- ค่า TDS สูงเกิน 400 ppm (ควรเปลี่ยนน้ำ)\n";
  }

  if (alertReasons.length() > 0) {
    lastTelegramAlertMs = now;
    sendTelegramMessage(buildTelegramStatusText("⚠️ แจ้งเตือนคุณภาพน้ำผิดปกติ\n" + alertReasons));
  }
}

// ===================== 11.6 ซิงก์ข้อมูลกับ Firebase Realtime Database =====================
void syncFirebase() {
  if (WiFi.status() != WL_CONNECTED) return;

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(3500);

  // 1) ดึงคำสั่งควบคุมฮีตเตอร์จากหน้าเว็บ (/aquarium/command.json)
  String cmdUrl = String(FIREBASE_DB_URL) + "/aquarium/command.json";
  if (http.begin(client, cmdUrl)) {
    int code = http.GET();
    if (code == 200) {
      String payload = http.getString();
      String incoming = "";
      if (payload.indexOf("\"on\"") >= 0) incoming = "on";
      else if (payload.indexOf("\"off\"") >= 0) incoming = "off";
      else if (payload.indexOf("\"auto\"") >= 0) incoming = "auto";

      if (incoming.length() > 0 && incoming != lastFirebaseCmd) {
        lastFirebaseCmd = incoming;
        if (heaterControlMode != incoming) {
          heaterControlMode = incoming;
          updateHeaterRelay();
          checkTelegramAlerts();
          Serial.println("[Firebase] รับคำสั่งฮีตเตอร์จากคลาวด์: " + heaterControlMode);
        }
      }
    }
    http.end();
  }

  server.handleClient();

  // 2) ส่งสถานะเซ็นเซอร์และอุปกรณ์ล่าสุดขึ้น Firebase (/aquarium/status.json)
  String statusUrl = String(FIREBASE_DB_URL) + "/aquarium/status.json";
  String json = "{";
  json += "\"temperature\":" + String(currentTemp, 1) + ",";
  json += "\"ph\":" + String(currentPh, 2) + ",";
  json += "\"tds\":" + String(currentTds) + ",";
  json += "\"temp_valid\":" + String(tempSensorValid ? "true" : "false") + ",";
  json += "\"heater_on\":" + String(heaterOn ? "true" : "false") + ",";
  json += "\"heater_control\":\"" + heaterControlMode + "\",";
  json += "\"air_pump_24h\":true,";
  json += "\"wifi_rssi\":" + String(WiFi.RSSI()) + ",";
  json += "\"uptime_seconds\":" + String(millis() / 1000UL) + ",";
  json += "\"ip\":\"" + WiFi.localIP().toString() + "\",";
  json += "\"server_time\":{\".sv\":\"timestamp\"}";
  json += "}";

  if (http.begin(client, statusUrl)) {
    http.addHeader("Content-Type", "application/json");
    int code = http.PUT(json);
    if (code != 200) {
      Serial.printf("[Firebase] ส่งสถานะไม่สำเร็จ (HTTP %d)\n", code);
    }
    http.end();
  }
}

// ===================== 12. SETUP & LOOP =====================
void setup() {
  Serial.begin(115200);
  delay(300);

  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);

  pinMode(HEATER_PIN, OUTPUT);
  setRelay(HEATER_PIN, false);

  ds18b20.begin();
  readAllSensors();
  updateHeaterRelay();
  recordHistoryPoint();

  if (!phAdcValid) {
    Serial.println("[WARN] Pin D23 (PH_PIN) does NOT have hardware ADC! Use ESP32 D35 or ESP32-S3 GPIO 2.");
  }
  if (!tdsAdcValid) {
    Serial.println("[WARN] Pin D21 (TDS_PIN) does NOT have hardware ADC! Use ESP32 D34 or ESP32-S3 GPIO 1.");
  }

  connectWiFi();
  wasWifiConnected = (WiFi.status() == WL_CONNECTED);

  server.on("/", HTTP_GET, handleRoot);
  server.on("/api/status", HTTP_GET, handleApiStatus);
  server.on("/api/status", HTTP_OPTIONS, handleOptions);
  server.on("/api/history", HTTP_GET, handleApiHistory);
  server.on("/api/history", HTTP_OPTIONS, handleOptions);
  server.on("/api/heater", HTTP_GET, handleApiHeater);
  server.on("/api/heater", HTTP_OPTIONS, handleOptions);
  server.on("/api/config", HTTP_GET, handleApiConfig);
  server.on("/api/config", HTTP_OPTIONS, handleOptions);
  server.begin();
  Serial.println("HTTP WebServer started on port 80");
}

void loop() {
  server.handleClient();

  unsigned long now = millis();

  if (now - lastSensorMs >= SENSOR_INTERVAL_MS) {
    lastSensorMs = now;
    readAllSensors();
    updateHeaterRelay();

    Serial.printf("[Telemetry] Temp(GPIO%d): %.1f C (%s) | pH(GPIO%d): %.2f (%s) | TDS(GPIO%d): %d ppm (%s) | Relay 1CH(GPIO%d): %s\n",
                  ONE_WIRE_BUS, currentTemp, tempSensorValid ? "OK" : "ERR",
                  PH_PIN, currentPh, phAdcValid ? "ADC_OK" : "NO_ADC",
                  TDS_PIN, currentTds, tdsAdcValid ? "ADC_OK" : "NO_ADC",
                  HEATER_PIN, heaterOn ? "ON" : "OFF");

    checkTelegramAlerts();
  }

  if (now - lastTelegramPollMs >= TELEGRAM_POLL_MS) {
    lastTelegramPollMs = now;
    pollTelegramUpdates();
  }

  if (now - lastFirebaseSyncMs >= FIREBASE_SYNC_MS) {
    lastFirebaseSyncMs = now;
    syncFirebase();
  }

  if (now - lastHistoryMs >= HISTORY_INTERVAL_MS) {
    lastHistoryMs = now;
    recordHistoryPoint();
  }

  bool wifiNow = (WiFi.status() == WL_CONNECTED);
  if (wifiNow && !wasWifiConnected) {
    wasWifiConnected = true;
    Serial.print("WiFi reconnected! IP: ");
    Serial.println(WiFi.localIP());
    MDNS.end();
    MDNS.begin(MDNS_HOST);
    server.begin();
  } else if (!wifiNow) {
    wasWifiConnected = false;
    if (now - lastWifiChkMs >= WIFI_RETRY_MS) {
      lastWifiChkMs = now;
      Serial.println("WiFi disconnected, reconnecting...");
      WiFi.reconnect();
    }
  }
}
