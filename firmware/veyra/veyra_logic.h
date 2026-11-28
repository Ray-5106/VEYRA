// VEYRA Health rules: reading score, last-20 + most-abnormal-20 store, "see a doctor" alert.
// Plain C++ (no Arduino headers) so it is tested on a PC against mock/veyra_report.py
// (tools/test_veyra_logic.py compiles it with g++ and compares every reading and the alert).
// Prototype thresholds, not clinical ones. Skin temperature: "fever" = rise from the wearer's own normal.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace vl {

enum Flag : uint16_t { F_FEVER = 1, F_WARM = 2, F_SPO2_LOW = 4, F_SPO2_DROP = 8, F_HR_HIGH = 16, F_HR_UP = 32,
                       F_ALLERGY = 64, F_SOS = 128, F_FALL = 256 };
[[maybe_unused]] static const char* FLAG_KEY[] = {"fever", "warm", "spo2_low", "spo2_drop", "hr_high", "hr_up", "allergy", "sos", "fall"};

enum Sym : uint8_t { S_RUQ = 1, S_LUMP = 2, S_JAUND = 4, S_COUGH = 8, S_BLOOD = 16, S_BREATH = 32, S_RASH = 64, S_FEVERF = 128 };
[[maybe_unused]] static const char* SYM_KEY[] = {"ruq_pain", "lump", "jaundice", "cough", "blood_cough", "breathless", "rash", "fever_felt"};
[[maybe_unused]] static const char* SYM_TEXT[] = {"Pain or heaviness in the upper right belly", "A lump or swelling in the belly",
                                 "Yellow eyes or skin", "Cough for more than 2 weeks", "Coughing up blood or salty clear fluid",
                                 "Chest pain or short of breath", "Itchy rash or hives", "Feeling feverish or chills"};
enum Risk : uint8_t { R_CATTLE = 1, R_DOGS = 2, R_OFFAL = 4, R_SLAUGHTER = 8, R_ENDEMIC = 16, R_FAMILY = 32 };
[[maybe_unused]] static const char* RISK_KEY[] = {"cattle", "dogs", "offal", "slaughter", "endemic", "family"};

const float FEVER_RISE = 1.0f, WARM_RISE = 0.5f, SPO2_LOW = 92.0f, SPO2_DROP = 4.0f, HR_HIGH = 120.0f, HR_RISE = 0.30f;
const float ALLERGY_HR_RISE = 0.20f, ALLERGY_SPO2_DROP = 3.0f;
const uint32_t CHECKIN_VALID_S = 14UL * 86400UL, RECENT_S = 7UL * 86400UL;
const int N = 20;

struct Base { float hr = NAN, spo2 = NAN, temp = NAN; };
struct Reading {
  uint32_t t = 0;                 // unix time (0 = clock not set)
  float hr = NAN, spo2 = NAN, temp = NAN, rise = NAN;
  uint8_t score = 0; uint16_t flags = 0;
  char why[160] = {0};
};
struct Checkin { uint32_t t = 0; uint8_t sym = 0; uint16_t days = 0; };

inline bool ok(float x) { return !isnan(x); }
inline void addWhy(char* w, const char* s, bool front = false) {
  char tmp[160];
  if (!w[0]) { snprintf(w, 160, "%s", s); return; }
  if (front) { snprintf(tmp, 160, "%s; %s", s, w); } else { snprintf(tmp, 160, "%s; %s", w, s); }
  memcpy(w, tmp, 160);
}
// rise to 1 decimal, half up, from whole hundredths (same as _r1 in veyra_report.py)
inline float r1(float rise) { long h = lroundf(rise * 100.0f); return (float)((h + 5) / 10) / 10.0f; }

