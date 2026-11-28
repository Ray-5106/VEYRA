"""VEYRA Stage 0: early-warning wearable for people at high risk of hydatid disease (cystic echinococcosis).

Story: VEYRA is given to cattle handlers and people in endemic areas. The device keeps the wearer's LAST 20
readings and the 20 MOST ABNORMAL readings (with dates), shows them on its own website (hosted by the ESP32),
takes a short symptom check-in, and says "see a doctor" when warning signs appear. The wearer downloads a report
PDF; the doctor uploads it into EchinoAI together with the CT scan.

This file is the reference for the rules. The ESP32 firmware (hardware/veyra_echinoai) and the mock device
(tools/mock_veyra_device.py) use the same numbers.

Honest limits (said in the app and the pitch):
  * A hydatid cyst is usually silent for years. A wearable cannot see a cyst. Vitals change only with
    COMPLICATIONS: fever (infected cyst, blocked bile duct), low oxygen + cough (lung cyst, rupture into the airway),
    pulse up + oxygen down (allergic reaction when a cyst leaks). The early symptoms (right upper belly pain, lump,
    yellow eyes, long cough) come from the symptom check-in, not from sensors.
  * The device report NEVER changes the WHO stage (stages are defined on imaging). It changes what is around it:
    suspected complication (doctor confirms), urgency, "check the lungs", exposure risk.
  * Skin temperature, not core temperature: "fever" = a rise from the wearer's own baseline.
"""
import base64
import hashlib
import json
import re
import time

# ---------------------------------------------------------------- vocab (keys shared with firmware + website)
SYMPTOMS = {
    "ruq_pain": "Pain or heaviness in the upper right belly",
    "lump": "A lump or swelling in the belly",
    "jaundice": "Yellow eyes or skin",
    "cough": "Cough for more than 2 weeks",
    "blood_cough": "Coughing up blood or salty clear fluid",
    "breathless": "Chest pain or short of breath",
    "rash": "Itchy rash or hives",
    "fever_felt": "Feeling feverish or chills",
}
RISKS = {
    "cattle": "Handles cattle, sheep or goats",
    "dogs": "Has dogs at home or works with dogs",
    "offal": "Dogs eat raw offal or slaughter waste",
    "slaughter": "Works at a slaughterhouse or with carcasses",
    "endemic": "Lives in an area where hydatid disease is common",
    "family": "Someone in the family had hydatid disease",
}

# reading thresholds (prototype values, not clinical ones)
FEVER_RISE = 1.0        # skin temp rise from own baseline (deg C) that counts as fever
WARM_RISE = 0.5
SPO2_LOW = 92.0
SPO2_DROP = 4.0
HR_HIGH = 120.0
HR_RISE = 0.30          # +30% over own baseline
ALLERGY_HR_RISE = 0.20  # pulse up 20% AND
ALLERGY_SPO2_DROP = 3.0  # oxygen down 3 points together
CHECKIN_VALID_S = 14 * 86400
RECENT_S = 7 * 86400


def _num(x):
    return x is not None and x == x


def _r1(rise):
    """rise to 1 decimal, half up, from whole hundredths (same as r1() in the firmware)."""
    h = int(round(rise * 100))
    return (h + 5) // 10 / 10


# ---------------------------------------------------------------- one reading
def score_reading(r, base):
    """r: {hr, spo2, temp, sos?, fall?}; base: {hr, spo2, temp} (the wearer's normal). Adds rise/score/why/flags."""
    why, flags, score = [], [], 0
    hr, sp, tp = r.get("hr"), r.get("spo2"), r.get("temp")
    bh, bs, bt = base.get("hr"), base.get("spo2"), base.get("temp")
    rise = round(tp - bt, 2) if _num(tp) and _num(bt) else None
    if rise is not None:
        if rise >= FEVER_RISE:
            score += 3; flags.append("fever"); why.append(f"skin temp +{_r1(rise):.1f} C (fever?)")
        elif rise >= WARM_RISE:
            score += 1; flags.append("warm"); why.append(f"skin temp +{_r1(rise):.1f} C")
    if _num(sp):
        if sp < SPO2_LOW:
            score += 3; flags.append("spo2_low"); why.append(f"SpO2 {sp:.0f}% low")
        elif _num(bs) and bs - sp >= SPO2_DROP:
            score += 2; flags.append("spo2_drop"); why.append(f"SpO2 {sp:.0f}% (normal {bs:.0f}%)")
    if _num(hr):
        if hr > HR_HIGH or (_num(bh) and hr >= bh * (1 + HR_RISE)):
            score += 2; flags.append("hr_high"); why.append(f"pulse {hr:.0f} (normal {bh:.0f})" if _num(bh) else f"pulse {hr:.0f}")
        elif _num(bh) and hr >= bh * 1.2:
            score += 1; flags.append("hr_up"); why.append(f"pulse {hr:.0f} (normal {bh:.0f})")
    if _num(hr) and _num(sp) and _num(bh) and _num(bs) and hr >= bh * (1 + ALLERGY_HR_RISE) and bs - sp >= ALLERGY_SPO2_DROP:
        score += 3; flags.append("allergy"); why.insert(0, "pulse up + oxygen down together (allergic reaction?)")
    if r.get("sos"):
        score += 2; flags.append("sos"); why.append("SOS button")
    if r.get("fall"):
        score += 2; flags.append("fall"); why.append("fall")
    out = dict(r)
    out.update(rise=rise, score=min(score, 10), flags=flags, why="; ".join(why))
    return out


