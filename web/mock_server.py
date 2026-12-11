#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Mock Server จำลอง ESP32-S3 WebServer สำหรับทดสอบหน้าเว็บแดชบอร์ดตู้ปลาทองอัจฉริยะ (2D Dashboard)
- เซ็นเซอร์ 3 ตัวหลัก: อุณหภูมิ (DS18B20), pH, TDS (ไม่มีเซ็นเซอร์ DO)
- อุปกรณ์ควบคุม: ฮีตเตอร์ทำความร้อน, พัดลมระบายอากาศหนีบขอบตู้, ปั๊มออกซิเจนและกรองในตัวติดข้างตู้ 24 ชม.
- ตัดระบบเติมน้ำอัตโนมัติ (ATO) และถังน้ำสำรองออกแล้ว
พอร์ตเริ่มต้น: http://localhost:8080
"""

import http.server
import socketserver
import json
import random
import time
import os
import mimetypes

mimetypes.add_type('application/javascript', '.js')

PORT = 8080
WEB_DIR = os.path.dirname(os.path.abspath(__file__))

# จำลองสถานะปัจจุบันของระบบ ESP32-S3
current_state = {
    "system": {
        "uptime_seconds": 1200,
        "wifi_rssi": -55,
        "free_heap": 182400
    },
    "sensors": {
        "temperature": 24.3,
        "ph": 7.22,
        "tds": 218
    },
    "actuators": {
        "heater": False,       # เปิดเมื่อ temp < 22.0 °C
        "cooling_fan": False,  # พัดลมหนีบขอบตู้ เปิดเมื่อ temp > 26.0 °C
        "air_pump_24h": True   # ปั๊มออกซิเจนและกรองในตัวติดข้างตู้ทำงานตลอด 24 ชม.
    },
    "status_summary": {
        "overall": "NORMAL",
        "alerts": []
    }
}

start_time = time.time()


def step_mock_telemetry():
    """อัปเดตค่าเซ็นเซอร์จำลองและตรรกะฮิสเทอรีซิสสำหรับทดสอบ Live Mode"""
    s = current_state["sensors"]
    a = current_state["actuators"]

    # แปรผันค่าเบาๆ สมจริง
    if a["heater"]:
        s["temperature"] = round(min(s["temperature"] + 0.2, 24.5), 1)
    elif a["cooling_fan"]:
        s["temperature"] = round(max(s["temperature"] - 0.2, 24.0), 1)
    else:
        s["temperature"] = round(max(19.0, min(29.0, s["temperature"] + (random.random() - 0.5) * 0.2)), 1)

    s["ph"] = round(max(6.8, min(7.7, s["ph"] + (random.random() - 0.5) * 0.04)), 2)
    s["tds"] = int(max(160, min(340, s["tds"] + random.randint(-3, 3))))

    # Hysteresis control logic
    if a["heater"] and s["temperature"] >= 24.5:
        a["heater"] = False
    elif not a["heater"] and s["temperature"] < 22.0:
        a["heater"] = True
        a["cooling_fan"] = False

    if a["cooling_fan"] and s["temperature"] <= 24.0:
        a["cooling_fan"] = False
    elif not a["cooling_fan"] and s["temperature"] > 26.0:
        a["cooling_fan"] = True
        a["heater"] = False


class SmartAquariumHandler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=WEB_DIR, **kwargs)

    def send_json(self, obj, code=200):
        payload = json.dumps(obj, ensure_ascii=False).encode('utf-8')
        self.send_response(code)
        self.send_header('Content-Type', 'application/json; charset=utf-8')
        self.send_header('Access-Control-Allow-Origin', '*')
        self.send_header('Cache-Control', 'no-store')
        self.send_header('Content-Length', str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def do_GET(self):
        # 1. API Endpoint: /api/status (เรียกทุก 2 วินาที)
        if self.path == '/api/status':
            current_state["system"]["uptime_seconds"] = int(time.time() - start_time)
            step_mock_telemetry()
            self.send_json(current_state)
            return

        # 2. API Endpoint: /api/history (สถิติย้อนหลัง 24 ชม.)
        if self.path.startswith('/api/history'):
            history_data = []
            now_t = int(time.time())
            for i in range(24, 0, -1):
                history_data.append({
                    "timestamp": now_t - i * 3600,
                    "time_str": time.strftime("%H:00", time.localtime(now_t - i * 3600)),
                    "temperature": round(24.2 + (random.random() - 0.5) * 1.4, 1),
                    "ph": round(7.24 + (random.random() - 0.5) * 0.2, 2),
                    "tds": int(215 + (random.random() - 0.5) * 30)
                })
            self.send_json({"history": history_data})
            return

        # 3. เสิร์ฟไฟล์หน้าเว็บ (index.html ฯลฯ)
        return super().do_GET()


if __name__ == '__main__':
    print("==================================================")
    print("Smart Goldfish Aquarium (2D) — Mock Web Server")
    print(f"เปิดใช้งานบน: http://localhost:{PORT}")
    print(f"โฟลเดอร์ไฟล์เว็บ: {WEB_DIR}")
    print(f"API Endpoint: http://localhost:{PORT}/api/status")
    print("==================================================")
    print("กด Ctrl + C เพื่อหยุดการทำงาน\n")

    with socketserver.TCPServer(("", PORT), SmartAquariumHandler) as httpd:
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            print("\nปิดเซิร์ฟเวอร์เรียบร้อย")
