/*
  VEYRA Health  -  wearable firmware (ESP32-S3), Team Tech_Forge
  ===============================================================
  VEYRA is a stand-alone early-warning wearable for people at high risk of hydatid disease (cattle, sheep and goat
  handlers, slaughterhouse workers, families with dogs, people in endemic areas). It needs no internet, no server
  and no other device.

   1. Reads pulse + SpO2 (MAX30102, Maxim algorithm, 25 samples/s), skin temperature (TMP117), falls (MPU6500),
      sweating (GSR), ECG leads (AD8232), environment (BME688) and GPS.
   2. Learns THIS wearer's normal (baseline only from normal readings) and raises GREEN / AMBER / RED on the spot:
      RED or SOS = buzzer + LED + SMS with a GPS link through the A7670C (if ALERT_PHONE is set). Logs to microSD.
   3. Keeps the wearer's LAST 20 readings and 20 MOST ABNORMAL readings (one reading = average over READING_MIN
      minutes, scored against the wearer's own normal), the symptom check-ins and risk answers, in flash (LittleFS).
   4. Hosts its own website "VEYRA Health": join the Wi-Fi hotspot VEYRA-01 (password below) and open
      http://192.168.4.1 (or http://veyra.local). The site shows the readings, takes the check-in, says
      "see a doctor" when warning signs appear, and downloads the report PDF that the wearer takes to the doctor.
      Rules: veyra_logic.h (checked against mock/veyra_report.py by tools/test_veyra_logic.py).
      Site: site/index.html -> python tools/build_veyra_site.py -> firmware/veyra/veyra_site.h.

  Board: ESP32-S3, Arduino core 3.x (uses ledcAttach / ledcWriteTone). Partition scheme with a SPIFFS/LittleFS
  part (e.g. "8M with spiffs" or "Default 4MB with spiffs").
  Libraries (Library Manager): Adafruit SSD1306 + GFX, Adafruit TMP117, Adafruit BME680, SparkFun MAX3010x,
  TinyGPSPlus, ArduinoJson 7.
  Hobby sensors, not a medical device. Thresholds are prototype values, not clinical ones.
*/
#include <Wire.h>
#include <SPI.h>
#include <SD.h>
#include <WiFi.h>
#include <ArduinoJson.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Adafruit_TMP117.h>
#include <Adafruit_BME680.h>
#include <MAX30105.h>
#include "spo2_algorithm.h"
#include <TinyGPSPlus.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <LittleFS.h>
#include <time.h>
#include <sys/time.h>
#include "veyra_logic.h"     // warning rules (same as mock/veyra_report.py)
#include "veyra_site.h"
// Shown for any wrong link on the wearable's website (kept tiny, plain HTML)
static const char VEYRA_404_HTML[] =
  "<!doctype html><html lang=en><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
  "<title>Page not found - VEYRA</title><body style='margin:0;min-height:100vh;display:grid;place-items:center;"
  "text-align:center;font-family:system-ui,sans-serif;background:#F3EBDD;color:#141518;padding:24px'>"
  "<main><p style='font:700 64px/1 Georgia,serif;margin:0'>404</p><h1 style='font-size:20px'>This page is not on your VEYRA</h1>"
  "<p>The link may be old or typed wrong. Your readings are safe.</p>"
  "<p><a href='/' style='display:inline-block;background:#000;color:#fff;padding:12px 22px;border-radius:8px;"
  "text-decoration:none'>Back to my readings</a></p></main></body></html>";      // the VEYRA Health website, gzipped

// ================= SETTINGS: CHANGE THESE =================
const char* ALERT_PHONE = "";                  // e.g. "+91XXXXXXXXXX" for SMS on RED / SOS; "" = no SMS
const char* DEVICE_ID   = "VEYRA-01";          // also the name of the device's own Wi-Fi hotspot (change for a 2nd device)
const char* AP_PASS     = "veyra1234";         // hotspot password (8+ characters)
const int   READING_MIN = 60;                  // one stored reading per hour; set 1 for the demo

// ================= PIN CONFIGURATION (Round 1 board) =================
#define SDA_PIN 8
#define SCL_PIN 9
#define GSR_PIN 1
#define ECG_PIN 4
#define LO_PLUS 5
#define LO_MINUS 6
#define LED_PIN 39
#define BUZZER_PIN 38
#define BUTTON_PIN 40
#define GPS_RX 15
#define GPS_TX 16
#define LTE_RX 17
#define LTE_TX 18
#define SD_CS 10
#define SD_SCK 12
#define SD_MOSI 11
#define SD_MISO 13