class Store:
    """Last 20 readings (ring) + 20 most abnormal ever (score > 0; ties keep the newer one). Same as the firmware."""
    N = 20

    def __init__(self):
        self.last, self.abnormal = [], []

    def add(self, r):
        self.last = (self.last + [r])[-self.N:]
        if r["score"] > 0:
            self.abnormal = sorted(self.abnormal + [r], key=lambda x: (-x["score"], -x["t"]))[:self.N]


# ---------------------------------------------------------------- "see a doctor" alert
def screen_alert(last, abnormal, checkins, risks, now=None):
    """Returns {"level": NONE | SEE_DOCTOR | URGENT, "reasons": [...], "advice": str}."""
    now = now or time.time()
    reasons, urgent, see = [], False, False
    ck = next((c for c in sorted(checkins or [], key=lambda c: -c.get("t", 0))
               if now - c.get("t", 0) <= CHECKIN_VALID_S), None)
    sym = set(ck.get("symptoms", [])) if ck else set()
    # recent = the last 20 plus any abnormal reading from the past 7 days (no double counting)
    recent = {r.get("t"): r for r in list(abnormal or []) + list(last or []) if now - r.get("t", now) <= RECENT_S}.values()
    n = lambda flag: sum(flag in r.get("flags", []) for r in recent)
    fever, lowo2, allergy = n("fever"), n("spo2_low") + n("spo2_drop"), n("allergy")

    if allergy:
        urgent = True; reasons.append(f"Pulse up and oxygen down together in {allergy} recent reading(s)")
    if "blood_cough" in sym:
        urgent = True; reasons.append("Coughing up blood or salty fluid (check-in)")
    if "rash" in sym and "breathless" in sym:
        urgent = True; reasons.append("Itchy rash with breathing trouble (check-in)")
    if "jaundice" in sym and (fever >= 2 or "fever_felt" in sym):
        urgent = True; reasons.append("Yellow eyes or skin with fever")
    if fever >= 3:
        see = True; reasons.append(f"Repeated fever: {fever} readings in the past 7 days")
    if lowo2 >= 3:
        see = True; reasons.append(f"Low oxygen in {lowo2} readings in the past 7 days")
    for k in ("ruq_pain", "lump", "jaundice", "cough", "rash"):
        if k in sym and not any(SYMPTOMS[k] in x for x in reasons):
            see = True; reasons.append(f"{SYMPTOMS[k]} (check-in)")
    high_risk = len(set(risks or []) & set(RISKS)) >= 2
    if high_risk and not (see or urgent) and (sym or any(r["score"] >= 3 for r in abnormal or [])):
        see = True; reasons.append("High-risk group with a warning sign")
    if urgent:
        return {"level": "URGENT", "reasons": reasons,
                "advice": "Go to a doctor or hospital today. Show this report."}
    if see:
        return {"level": "SEE_DOCTOR", "reasons": reasons,
                "advice": "Possible warning signs. See a doctor in the next few days and ask for an ultrasound or CT "
                          "scan of the belly (and chest if you cough). Take this report with you."}
    adv = "No warning signs in your recent readings."
    if high_risk:
        adv += " You are in a high-risk group: ask your health worker about a screening ultrasound."
    return {"level": "NONE", "reasons": [], "advice": adv}


# ---------------------------------------------------------------- report payload + PDF transport
def make_payload(device, wearer, area, risks, base, last, abnormal, checkins, interval_min, now=None):
    now = int(now or time.time())
    return {"v": 1, "kind": "veyra_report", "device": device, "wearer": wearer, "area": area,
            "generated": now, "interval_min": interval_min, "risks": list(risks), "baseline": base,
            "last20": last, "abnormal20": abnormal, "checkins": checkins,
            "alert": screen_alert(last, abnormal, checkins, risks, now)}


