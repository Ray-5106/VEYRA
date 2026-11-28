"""Checks the firmware rules (firmware/veyra/veyra_logic.h) give exactly the same answers as the Python
reference (mock/veyra_report.py): every reading's score, flags and reason, the last-20 and abnormal-20 lists,
and the alert, on the demo week and on random weeks.   python tools/test_veyra_logic.py   (needs g++)"""
import os
import random
import subprocess
import sys
import tempfile

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
sys.path.insert(0, os.path.join(ROOT, "mock"))
import veyra_report as vr  # noqa: E402

MAIN = r'''
#include "veyra_logic.h"
#include <stdlib.h>
int main(){ vl::Base b; vl::Store st; vl::Checkin ck[5]; int nck=0; unsigned risks=0; unsigned long now=0;
  char k[8]; while(scanf("%7s",k)==1){
    if(!strcmp(k,"B")) scanf("%f %f %f",&b.hr,&b.spo2,&b.temp);
    else if(!strcmp(k,"R")){ vl::Reading r; unsigned long t; int sos,fall; scanf("%lu %f %f %f %d %d",&t,&r.hr,&r.spo2,&r.temp,&sos,&fall); r.t=t;
      vl::score(r,b,sos,fall); st.add(r); printf("S %u %d %u %s\n",r.t,r.score,r.flags,r.why);}
    else if(!strcmp(k,"C")){ unsigned long t; unsigned s,d; scanf("%lu %u %u",&t,&s,&d); ck[nck].t=t; ck[nck].sym=s; ck[nck].days=d; nck++; }
    else if(!strcmp(k,"K")) scanf("%u",&risks);
    else if(!strcmp(k,"N")) scanf("%lu",&now);
  }
  printf("L"); for(int i=0;i<st.nLast;i++) printf(" %u",st.last[i].t); printf("\n");
  printf("A"); for(int i=0;i<st.nAb;i++) printf(" %u",st.ab[i].t); printf("\n");
  vl::Alert a; vl::screen(st,ck,nck,risks,now,a); printf("V %s\n",vl::LEVEL_KEY[a.level]);
  for(int i=0;i<a.n;i++) printf("W %s\n",a.reasons[i]); printf("D %s\n",a.advice); }
'''
FLAGS = ["fever", "warm", "spo2_low", "spo2_drop", "hr_high", "hr_up", "allergy", "sos", "fall"]
SYMS = ["ruq_pain", "lump", "jaundice", "cough", "blood_cough", "breathless", "rash", "fever_felt"]
RISKS = ["cattle", "dogs", "offal", "slaughter", "endemic", "family"]


def build():
    d = tempfile.mkdtemp()
    src, exe = os.path.join(d, "t.cpp"), os.path.join(d, "t")
    open(src, "w").write(MAIN)
    subprocess.run(["g++", "-std=c++17", "-O1", "-Wall", "-Wno-unused-result", "-Wno-format",
                    "-I", os.path.join(ROOT, "firmware", "veyra"), src, "-o", exe], check=True)
    return exe


def case(exe, stream, base, checkins, risks, now):
    lines = [f"B {base['hr']} {base['spo2']} {base['temp']}"]
    st, scored = vr.Store(), []
    for r in stream:
        lines.append(f"R {r['t']} {r['hr']} {r['spo2']} {r['temp']} {int(r.get('sos', 0))} {int(r.get('fall', 0))}")
        s = vr.score_reading(r, base); st.add(s); scored.append(s)
    for c in checkins:
        lines.append(f"C {c['t']} {sum(1 << SYMS.index(k) for k in c['symptoms'])} {c.get('days', 0)}")
    lines += [f"K {sum(1 << RISKS.index(k) for k in risks)}", f"N {now}"]
    out = subprocess.run([exe], input="\n".join(lines), capture_output=True, text=True, check=True).stdout.splitlines()
    bad = 0
    for s, line in zip(scored, [l for l in out if l.startswith("S ")]):
        _, t, sc, fl, *why = line.split(" ")
        pf = sum(1 << FLAGS.index(f) for f in s["flags"])
        if (int(sc), int(fl), " ".join(why)) != (s["score"], pf, s["why"]):
            bad += 1
            if bad <= 3:
                print("  reading", t, "C++", sc, fl, " ".join(why), "| Py", s["score"], pf, s["why"])
    L = [int(x) for x in next(l for l in out if l.startswith("L")).split()[1:]]
    A = [int(x) for x in next(l for l in out if l.startswith("A")).split()[1:]]
    al = vr.screen_alert(st.last, st.abnormal, checkins, risks, now)
    lvl = next(l for l in out if l.startswith("V ")).split()[1]
    W = [l[2:] for l in out if l.startswith("W ")]
    D = next(l for l in out if l.startswith("D "))[2:]
    same = (L == [r["t"] for r in st.last], A == [r["t"] for r in st.abnormal], lvl == al["level"], W == al["reasons"], D == al["advice"])
    if not all(same):
        print("  lists/alert differ:", same, "\n   C++", lvl, W, "\n   Py ", al["level"], al["reasons"])
    return bad == 0 and all(same), len(scored)


if __name__ == "__main__":
    exe = build()
    now = 1764340000
    base = {"hr": 74.0, "spo2": 97.0, "temp": 33.6}
    ok, n = case(exe, vr.demo_stream(now), base, [{"t": now - 3 * 3600, "symptoms": ["ruq_pain", "fever_felt"], "days": 10}],
                 ["cattle", "dogs", "endemic"], now)
    print("demo week:", "SAME" if ok else "DIFFERENT", f"({n} readings)")
    rnd, allok = random.Random(1), ok
    for k in range(200):
        stream = []
        for i in range(rnd.randint(5, 200)):
            stream.append({"t": now - (200 - i) * 3600, "hr": round(rnd.gauss(80, 15), 1), "spo2": round(rnd.gauss(95, 3), 1),
                           "temp": round(rnd.gauss(34, 0.8), 2), "sos": rnd.random() < 0.02, "fall": rnd.random() < 0.02})
        ck = [{"t": now - rnd.randint(0, 20 * 86400), "symptoms": rnd.sample(SYMS, rnd.randint(0, 3)), "days": rnd.randint(0, 30)}
              for _ in range(rnd.randint(0, 3))]
        ok, _ = case(exe, stream, base, ck, rnd.sample(RISKS, rnd.randint(0, 4)), now)
        allok &= ok
    print("200 random weeks:", "SAME" if allok else "DIFFERENT")
    sys.exit(0 if allok else 1)