// ================= OBJECTS =================
Adafruit_SSD1306 display(128, 64, &Wire, -1);
Adafruit_TMP117 tmp117;
Adafruit_BME680 bme;
MAX30105 particleSensor;
HardwareSerial gpsSerial(1);
HardwareSerial modem(2);
TinyGPSPlus gps;
SPIClass sdSPI(FSPI);
WebServer web(80);

bool oledOK = false, tmpOK = false, bmeOK = false, maxOK = false, mpuOK = false, sdOK = false;

// ================= LIVE ALARM THRESHOLDS (prototype values) =================
struct Thresholds {
  int   sample_s = 5;                                        // one live check every 5 s
  float spo2_low = 92, spo2_drop = 4, hr_high = 120, hr_rise_pct = 30, hr_low = 45, temp_rise = 1.0;
  int   sustain = 3;                                         // 3 checks in a row before AMBER / RED
} P;

// ================= LIVE VALUES =================
float hr = NAN, spo2 = NAN, skinTemp = NAN;
float bmeTemp = NAN, humidity = NAN, pressure = NAN, gasK = NAN;
int   gsrValue = 0, ecgValue = 0;
bool  leadsOff = true, fingerOn = false;
float ax = 0, ay = 0, az = 0, gx = 0, gy = 0, gz = 0;
volatile bool fallFlag = false, sosFlag = false;
String level = "GREEN";
int   alarmStreak = 0;
String lastWhy = "";

// ================= STAGE 0 STATE (VEYRA Health) =================
vl::Store store;
vl::Checkin checkins[5]; int nCk = 0;           // newest first
uint8_t risks = 0;
String wearer = "", area = "";
vl::Alert sAlert;
double accHR = 0, accSp = 0, accT = 0; int nHR = 0, nSp = 0, nT = 0; bool accSos = false, accFall = false;
bool fsOK = false;


// ================= BASELINE (this patient's normal) =================
struct Baseline {
  float mu = 0, var = 1; int n = 0;
  bool ready() const { return n >= 12; }
  float sd() const { return sqrtf(var > 1e-6f ? var : 1e-6f); }
  float z(float x) const { return ready() ? (x - mu) / sd() : 0; }
  void update(float x) {
    float a = n < 12 ? 1.0f / (n + 1) : 0.02f;
    float d = x - mu; mu += a * d; var = (1 - a) * (var + a * d * d); n++;
  }
  void reset() { mu = 0; var = 1; n = 0; }
} bHR, bSpO2, bTemp;

// ================= MPU6500 (Round 1 code) =================
#define MPU_ADDR 0x68
void writeMPU(uint8_t reg, uint8_t value) {
  Wire.beginTransmission(MPU_ADDR); Wire.write(reg); Wire.write(value); Wire.endTransmission();
}
bool readMPU(uint8_t reg, uint8_t* data, uint8_t len) {
  Wire.beginTransmission(MPU_ADDR); Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)MPU_ADDR, len) != len) return false;
  for (int i = 0; i < len; i++) data[i] = Wire.read();
  return true;
}
int16_t read16(uint8_t* d, int i) { return (int16_t)((d[i] << 8) | d[i + 1]); }
void initMPU() {
  uint8_t id = 0;
  if (!readMPU(0x75, &id, 1)) return;
  if (id != 0x70 && id != 0x68 && id != 0x71) return;
  writeMPU(0x6B, 0x01); delay(100);
  writeMPU(0x1A, 0x03); writeMPU(0x19, 0x09); writeMPU(0x1B, 0x08); writeMPU(0x1C, 0x10);   // ±8 g, ±500 °/s
  mpuOK = true;
}
void readMPUData() {
  uint8_t d[14];
  if (!readMPU(0x3B, d, 14)) return;
  ax = read16(d, 0) / 4096.0 * 9.80665; ay = read16(d, 2) / 4096.0 * 9.80665; az = read16(d, 4) / 4096.0 * 9.80665;
  const float R = 0.01745329252;
  gx = read16(d, 8) / 65.5 * R; gy = read16(d, 10) / 65.5 * R; gz = read16(d, 12) / 65.5 * R;
}
// Fall = a hard impact (> 2.5 g) followed within 2 s by lying still (|a| close to 1 g, little rotation)
void checkFall() {
  static unsigned long impactAt = 0;
  float g = sqrtf(ax * ax + ay * ay + az * az) / 9.80665f;
  float rot = fabsf(gx) + fabsf(gy) + fabsf(gz);
  if (g > 2.5f) impactAt = millis();
  if (impactAt && millis() - impactAt > 1000 && millis() - impactAt < 2500 && fabsf(g - 1.0f) < 0.25f && rot < 0.6f) {
    fallFlag = true; impactAt = 0;
  }
  if (impactAt && millis() - impactAt >= 2500) impactAt = 0;
}