// one reading: same order and wording as score_reading() in mock/veyra_report.py
inline void score(Reading& r, const Base& b, bool sos, bool fall) {
  int s = 0; uint16_t f = 0; char buf[64]; r.why[0] = 0;
  r.rise = (ok(r.temp) && ok(b.temp)) ? roundf((r.temp - b.temp) * 100.0f) / 100.0f : NAN;
  if (ok(r.rise)) {
    if (r.rise >= FEVER_RISE) { s += 3; f |= F_FEVER; snprintf(buf, 64, "skin temp +%.1f C (fever?)", r1(r.rise)); addWhy(r.why, buf); }
    else if (r.rise >= WARM_RISE) { s += 1; f |= F_WARM; snprintf(buf, 64, "skin temp +%.1f C", r1(r.rise)); addWhy(r.why, buf); }
  }
  if (ok(r.spo2)) {
    if (r.spo2 < SPO2_LOW) { s += 3; f |= F_SPO2_LOW; snprintf(buf, 64, "SpO2 %.0f%% low", r.spo2); addWhy(r.why, buf); }
    else if (ok(b.spo2) && b.spo2 - r.spo2 >= SPO2_DROP) { s += 2; f |= F_SPO2_DROP; snprintf(buf, 64, "SpO2 %.0f%% (normal %.0f%%)", r.spo2, b.spo2); addWhy(r.why, buf); }
  }
  if (ok(r.hr)) {
    if (r.hr > HR_HIGH || (ok(b.hr) && r.hr >= b.hr * (1 + HR_RISE))) {
      s += 2; f |= F_HR_HIGH;
      if (ok(b.hr)) snprintf(buf, 64, "pulse %.0f (normal %.0f)", r.hr, b.hr); else snprintf(buf, 64, "pulse %.0f", r.hr);
      addWhy(r.why, buf);
    } else if (ok(b.hr) && r.hr >= b.hr * 1.2f) { s += 1; f |= F_HR_UP; snprintf(buf, 64, "pulse %.0f (normal %.0f)", r.hr, b.hr); addWhy(r.why, buf); }
  }
  if (ok(r.hr) && ok(r.spo2) && ok(b.hr) && ok(b.spo2) && r.hr >= b.hr * (1 + ALLERGY_HR_RISE) && b.spo2 - r.spo2 >= ALLERGY_SPO2_DROP) {
    s += 3; f |= F_ALLERGY; addWhy(r.why, "pulse up + oxygen down together (allergic reaction?)", true);
  }
  if (sos) { s += 2; f |= F_SOS; addWhy(r.why, "SOS button"); }
  if (fall) { s += 2; f |= F_FALL; addWhy(r.why, "fall"); }
  r.score = s > 10 ? 10 : s; r.flags = f;
}

struct Store {
  Reading last[N]; uint8_t nLast = 0;       // oldest first
  Reading ab[N]; uint8_t nAb = 0;           // most abnormal first (score desc, then newest)
  void add(const Reading& r) {
    if (nLast == N) { memmove(&last[0], &last[1], sizeof(Reading) * (N - 1)); nLast--; }
    last[nLast++] = r;
    if (r.score == 0) return;
    int i = nAb < N ? nAb : N - 1;                      // insertion position from the end
    if (nAb == N) { const Reading& w = ab[N - 1]; if (r.score < w.score || (r.score == w.score && r.t < w.t)) return; }
    while (i > 0 && (ab[i - 1].score < r.score || (ab[i - 1].score == r.score && ab[i - 1].t < r.t))) { ab[i] = ab[i - 1]; i--; }
    ab[i] = r; if (nAb < N) nAb++;
  }
};

enum Level : uint8_t { NONE = 0, SEE_DOCTOR = 1, URGENT = 2 };
[[maybe_unused]] static const char* LEVEL_KEY[] = {"NONE", "SEE_DOCTOR", "URGENT"};
struct Alert { uint8_t level = NONE; uint8_t n = 0; char reasons[8][96]; const char* advice = ""; };

