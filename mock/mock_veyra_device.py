"""Mock VEYRA device: serves the same website and API as the ESP32, with a 7-day demo history.

    python mock/mock_veyra_device.py              # http://localhost:8090
    python mock/mock_veyra_device.py --port 8090 --story normal

Use it for the demo if the real wearable is not at hand, and for tests. Rules come from mock/veyra_report.py,
the same numbers the firmware uses.
"""
import argparse
import json
import os
import random
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..")
sys.path.insert(0, HERE)
import veyra_report as vr  # noqa: E402

SITE = os.path.join(ROOT, "site", "index.html")
NOT_FOUND = os.path.join(ROOT, "site", "404.html")
LOCK = threading.Lock()


class Device:
    def __init__(self, story, interval_min=60):
        self.base, last, ab, self.checkins, self.risks = vr.demo_history(interval_min=interval_min, story=story)
        self.store = vr.Store()
        self.store.last, self.store.abnormal = last, ab
        self.interval_min = interval_min
        self.wearer, self.area, self.device = "Ravi K (cattle handler)", "Ranga Reddy, Telangana", "VEYRA-01"
        if story == "normal":
            self.checkins = []

    def live(self):
        r = random.Random(int(time.time() / 5))
        return {"hr": round(r.gauss(self.base["hr"] + 6, 2), 0), "spo2": round(r.gauss(97, 0.5), 0),
                "temp": round(r.gauss(self.base["temp"] + 0.9, 0.1), 1), "level": "GREEN"}

    def state(self):
        alert = vr.screen_alert(self.store.last, self.store.abnormal, self.checkins, self.risks)
        return {"device": self.device, "wearer": self.wearer, "area": self.area, "risks": self.risks,
                "interval_min": self.interval_min, "time_ok": True, "now": int(time.time()), "live": self.live(),
                "baseline": dict(self.base, ready=True), "last20": self.store.last, "abnormal20": self.store.abnormal,
                "checkins": sorted(self.checkins, key=lambda c: -c["t"])[:5], "alert": alert,
                "wifi": {"mode": "mock", "ip": "localhost"},
                "sensors": {"oled": True, "tmp117": True, "bme688": True, "max30102": True, "mpu6500": True,
                            "microsd": True, "littlefs": True, "gps_uart_configured": True, "gps_fix": True,
                            "lte_uart_configured": True, "ecg_input_configured": True, "ecg_leads_connected": True,
                            "gsr_input_configured": True},
                "telemetry": self.telemetry()}

    def telemetry(self):
        # same keys as the firmware's /api/state "telemetry" object
        r = random.Random(int(time.time() / 5))
        g = lambda m, s, d: round(r.gauss(m, s), d)
        return {"ecg_adc": int(g(2050, 180, 0)), "ecg_leads_off": False, "gsr_adc": int(g(1420, 40, 0)),
                "accel_x_mps2": g(0.4, 0.05, 3), "accel_y_mps2": g(-0.3, 0.05, 3), "accel_z_mps2": g(9.81, 0.05, 3),
                "gyro_x_rad_s": g(0, 0.02, 3), "gyro_y_rad_s": g(0, 0.02, 3), "gyro_z_rad_s": g(0, 0.02, 3),
                "environment_temp_c": g(31.5, 0.1, 2), "humidity_pct": g(42, 0.5, 1), "pressure_hpa": g(944.5, 0.2, 1),
                "gas_kohm": g(310, 5, 2), "gps_valid": True, "gps_lat": 17.385044, "gps_lon": 78.486671,
                "gps_satellites": 8, "gps_hdop": 1.1}


class H(BaseHTTPRequestHandler):
    dev = None

    def _send(self, code, body, ctype="application/json"):
        b = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(b)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(b)

    def do_GET(self):
        if self.path in ("/", "/index.html"):
            return self._send(200, open(SITE, "rb").read(), "text/html; charset=utf-8")
        if self.path == "/api/state":
            with LOCK:
                return self._send(200, self.dev.state())
        if self.path == "/robots.txt":                  # same as the wearable: private, no search engines
            return self._send(200, b"User-agent: *\nDisallow: /\n", "text/plain")
        if self.path.startswith("/api/"):
            return self._send(404, {"error": "not found"})
        self._send(404, open(NOT_FOUND, "rb").read(), "text/html; charset=utf-8")

    def do_POST(self):
        n = int(self.headers.get("Content-Length") or 0)
        try:
            body = json.loads(self.rfile.read(n) or b"{}")
        except ValueError:
            return self._send(400, {"error": "bad json"})
        d = self.dev
        with LOCK:
            if self.path == "/api/checkin":
                sym = [k for k in body.get("symptoms", []) if k in vr.SYMPTOMS]
                d.checkins = ([{"t": int(time.time()), "symptoms": sym, "days": int(body.get("days") or 0)}] + d.checkins)[:5]
            elif self.path == "/api/profile":
                d.wearer = str(body.get("wearer", d.wearer))[:40]
                d.area = str(body.get("area", d.area))[:40]
                d.risks = [k for k in body.get("risks", []) if k in vr.RISKS]
            elif self.path == "/api/time":
                return self._send(200, {"ok": True})
            else:
                return self._send(404, {"error": "not found"})
            return self._send(200, d.state())

    def log_message(self, *a):
        pass


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8090)
    ap.add_argument("--story", default="cattle_fever", choices=["cattle_fever", "normal"])
    a = ap.parse_args()
    H.dev = Device(a.story)
    print(f"mock VEYRA device on http://localhost:{a.port}  (story: {a.story})")
    ThreadingHTTPServer(("0.0.0.0", a.port), H).serve_forever()