// ================= MAX30102: pulse + SpO2 (Maxim algorithm, 100-sample window at 25 Hz) =================
const int32_t BUF = 100;
uint32_t irBuf[BUF], redBuf[BUF];
int32_t bufCount = 0, newSamples = 0;
float hrHist[4] = {0}; int hrIdx = 0, hrN = 0;
void readMAX30102() {
  if (!maxOK) return;
  particleSensor.check();
  while (particleSensor.available()) {
    uint32_t red = particleSensor.getFIFORed(), ir = particleSensor.getFIFOIR();
    particleSensor.nextSample();
    if (bufCount < BUF) { redBuf[bufCount] = red; irBuf[bufCount] = ir; bufCount++; }
    else {                                       // slide the window by one sample
      memmove(redBuf, redBuf + 1, (BUF - 1) * sizeof(uint32_t)); memmove(irBuf, irBuf + 1, (BUF - 1) * sizeof(uint32_t));
      redBuf[BUF - 1] = red; irBuf[BUF - 1] = ir;
    }
    newSamples++;
    fingerOn = ir > 50000;
  }
  if (!fingerOn) { hr = NAN; spo2 = NAN; hrN = 0; return; }
  if (bufCount == BUF && newSamples >= 25) {     // recompute once a second
    newSamples = 0;
    int32_t s, h; int8_t sValid, hValid;
    maxim_heart_rate_and_oxygen_saturation(irBuf, BUF, redBuf, &s, &sValid, &h, &hValid);
    if (hValid && h > 30 && h < 220) {
      hrHist[hrIdx] = h; hrIdx = (hrIdx + 1) % 4; if (hrN < 4) hrN++;
      float t = 0; for (int i = 0; i < hrN; i++) t += hrHist[i]; hr = t / hrN;
    }
    if (sValid && s > 70 && s <= 100) spo2 = s;
  }
}

// ================= OTHER SENSORS =================
void readSlowSensors() {
  gsrValue = analogRead(GSR_PIN);
  ecgValue = analogRead(ECG_PIN);
  leadsOff = digitalRead(LO_PLUS) || digitalRead(LO_MINUS);
  if (tmpOK) { sensors_event_t e; tmp117.getEvent(&e); skinTemp = e.temperature; }
  if (bmeOK && bme.performReading()) {
    bmeTemp = bme.temperature; humidity = bme.humidity; pressure = bme.pressure / 100.0; gasK = bme.gas_resistance / 1000.0;
  }
}
void readGPS() { while (gpsSerial.available()) gps.encode(gpsSerial.read()); }
bool gpsFixValid() { return gps.location.isValid() && gps.location.age() < 10000UL; }

// ================= A7670C: SMS =================
void readLTE() { while (modem.available()) Serial.write(modem.read()); }
void sendSMS(const String& text) {
  if (strlen(ALERT_PHONE) == 0) return;
  modem.println("AT+CMGF=1"); delay(300);
  modem.print("AT+CMGS=\""); modem.print(ALERT_PHONE); modem.println("\""); delay(300);
  modem.print(text); modem.write(26); delay(500);              // Ctrl+Z sends
}
String mapsLink() {
  if (!gpsFixValid()) return "GPS: no recent fix";
  return "https://maps.google.com/?q=" + String(gps.location.lat(), 6) + "," + String(gps.location.lng(), 6);
}