def envelope(payload):
    data = json.dumps(payload, separators=(",", ":"))
    return {"data": data, "sha256": hashlib.sha256(data.encode()).hexdigest()}


MARK = re.compile(rb"VEYRA-JSON-BEGIN\s*([A-Za-z0-9+/=\s]+?)\s*VEYRA-JSON-END")


def parse_report_pdf(pdf_bytes):
    """-> (payload, checksum_ok). Raises ValueError with a message for the doctor if it is not a VEYRA report."""
    if not pdf_bytes.startswith(b"%PDF"):
        raise ValueError("This is not a PDF file.")
    m = MARK.search(pdf_bytes)
    raw = None
    if m:
        raw = base64.b64decode(re.sub(rb"\s+", b"", m.group(1)))
    else:                                   # re-saved PDF: look for the attached veyra_report.json
        try:
            import io
            from pypdf import PdfReader
            for name, items in PdfReader(io.BytesIO(pdf_bytes)).attachments.items():
                if name.endswith(".json"):
                    raw = items[0]
                    break
        except Exception:
            raw = None
    if raw is None:
        raise ValueError("No VEYRA data found in this PDF. Use the report PDF downloaded from the VEYRA device website.")
    env = json.loads(raw)
    data = env["data"]
    ok = hashlib.sha256(data.encode()).hexdigest() == env.get("sha256")
    payload = json.loads(data)
    if payload.get("kind") != "veyra_report":
        raise ValueError("This PDF is not a VEYRA report.")
    return payload, ok


# ---------------------------------------------------------------- what EchinoAI does with it
def _dates(rows):
    return [time.strftime("%d %b %H:%M", time.localtime(r["t"])) if r.get("t") else "time unknown" for r in rows]


def findings_from_report(payload, checksum_ok=True):
    """Device report -> decision factors AROUND the stage (never the stage itself)."""
    last, ab = payload.get("last20", []), payload.get("abnormal20", [])
    allr = {(r.get("t"), r.get("hr"), r.get("spo2")): r for r in last + ab}.values()
    allr = sorted(allr, key=lambda r: r.get("t", 0))
    ck = sorted(payload.get("checkins", []), key=lambda c: -c.get("t", 0))
    sym = set(ck[0]["symptoms"]) if ck else set()
    items, comp, lungs, urgent = [], [], False, False

    def rows(flag):
        return [r for r in allr if flag in r.get("flags", [])]
    fev = rows("fever")
    if fev:
        items.append({"kind": "fever", "text": f"Fever (skin temp up >= {FEVER_RISE:.0f} C from own normal) in {len(fev)} reading(s)",
                      "dates": _dates(fev), "effect": "Possible infected cyst or blocked bile duct: check blood count, CRP, liver tests"})
        if len(fev) >= 2:
            comp.append("repeated fever (infection?)")
    al = rows("allergy")
    if al:
        items.append({"kind": "allergy", "text": f"Pulse up + oxygen down together in {len(al)} reading(s)",
                      "dates": _dates(al), "effect": "Possible leak or rupture with allergic reaction: urgent review"})
        comp.append("allergic-reaction pattern (leak or rupture?)")
        urgent = True
    o2 = rows("spo2_low") + rows("spo2_drop")
    if o2:
        items.append({"kind": "oxygen", "text": f"Low oxygen in {len(o2)} reading(s)", "dates": _dates(o2),
                      "effect": "Check the lungs (chest imaging): lung cyst?"})
        lungs = True
    if "jaundice" in sym:
        items.append({"kind": "symptom", "text": SYMPTOMS["jaundice"], "dates": _dates(ck[:1]),
                      "effect": "Possible bile duct involvement (cyst-biliary communication): check bilirubin, liver tests; PAIR is contraindicated if confirmed"})
        comp.append("yellow eyes or skin (bile duct?)")
    if "blood_cough" in sym:
        items.append({"kind": "symptom", "text": SYMPTOMS["blood_cough"], "dates": _dates(ck[:1]),
                      "effect": "Possible lung cyst rupture into the airway: urgent chest imaging"})
        comp.append("coughing up blood or fluid (lung rupture?)")
        lungs = urgent = True
    if "rash" in sym:
        items.append({"kind": "symptom", "text": SYMPTOMS["rash"], "dates": _dates(ck[:1]),
                      "effect": "Allergic sign: possible cyst leak"})
    if {"cough", "breathless"} & sym:
        lungs = True
        items.append({"kind": "symptom", "text": " / ".join(SYMPTOMS[k] for k in ("cough", "breathless") if k in sym),
                      "dates": _dates(ck[:1]), "effect": "Check the lungs too"})
    for k in ("ruq_pain", "lump"):
        if k in sym:
            items.append({"kind": "symptom", "text": SYMPTOMS[k], "dates": _dates(ck[:1]),
                          "effect": "Fits a liver cyst; does not change the stage"})
    alert = payload.get("alert", {})
    if alert.get("level") == "URGENT":
        urgent = True
    exposure = [RISKS[k] for k in payload.get("risks", []) if k in RISKS]
    # which value of EchinoAI's "Complication" field the doctor would confirm (rupture > biliary > infection)
    suggest = None
    if al or "blood_cough" in sym:
        suggest = "rupture"
    elif "jaundice" in sym:
        suggest = "biliary"
    elif len(fev) >= 2:
        suggest = "infection"
    ts = [r["t"] for r in allr if r.get("t")]
    return {
        "device": payload.get("device"), "wearer": payload.get("wearer"), "area": payload.get("area"),
        "generated": payload.get("generated"), "checksum_ok": checksum_ok,
        "period": {"from": min(ts) if ts else None, "to": max(ts) if ts else None, "n_last": len(last), "n_abnormal": len(ab)},
        "device_alert": alert, "baseline": payload.get("baseline"), "exposure": exposure, "items": items,
        "complication_suspected": bool(comp), "complication_reasons": comp, "suggested_complication": suggest,
        "check_lungs": lungs,
        "urgency": "URGENT" if urgent else ("SOON" if alert.get("level") == "SEE_DOCTOR" or comp else "ROUTINE"),
        "note": ("Device findings do not change the WHO stage (stages are defined on imaging). They flag possible "
                 "complications for the doctor to confirm, the urgency, and whether to image the lungs. "
                 "Skin temperature and finger SpO2 from a prototype wearable, not a medical device."),
    }


