# VEYRA Health

VEYRA is the wearable from Team Tech_Forge that works with [EchinoAI](https://github.com/Ray-5106/EchinoAI) (DATANYX'26, PS 1502). This repository holds only the **VEYRA Health website**, which is the page that the wearable itself serves to the wearer's phone, together with a mock device so that the website can be run and tested on a laptop without the hardware.

<p align="center"><img src="docs/phone_top.png" alt="VEYRA Health website on a phone" width="320"></p>

## What the website does

VEYRA is given to people who are at high risk of hydatid disease, such as cattle, sheep and goat handlers, slaughterhouse workers, families with dogs and people living in endemic districts. The device learns the wearer's own normal readings, and the website shows:

- the live pulse, oxygen and skin temperature,
- the last 20 stored readings and the 20 most unusual readings, with their dates,
- a short "How are you feeling?" symptom check-in and a few risk questions,
- a clear **See a doctor** or **Urgent** message when warning signs appear,
- a **report PDF for the doctor**, made in the phone's browser, with the data embedded and a SHA-256 check, which the doctor can upload into EchinoAI.

The whole page is one file, [`site/index.html`](site/index.html), with no outside libraries, so that it fits in the ESP32's flash (about 8 KB once gzipped).

## Run it on a laptop (no hardware)

You only need Python 3.8 or newer, and nothing has to be installed.

```bash
python mock/mock_veyra_device.py                  # http://localhost:8090  (story: evening fevers + belly pain -> "See a doctor")
python mock/mock_veyra_device.py --story normal   # a healthy week, no warning
```

The mock serves the same website and the same API as the real device, with a 7-day demo history for "Ravi K (cattle handler)". The warning rules come from [`mock/veyra_report.py`](mock/veyra_report.py), which uses the same numbers as the firmware.

## Use it with the real wearable

1. Flash the VEYRA firmware from the EchinoAI repository (`hardware/veyra_echinoai/veyra_echinoai.ino`).
2. On the phone, join the Wi-Fi network **VEYRA-01** (password `veyra1234`).
3. Open **http://192.168.4.1** (or http://veyra.local).

## Change the website

After you edit `site/index.html`, pack it for the ESP32 with:

```bash
python tools/build_veyra_site.py      # writes build/veyra_site.h
```

and then copy `build/veyra_site.h` into the firmware folder (`hardware/veyra_echinoai/veyra_site.h` in EchinoAI) before compiling.

## Device API

| Method and path | What it does |
|---|---|
| `GET /` | the website (gzipped on the device) |
| `GET /api/state` | wearer, area, risks, live vitals, baseline, last 20, most unusual 20, check-ins, alert |
| `POST /api/checkin` | `{"symptoms": [...], "days": n}` saves a symptom check-in |
| `POST /api/profile` | `{"wearer": "...", "area": "...", "risks": [...]}` saves the wearer's details |
| `POST /api/time` | the phone sets the device clock when Wi-Fi time and GPS are not available |

## Layout

```
site/index.html              the VEYRA Health website (single file)
mock/mock_veyra_device.py    laptop mock of the wearable (same website + API)
mock/veyra_report.py         warning rules and report format (same numbers as the firmware)
tools/build_veyra_site.py    site/index.html -> build/veyra_site.h for the ESP32
docs/phone_top.png           screenshot
```

Not a diagnosis. VEYRA uses hobby sensors and prototype thresholds, and it is only to be used as an aid alongside a doctor.