// ================= LIVE CHECK (GREEN / AMBER / RED) =================
void evaluate() {
  String why = "";
  bool alarming = false;
  if (!isnan(spo2) && spo2 < P.spo2_low) { why += "SpO2 " + String(spo2, 0) + "% low; "; alarming = true; }
  if (!isnan(spo2) && bSpO2.ready() && bSpO2.mu - spo2 >= P.spo2_drop) { why += "SpO2 down from normal; "; alarming = true; }
  if (!isnan(hr) && hr > P.hr_high) { why += "pulse " + String(hr, 0) + " high; "; alarming = true; }
  if (!isnan(hr) && hr < P.hr_low) { why += "pulse " + String(hr, 0) + " low; "; alarming = true; }
  if (!isnan(hr) && bHR.ready() && hr > bHR.mu * (1 + P.hr_rise_pct / 100.0)) { why += "pulse up from normal; "; alarming = true; }
  if (!isnan(skinTemp) && bTemp.ready() && skinTemp - bTemp.mu >= P.temp_rise) { why += "skin temp up; "; alarming = true; }
  bool pattern = !isnan(hr) && !isnan(spo2) && bHR.ready() && bSpO2.ready()
                 && bHR.z(hr) > 2 && hr >= bHR.mu * 1.2 && bSpO2.z(spo2) < -2 && bSpO2.mu - spo2 >= 3;
  if (pattern) why = "PULSE UP + O2 DOWN (allergic reaction?); " + why;

  alarmStreak = alarming ? alarmStreak + 1 : 0;
  bool sustained = alarmStreak >= P.sustain;
  String prev = level;
  if (sosFlag || fallFlag || (sustained && pattern)) level = "RED";
  else if (sustained) level = "AMBER";
  else level = "GREEN";
  if (sosFlag) why = "SOS button; " + why;
  if (fallFlag) why = "fall detected; " + why;
  lastWhy = why;

  if (!alarming) {                                // learn only from normal readings, refuse slow drift
    if (!isnan(hr) && fabsf(bHR.z(hr)) < 2.5f) bHR.update(hr);
    if (!isnan(spo2) && fabsf(bSpO2.z(spo2)) < 2.5f) bSpO2.update(spo2);
    if (!isnan(skinTemp) && skinTemp > 25 && fabsf(bTemp.z(skinTemp)) < 2.5f) bTemp.update(skinTemp);
  }

  static unsigned long lastSMS = 0;
  if (level == "RED" && (prev != "RED" || sosFlag) && (lastSMS == 0 || millis() - lastSMS > 600000UL)) {
    lastSMS = millis();
    sendSMS(String("VEYRA ALERT ") + DEVICE_ID + (wearer.length() ? " (" + wearer + ")" : String("")) + ": " + why + mapsLink());
  }
}

// ================= SD LOG =================
void logToSD() {
  if (!sdOK) return;
  bool needsHeader = !SD.exists("/veyra_log.csv");
  if (!needsHeader) {
    File existing = SD.open("/veyra_log.csv", FILE_READ);
    needsHeader = !existing || existing.size() == 0;
    if (existing) existing.close();
  }
  File f = SD.open("/veyra_log.csv", FILE_APPEND);
  if (!f) return;
  if (needsHeader) f.println("millis,epoch,heart_rate_bpm,spo2_pct,skin_temp_c,gsr_adc,ecg_adc,ecg_leads_off,accel_x_mps2,accel_y_mps2,accel_z_mps2,gyro_x_rad_s,gyro_y_rad_s,gyro_z_rad_s,bme_temp_c,humidity_pct,pressure_hpa,gas_kohm,gps_valid,gps_lat,gps_lon,gps_satellites,gps_hdop,alert_level");
  f.printf("%lu,%lu,%.2f,%.2f,%.2f,%d,%d,%d,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.2f,%.2f,%.2f,%.2f,%d,%.6f,%.6f,%u,%.2f,%s\n",
    millis(), (unsigned long)time(nullptr), hr, spo2, skinTemp, gsrValue, ecgValue, leadsOff ? 1 : 0,
    ax, ay, az, gx, gy, gz, bmeTemp, humidity, pressure, gasK,
    gpsFixValid() ? 1 : 0,
    gpsFixValid() ? gps.location.lat() : 0.0,
    gpsFixValid() ? gps.location.lng() : 0.0,
    gps.satellites.isValid() ? gps.satellites.value() : 0,
    gps.hdop.isValid() ? gps.hdop.hdop() : 0.0, level.c_str());
  f.close();
}

// ================= LED, BUZZER, SOS BUTTON =================
void updateOutputs() {
  static unsigned long pressedAt = 0;
  bool pressed = digitalRead(BUTTON_PIN) == LOW;
  if (pressed && !pressedAt) pressedAt = millis();
  if (!pressed) pressedAt = 0;
  if (pressedAt && millis() - pressedAt > 1500) { sosFlag = true; pressedAt = 0; }   // hold 1.5 s = SOS

  unsigned long t = millis();
  if (level == "RED") {                           // fast beeping
    bool on = (t / 250) % 2;
    digitalWrite(LED_PIN, on); ledcWriteTone(BUZZER_PIN, on ? 2600 : 0);
  } else if (level == "AMBER") {                  // short chirp every 3 s
    bool on = (t % 3000) < 120;
    digitalWrite(LED_PIN, (t / 500) % 2); ledcWriteTone(BUZZER_PIN, on ? 2000 : 0);
  } else {                                        // heartbeat blink, silent
    digitalWrite(LED_PIN, (t % 2000) < 150); ledcWriteTone(BUZZER_PIN, 0);
  }
}