inline void reason(Alert& a, const char* s) { if (a.n < 8) snprintf(a.reasons[a.n++], 96, "%s", s); }
inline bool hasReason(const Alert& a, const char* s) { for (int i = 0; i < a.n; i++) if (strstr(a.reasons[i], s)) return true; return false; }
inline int popcount(uint8_t x) { int c = 0; while (x) { c += x & 1; x >>= 1; } return c; }

// same rules and wording as screen_alert() in mock/veyra_report.py
inline void screen(const Store& st, const Checkin* ck, int nck, uint8_t risks, uint32_t now, Alert& a) {
  a = Alert();
  const Checkin* c = nullptr;
  for (int i = 0; i < nck; i++)
    if (now - ck[i].t <= CHECKIN_VALID_S && (!c || ck[i].t > c->t)) c = &ck[i];
  uint8_t sym = c ? c->sym : 0;
  // recent = last 20 + abnormal from the past 7 days, no double counting (by time)
  const Reading* rec[2 * N]; int nr = 0;
  auto addRec = [&](const Reading& r) {
    if (r.t > now || now - r.t > RECENT_S) return;
    for (int k = 0; k < nr; k++) if (rec[k]->t == r.t) return;
    rec[nr++] = &r;
  };
  for (int i = 0; i < st.nAb; i++) addRec(st.ab[i]);
  for (int i = 0; i < st.nLast; i++) addRec(st.last[i]);
  auto cnt = [&](uint16_t fl) { int k = 0; for (int i = 0; i < nr; i++) if (rec[i]->flags & fl) k++; return k; };
  int fever = cnt(F_FEVER), lowo2 = cnt(F_SPO2_LOW) + cnt(F_SPO2_DROP), allergy = cnt(F_ALLERGY);
  bool urgent = false, see = false; char buf[96];

  if (allergy) { urgent = true; snprintf(buf, 96, "Pulse up and oxygen down together in %d recent reading(s)", allergy); reason(a, buf); }
  if (sym & S_BLOOD) { urgent = true; reason(a, "Coughing up blood or salty fluid (check-in)"); }
  if ((sym & S_RASH) && (sym & S_BREATH)) { urgent = true; reason(a, "Itchy rash with breathing trouble (check-in)"); }
  if ((sym & S_JAUND) && (fever >= 2 || (sym & S_FEVERF))) { urgent = true; reason(a, "Yellow eyes or skin with fever"); }
  if (fever >= 3) { see = true; snprintf(buf, 96, "Repeated fever: %d readings in the past 7 days", fever); reason(a, buf); }
  if (lowo2 >= 3) { see = true; snprintf(buf, 96, "Low oxygen in %d readings in the past 7 days", lowo2); reason(a, buf); }
  const uint8_t order[] = {S_RUQ, S_LUMP, S_JAUND, S_COUGH, S_RASH};
  for (uint8_t bit : order) {
    int k = 0; while ((1 << k) != bit) k++;
    if ((sym & bit) && !hasReason(a, SYM_TEXT[k])) { see = true; snprintf(buf, 96, "%s (check-in)", SYM_TEXT[k]); reason(a, buf); }
  }
  bool highRisk = popcount(risks & 0x3F) >= 2;
  bool bigAb = false; for (int i = 0; i < st.nAb; i++) if (st.ab[i].score >= 3) bigAb = true;
  if (highRisk && !(see || urgent) && (sym || bigAb)) { see = true; reason(a, "High-risk group with a warning sign"); }
  if (urgent) { a.level = URGENT; a.advice = "Go to a doctor or hospital today. Show this report."; }
  else if (see) { a.level = SEE_DOCTOR; a.advice = "Possible warning signs. See a doctor in the next few days and ask for an ultrasound or CT scan of the belly (and chest if you cough). Take this report with you."; }
  else { a.level = NONE; a.advice = highRisk ? "No warning signs in your recent readings. You are in a high-risk group: ask your health worker about a screening ultrasound."
                                             : "No warning signs in your recent readings."; }
}

}  // namespace vl
