/*
 * ============================================================================
 * โปรแกรมทดสอบรีเลย์ 1 ช่อง (Standalone 1-Channel Relay Test)
 * ============================================================================
 * การต่อสาย:
 *   - Relay IN   -> GPIO 4 (เปลี่ยนเลขขาได้ด้านล่าง เช่น 4, 5, 6 หรือ 20)
 *   - Relay VCC  -> 5V (VIN)
 *   - Relay GND  -> GND (ต่อร่วมกับบอร์ด ESP32-S3)
 *
 * วิธีใช้งาน:
 *   1. อัปโหลดโค้ดนี้ลงบอร์ด แล้วเปิด Serial Monitor ที่ Baud Rate 115200
 *   2. โค้ดจะสลับส่งสัญญาณ HIGH (3.3V) และ LOW (0V) ออกขา RELAY_PIN ทุก 2 วินาที
 *      - ถ้ารีเลย์คลิกตอนขึ้น HIGH (3.3V) -> เป็น Active-HIGH (ตั้ง RELAY_ACTIVE_LOW = false)
 *      - ถ้ารีเลย์คลิกตอนขึ้น LOW (0V)    -> เป็น Active-LOW  (ตั้ง RELAY_ACTIVE_LOW = true)
 *   3. พิมพ์คำสั่งใน Serial Monitor เพื่อค้างสัญญาณทดสอบได้:
 *      - พิมพ์ 'h' : ส่ง HIGH (3.3V) ค้างไว้
 *      - พิมพ์ 'l' : ส่ง LOW (0V) ค้างไว้
 *      - พิมพ์ 'a' : กลับสู่โหมดสลับอัตโนมัติทุก 2 วินาที
 * ============================================================================
 */

constexpr int RELAY_PIN = 4; // เปลี่ยนเลขขาตามที่ต่อจริง (เช่น 4 หรือ 20)
constexpr unsigned long TOGGLE_INTERVAL_MS = 2000;

bool autoMode  = true;
bool pinIsHigh = false;
unsigned long lastToggleMs = 0;

void sendLevel(bool high) {
  pinIsHigh = high;
  digitalWrite(RELAY_PIN, high ? HIGH : LOW);
  Serial.print("[Relay GPIO ");
  Serial.print(RELAY_PIN);
  Serial.print("] ส่งสัญญาณ: ");
  Serial.println(high ? "HIGH (3.3V)" : "LOW (0V)");
}

void setup() {
  Serial.begin(115200);
  delay(300);

  pinMode(RELAY_PIN, OUTPUT);
  sendLevel(false);

  Serial.println("\n==========================================");
  Serial.println("  ทดสอบรีเลย์ 1 ช่อง (GPIO " + String(RELAY_PIN) + ")");
  Serial.println("  พิมพ์: h = HIGH(3.3V) | l = LOW(0V) | a = Auto");
  Serial.println("==========================================");
}

void loop() {
  while (Serial.available() > 0) {
    char cmd = (char)Serial.read();
    if (cmd == 'h' || cmd == 'H') {
      autoMode = false;
      sendLevel(true);
    } else if (cmd == 'l' || cmd == 'L') {
      autoMode = false;
      sendLevel(false);
    } else if (cmd == 'a' || cmd == 'A') {
      autoMode = true;
      lastToggleMs = millis();
      Serial.println("[Mode] เปิดโหมดสลับอัตโนมัติทุก 2 วินาที");
    }
  }

  if (autoMode && millis() - lastToggleMs >= TOGGLE_INTERVAL_MS) {
    lastToggleMs = millis();
    sendLevel(!pinIsHigh);
  }
}