// ================= OLED =================
void drawScreen() {
  static byte page = 0;
  static unsigned long last = 0;
  if (!oledOK || millis() - last < 2000) return;
  last = millis();
  display.clearDisplay(); display.setTextColor(SSD1306_WHITE); display.setCursor(0, 0);
  if (level != "GREEN" || sAlert.level) page = 0; else page = (page + 1) % 3;
  if (page == 0) {                                // early warning for the wearer
    display.setTextSize(1); display.println(level == "GREEN" ? "VEYRA Health" : ("VEYRA Health  " + level).c_str());
    display.setTextSize(2); display.println(sAlert.level == vl::URGENT ? "URGENT" : sAlert.level == vl::SEE_DOCTOR ? "SEE DOC" : "OK");
    display.setTextSize(1);
    display.println(sAlert.level ? "See a doctor: report" : "No warning signs");
    display.printf("WiFi %s\n", DEVICE_ID);
    display.println(WiFi.softAPIP().toString());
  } else if (page == 1) {
    display.setTextSize(1); display.println("VITALS");
    display.setTextSize(2);
    if (fingerOn && !isnan(hr)) display.printf("%3.0f bpm\n", hr); else display.println("-- bpm");
    if (fingerOn && !isnan(spo2)) display.printf("%3.0f %%O2\n", spo2); else display.println("-- %O2");
    display.setTextSize(1); display.printf("Skin %.1f C  GSR %d\n", skinTemp, gsrValue);
  } else {
    display.setTextSize(1); display.println("STATUS");
    display.printf("Hotspot %s\n", DEVICE_ID);
    display.printf("Phones  %d  %s\n", WiFi.softAPgetStationNum(), fsOK ? "flash ok" : "flash --");
    display.printf("GPS  %d sats\n", gps.satellites.isValid() ? (int)gps.satellites.value() : 0);
    display.printf("SD   %s  ECG %s\n", sdOK ? "ok" : "--", leadsOff ? "off" : "on");
    display.printf("Env  %.1fC %.0f%%\n", bmeTemp, humidity);
  }
  display.display();
}

// ================= VEYRA Health (store, alert, website) =================

uint32_t nowT() { time_t t = time(nullptr); return t > 1700000000 ? (uint32_t)t : 0; }

uint32_t epochFromCivil(int y, int m, int d, int hh, int mm, int ss) {   // UTC, no timezone library needed
  y -= m <= 2; int era = (y >= 0 ? y : y - 399) / 400; unsigned yoe = (unsigned)(y - era * 400);
  unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1; unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  long days = era * 146097L + (long)doe - 719468L;
  return (uint32_t)(days * 86400L + hh * 3600L + mm * 60L + ss);
}
void setClock(uint32_t t) { struct timeval tv = {(time_t)t, 0}; settimeofday(&tv, nullptr); }
void clockFromGPS() {
  if (nowT() || !gps.date.isValid() || !gps.time.isValid() || gps.date.year() < 2025) return;
  setClock(epochFromCivil(gps.date.year(), gps.date.month(), gps.date.day(), gps.time.hour(), gps.time.minute(), gps.time.second()));
}

void saveAll() {
  if (!fsOK) return;
  File f = LittleFS.open("/veyra.bin", "w");
  if (!f) return;
  uint8_t ver = 1; f.write(&ver, 1);
  f.write(&store.nLast, 1); f.write((uint8_t*)store.last, sizeof(vl::Reading) * store.nLast);
  f.write(&store.nAb, 1); f.write((uint8_t*)store.ab, sizeof(vl::Reading) * store.nAb);
  uint8_t nc = nCk; f.write(&nc, 1); f.write((uint8_t*)checkins, sizeof(vl::Checkin) * nCk);
  f.write(&risks, 1);
  f.print(wearer); f.print('\n'); f.print(area); f.print('\n');
  f.close();
}
void loadAll() {
  if (!fsOK || !LittleFS.exists("/veyra.bin")) return;
  File f = LittleFS.open("/veyra.bin", "r");
  if (!f) return;
  uint8_t ver = 0; f.read(&ver, 1);
  if (ver != 1) { f.close(); return; }
  f.read(&store.nLast, 1); if (store.nLast > vl::N) store.nLast = vl::N;
  f.read((uint8_t*)store.last, sizeof(vl::Reading) * store.nLast);
  f.read(&store.nAb, 1); if (store.nAb > vl::N) store.nAb = vl::N;
  f.read((uint8_t*)store.ab, sizeof(vl::Reading) * store.nAb);
  uint8_t nc = 0; f.read(&nc, 1); nCk = nc > 5 ? 5 : nc;
  f.read((uint8_t*)checkins, sizeof(vl::Checkin) * nCk);
  f.read(&risks, 1);
  wearer = f.readStringUntil('\n'); wearer.trim();
  area = f.readStringUntil('\n'); area.trim();
  f.close();
}