def apply_to_result(res, findings, confirmed=False):
    """Add the device factor to an EchinoAI analyse() result. Stage, set and probabilities are left untouched."""
    res = dict(res)
    res["device"] = findings
    tr = dict(res.get("management") or {})
    warnings = list(tr.get("warnings", []))
    notes = list(tr.get("notes", []))
    if findings["complication_suspected"] and confirmed:
        notes.insert(0, "Complication confirmed by the doctor after the VEYRA report (" + ", ".join(findings["complication_reasons"]) + ").")
    elif findings["complication_suspected"]:
        warnings.insert(0, "VEYRA report suggests a possible complication (" + ", ".join(findings["complication_reasons"])
                        + "). If you confirm it, the complicated-cyst pathway applies: surgery is usually preferred, "
                          "PAIR is contraindicated with biliary communication or rupture.")
    if findings["check_lungs"]:
        notes.append("VEYRA report: low oxygen or chest symptoms, image the lungs too.")
    if findings["urgency"] == "URGENT":
        warnings.insert(0, "URGENT per VEYRA report: review today.")
    tr["warnings"], tr["notes"] = warnings, notes
    res["management"] = tr
    return res


# ---------------------------------------------------------------- demo history (mock device + tests)
def demo_stream(now=None, interval_min=60, story="cattle_fever", seed=7):
    """Raw readings (before scoring): 7 days for a cattle handler, normal days then evening fevers from day 4.5."""
    import random
    rnd = random.Random(seed)
    now = int(now or time.time())
    n = 7 * 24 * 60 // interval_min
    out = []
    for i in range(n):
        t = now - (n - 1 - i) * interval_min * 60
        day, hour = i * interval_min / 1440, time.localtime(t).tm_hour
        r = {"t": t, "hr": round(rnd.gauss(74, 3), 1), "spo2": round(rnd.gauss(97, 0.6), 1),
             "temp": round(rnd.gauss(33.6, 0.15), 2), "gsr": int(rnd.gauss(1800, 80))}
        if story == "cattle_fever" and day >= 4.5 and hour in (18, 19, 20, 21, 22):
            r["temp"] = round(33.6 + rnd.uniform(1.1, 1.6), 2); r["hr"] = round(rnd.gauss(92, 3), 1)
        out.append(r)
    return out


def demo_history(now=None, interval_min=60, story="cattle_fever", seed=7):
    """7 days of hourly readings for a cattle handler: normal days, then evening fevers + right upper belly pain."""
    now = int(now or time.time())
    base = {"hr": 74.0, "spo2": 97.0, "temp": 33.6}
    st = Store()
    for r in demo_stream(now, interval_min, story, seed):
        st.add(score_reading(r, base))
    checkins = []
    if story == "cattle_fever":
        checkins = [{"t": now - 3 * 3600, "symptoms": ["ruq_pain", "fever_felt"], "days": 10}]
    return base, st.last, st.abnormal, checkins, ["cattle", "dogs", "endemic"]