void refreshAlert() {
  uint32_t now = nowT();
  if (!now && store.nLast) now = store.last[store.nLast - 1].t;
  uint8_t before = sAlert.level;
  vl::screen(store, checkins, nCk, risks, now, sAlert);
  if (sAlert.level > before) {                    // new warning: two short chirps
    for (int i = 0; i < 2; i++) { ledcWriteTone(BUZZER_PIN, 1800); delay(120); ledcWriteTone(BUZZER_PIN, 0); delay(120); }
  }
}

void accumulate() {                               // every sample: average into the next stored reading
  if (fingerOn && !isnan(hr)) { accHR += hr; nHR++; }
  if (fingerOn && !isnan(spo2)) { accSp += spo2; nSp++; }
  if (!isnan(skinTemp) && skinTemp > 25) { accT += skinTemp; nT++; }
  if (sosFlag) accSos = true;
  if (fallFlag) accFall = true;
}

void takeReading() {
  vl::Reading r;
  r.t = nowT();
  r.hr = nHR ? roundf(accHR / nHR * 10) / 10 : NAN;
  r.spo2 = nSp ? roundf(accSp / nSp * 10) / 10 : NAN;
  r.temp = nT ? roundf(accT / nT * 100) / 100 : NAN;
  vl::Base b;
  if (bHR.ready()) b.hr = roundf(bHR.mu * 10) / 10;
  if (bSpO2.ready()) b.spo2 = roundf(bSpO2.mu * 10) / 10;
  if (bTemp.ready()) b.temp = roundf(bTemp.mu * 100) / 100;
  vl::score(r, b, accSos, accFall);
  if (!isnan(r.hr) || !isnan(r.spo2) || !isnan(r.temp) || accSos || accFall) {
    store.add(r);
    saveAll();
    refreshAlert();
    Serial.printf("reading t=%u score %d %s | alert %s\n", (unsigned)r.t, r.score, r.why, vl::LEVEL_KEY[sAlert.level]);
  }
  accHR = accSp = accT = 0; nHR = nSp = nT = 0; accSos = accFall = false;
}

void addNumJ(JsonObject o, const char* k, float v, int dec) {
  if (isnan(v)) o[k] = nullptr; else o[k] = roundf(v * powf(10, dec)) / powf(10, dec);
}
void readingJson(JsonObject o, const vl::Reading& r) {
  o["t"] = r.t; addNumJ(o, "hr", r.hr, 1); addNumJ(o, "spo2", r.spo2, 1); addNumJ(o, "temp", r.temp, 2); addNumJ(o, "rise", r.rise, 2);
  o["score"] = r.score;
  JsonArray f = o["flags"].to<JsonArray>();
  for (int i = 0; i < 9; i++) if (r.flags & (1 << i)) f.add(vl::FLAG_KEY[i]);
  o["why"] = r.why;
}
void sendState() {
  JsonDocument d;
  d["device"] = DEVICE_ID; d["wearer"] = wearer; d["area"] = area; d["interval_min"] = READING_MIN;
  JsonArray rk = d["risks"].to<JsonArray>();
  for (int i = 0; i < 6; i++) if (risks & (1 << i)) rk.add(vl::RISK_KEY[i]);
  d["time_ok"] = nowT() != 0; d["now"] = nowT();
  JsonObject lv = d["live"].to<JsonObject>();
  addNumJ(lv, "hr", fingerOn ? hr : NAN, 0); addNumJ(lv, "spo2", fingerOn ? spo2 : NAN, 0); addNumJ(lv, "temp", skinTemp, 1);
  lv["level"] = level;
  JsonObject sn = d["sensors"].to<JsonObject>();
  sn["oled"] = oledOK; sn["tmp117"] = tmpOK; sn["bme688"] = bmeOK;
  sn["max30102"] = maxOK; sn["mpu6500"] = mpuOK; sn["microsd"] = sdOK; sn["littlefs"] = fsOK;
  sn["gps_uart_configured"] = true; sn["gps_fix"] = gpsFixValid();
  sn["lte_uart_configured"] = true; // UART is configured; modem registration is not verified by this firmware.
  sn["ecg_input_configured"] = true; sn["ecg_leads_connected"] = !leadsOff;
  sn["gsr_input_configured"] = true;
  JsonObject tl = d["telemetry"].to<JsonObject>();
  tl["ecg_adc"] = ecgValue; tl["ecg_leads_off"] = leadsOff; tl["gsr_adc"] = gsrValue;
  addNumJ(tl, "accel_x_mps2", ax, 3); addNumJ(tl, "accel_y_mps2", ay, 3); addNumJ(tl, "accel_z_mps2", az, 3);
  addNumJ(tl, "gyro_x_rad_s", gx, 3); addNumJ(tl, "gyro_y_rad_s", gy, 3); addNumJ(tl, "gyro_z_rad_s", gz, 3);
  addNumJ(tl, "environment_temp_c", bmeTemp, 2); addNumJ(tl, "humidity_pct", humidity, 1);
  addNumJ(tl, "pressure_hpa", pressure, 1); addNumJ(tl, "gas_kohm", gasK, 2);
  tl["gps_valid"] = gpsFixValid();
  if (gpsFixValid()) { addNumJ(tl, "gps_lat", gps.location.lat(), 6); addNumJ(tl, "gps_lon", gps.location.lng(), 6); }
  else { tl["gps_lat"] = nullptr; tl["gps_lon"] = nullptr; }
  tl["gps_satellites"] = gps.satellites.isValid() ? gps.satellites.value() : 0;
  addNumJ(tl, "gps_hdop", gps.hdop.isValid() ? gps.hdop.hdop() : NAN, 2);
  JsonObject b = d["baseline"].to<JsonObject>();
  addNumJ(b, "hr", bHR.ready() ? bHR.mu : NAN, 1); addNumJ(b, "spo2", bSpO2.ready() ? bSpO2.mu : NAN, 1);
  addNumJ(b, "temp", bTemp.ready() ? bTemp.mu : NAN, 2); b["ready"] = bHR.ready() && bTemp.ready();
  JsonArray la = d["last20"].to<JsonArray>();
  for (int i = 0; i < store.nLast; i++) readingJson(la.add<JsonObject>(), store.last[i]);
  JsonArray ab = d["abnormal20"].to<JsonArray>();
  for (int i = 0; i < store.nAb; i++) readingJson(ab.add<JsonObject>(), store.ab[i]);
  JsonArray ck = d["checkins"].to<JsonArray>();
  for (int i = 0; i < nCk; i++) {
    JsonObject c = ck.add<JsonObject>(); c["t"] = checkins[i].t; c["days"] = checkins[i].days;
    JsonArray sy = c["symptoms"].to<JsonArray>();
    for (int k = 0; k < 8; k++) if (checkins[i].sym & (1 << k)) sy.add(vl::SYM_KEY[k]);
  }
  JsonObject al = d["alert"].to<JsonObject>();
  al["level"] = vl::LEVEL_KEY[sAlert.level]; al["advice"] = sAlert.advice;
  JsonArray rs = al["reasons"].to<JsonArray>();
  for (int i = 0; i < sAlert.n; i++) rs.add(sAlert.reasons[i]);
  JsonObject w = d["wifi"].to<JsonObject>();
  w["mode"] = "hotspot"; w["ip"] = WiFi.softAPIP().toString();
  String out; serializeJson(d, out);
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "application/json", out);
}
bool bodyJson(JsonDocument& d) {
  if (deserializeJson(d, web.arg("plain"))) { web.send(400, "application/json", "{\"error\":\"bad json\"}"); return false; }
  return true;
}
uint8_t bits(JsonArray a, const char* const* keys, int n) {
  uint8_t m = 0;
  for (JsonVariant v : a) {
    const char* s = v.as<const char*>(); if (!s) continue;
    for (int i = 0; i < n; i++) if (!strcmp(s, keys[i])) m |= 1 << i;
  }
  return m;
}
void setupWeb() {
  web.on("/", HTTP_GET, []() {
    web.sendHeader("Content-Encoding", "gzip");
    web.send_P(200, "text/html; charset=utf-8", (const char*)VEYRA_SITE_GZ, VEYRA_SITE_GZ_LEN);
  });
  web.on("/api/state", HTTP_GET, sendState);
  web.on("/api/checkin", HTTP_POST, []() {
    JsonDocument d; if (!bodyJson(d)) return;
    if (nCk == 5) nCk = 4;
    memmove(&checkins[1], &checkins[0], sizeof(vl::Checkin) * nCk);
    checkins[0].t = nowT(); checkins[0].sym = bits(d["symptoms"].as<JsonArray>(), vl::SYM_KEY, 8);
    checkins[0].days = d["days"] | 0; nCk++;
    saveAll(); refreshAlert(); sendState();
  });
  web.on("/api/profile", HTTP_POST, []() {
    JsonDocument d; if (!bodyJson(d)) return;
    wearer = String((const char*)(d["wearer"] | "")).substring(0, 40);
    area = String((const char*)(d["area"] | "")).substring(0, 40);
    risks = bits(d["risks"].as<JsonArray>(), vl::RISK_KEY, 6);
    saveAll(); refreshAlert(); sendState();
  });
  web.on("/api/time", HTTP_POST, []() {             // the phone sets the clock if GPS has not
    JsonDocument d; if (!bodyJson(d)) return;
    uint32_t t = d["t"] | 0;
    if (!nowT() && t > 1700000000) setClock(t);
    web.send(200, "application/json", "{\"ok\":true}");
  });
  web.on("/robots.txt", HTTP_GET, []() {           // the wearable's own site is private: no search engines
    web.send(200, "text/plain", "User-agent: *\nDisallow: /\n");
  });
  web.onNotFound([]() {                             // API: JSON error. Any other wrong link: a small 404 page.
    if (web.uri().startsWith("/api/")) { web.send(404, "application/json", "{\"error\":\"not found\"}"); return; }
    web.send(404, "text/html", VEYRA_404_HTML);
  });
  web.begin();
}

// ================= SETUP =================
void setup() {
  Serial.begin(115200);
  delay(800);
  Serial.println("\nVEYRA Health starting");
  pinMode(LED_PIN, OUTPUT); pinMode(BUTTON_PIN, INPUT_PULLUP); pinMode(LO_PLUS, INPUT); pinMode(LO_MINUS, INPUT);
  pinMode(GSR_PIN, INPUT); pinMode(ECG_PIN, INPUT);
  ledcAttach(BUZZER_PIN, 2000, 8);
  analogReadResolution(12);

  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(100000);
  oledOK = display.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  if (oledOK) { display.clearDisplay(); display.setTextColor(SSD1306_WHITE); display.setCursor(0, 0); display.println("VEYRA Health"); display.println("starting..."); display.display(); }

  tmpOK = tmp117.begin(0x48, &Wire);
  bmeOK = bme.begin(0x77, true) || bme.begin(0x76, true);
  if (bmeOK) {
    bme.setTemperatureOversampling(BME680_OS_8X); bme.setHumidityOversampling(BME680_OS_2X);
    bme.setPressureOversampling(BME680_OS_4X); bme.setIIRFilterSize(BME680_FILTER_SIZE_3); bme.setGasHeater(320, 150);
  }
  maxOK = particleSensor.begin(Wire, I2C_SPEED_FAST);
  if (maxOK) particleSensor.setup(60, 4, 2, 100, 411, 4096);   // brightness, avg 4, red+IR, 100 sps -> 25 Hz, 411 us, 4096 nA
  initMPU();

  gpsSerial.begin(9600, SERIAL_8N1, GPS_RX, GPS_TX);
  modem.begin(115200, SERIAL_8N1, LTE_RX, LTE_TX);
  sdSPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
  sdOK = SD.begin(SD_CS, sdSPI, 10000000);

  Serial.printf("OLED %d TMP117 %d BME688 %d MAX30102 %d MPU6500 %d SD %d\n", oledOK, tmpOK, bmeOK, maxOK, mpuOK, sdOK);
  Serial.printf("ECG ADC GPIO%d (leads %s), GSR ADC GPIO%d, GPS UART1 %d/%d, LTE UART2 %d/%d\n",
    ECG_PIN, (digitalRead(LO_PLUS) || digitalRead(LO_MINUS)) ? "OFF" : "ON", GSR_PIN, GPS_RX, GPS_TX, LTE_RX, LTE_TX);

  fsOK = LittleFS.begin(true);
  loadAll();
  refreshAlert();
  WiFi.mode(WIFI_AP);                             // own hotspot only: no internet, no server
  WiFi.softAP(DEVICE_ID, AP_PASS);
  if (MDNS.begin("veyra")) MDNS.addService("http", "tcp", 80);
  setupWeb();
  Serial.printf("VEYRA Health site: join Wi-Fi %s (password %s), open http://%s | flash %s, %d readings stored\n",
                DEVICE_ID, AP_PASS, WiFi.softAPIP().toString().c_str(), fsOK ? "ok" : "FAILED", store.nLast);
  modem.println("AT");
}

// ================= LOOP =================
void loop() {
  readGPS();
  readMAX30102();
  readLTE();
  if (mpuOK) { readMPUData(); checkFall(); }
  updateOutputs();
  web.handleClient();

  static unsigned long lastSlow = 0, lastSample = 0, lastLog = 0;
  if (millis() - lastSlow >= 500) { lastSlow = millis(); readSlowSensors(); }
  if (millis() - lastSample >= (unsigned long)P.sample_s * 1000UL) {
    lastSample = millis();
    evaluate();
    accumulate();
    fallFlag = false; sosFlag = false;          // counted once
    Serial.printf("%s hr %.0f spo2 %.0f skin %.2f gsr %d %s\n", level.c_str(), hr, spo2, skinTemp, gsrValue, lastWhy.c_str());
  }
  if (millis() - lastLog >= 5000) { lastLog = millis(); logToSD(); clockFromGPS(); }
  static unsigned long lastReading = 0;
  if (millis() - lastReading >= (unsigned long)READING_MIN * 60000UL) { lastReading = millis(); takeReading(); }
  drawScreen();
}
