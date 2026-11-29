# VEYRA Health

VEYRA is a wearable from Team Tech_Forge that gives early warning to people who are at high risk of hydatid disease, such as cattle, sheep and goat handlers, slaughterhouse workers, families with dogs and people living in endemic districts. It works completely on its own. It needs no internet, no server and no other device, because it makes its own Wi-Fi hotspot and serves its own website to the wearer's phone.

<p align="center"><img src="docs/phone_top.png" alt="VEYRA Health website on a phone" width="320"></p>

## How it is used

1. The wearer puts on VEYRA. It measures the pulse, blood oxygen and skin temperature, and over the first hours it learns what is normal for this person.
2. The wearer joins the Wi-Fi network **VEYRA-01** on their phone and opens **http://192.168.4.1**.
3. The page shows the readings, asks "How are you feeling?", and says **See a doctor** or **Go to a doctor today** when warning signs appear.
4. The wearer taps **Download report PDF** and takes the PDF to the doctor. The readings are stored inside the PDF with a SHA-256 check, so the doctor's software (for example EchinoAI) can read them when the doctor uploads the PDF with the scan.

VEYRA never sends anything anywhere by itself. The only way its data leaves the device is the PDF that the wearer chooses to download and hand over, and an optional SMS to a family member when there is an emergency.

## What the device does

- It keeps the **last 20 readings** and the **20 most unusual readings**, with their dates, in flash memory, so they survive a power cut. One reading is the average over `READING_MIN` minutes, which is 60 in normal use and 1 for a demo.
- It scores every reading against the wearer's own normal. A rise of 1 °C or more in skin temperature counts as fever, because skin is cooler than the body core.
- It shows **OK**, **SEE DOC** or **URGENT** on the OLED, together with the hotspot name and address.
- It also watches the live readings every 5 seconds. A sudden pulse rise together with an oxygen drop, a fall, or holding the SOS button for 1.5 seconds sets off the buzzer and LED, and sends an SMS with a Google Maps link through the A7670C if a phone number is set.
- It logs every 5 seconds to `/veyra_log.csv` on the microSD card, if one is inserted.

**Alert rules**
- **Urgent:** pulse up by 20% or more together with oxygen down by 3 or more points, coughing blood or salty fluid, an itchy rash with shortness of breath, or yellow eyes with fever.
- **See a doctor:** fever in 3 or more readings in 7 days, low oxygen in 3 or more readings, a check-in with right upper belly pain, a lump, yellow eyes, a cough for more than 2 weeks or a rash, or a high-risk wearer with any warning sign.

A hydatid cyst is usually silent for years and no wearable can see it. The vitals only change when there is a complication, so the early symptoms come from the check-in rather than from the sensors.

## Build and flash the firmware

The firmware is in [`firmware/veyra/`](firmware/veyra). Keep the three files together: `veyra.ino`, `veyra_logic.h` and `veyra_site.h`.

1. In the Arduino IDE, install **esp32 by Espressif Systems, version 3.x**, and choose the board **ESP32S3 Dev Module**.
2. Choose a **Partition Scheme** with SPIFFS in its name, such as "Default 4MB with spiffs".
3. Install these libraries: Adafruit SSD1306, Adafruit GFX Library, Adafruit TMP117, Adafruit BME680 Library, SparkFun MAX3010x Pulse and Proximity Sensor Library, TinyGPSPlus and ArduinoJson (version 7).
4. At the top of `veyra.ino`, set `READING_MIN` (1 for a demo) and, if you want SMS alerts, `ALERT_PHONE`.
5. Upload, then open the Serial Monitor at 115200 baud.

| Part | Connection |
|---|---|
| I2C bus (OLED 0x3C, TMP117 0x48, BME688 0x76/0x77, MAX30102 0x57, MPU6500 0x68) | SDA 8, SCL 9 |
| Grove GSR | analog 1 |
| AD8232 ECG | analog 4, LO+ 5, LO− 6 |
| LED, passive buzzer, SOS button | 39, 38, 40 (button to GND) |
| GPS (UART1) | RX 15, TX 16, 9600 baud |
| A7670C 4G (UART2) | RX 17, TX 18, 115200 baud |
| microSD (SPI) | CS 10, SCK 12, MOSI 11, MISO 13 |

## Run it on a laptop without the hardware

You only need Python 3.8 or newer, and nothing has to be installed.

```bash
python mock/mock_veyra_device.py                  # http://localhost:8090, a week with evening fevers -> "See a doctor"
python mock/mock_veyra_device.py --story normal   # a healthy week, no warning
```

The mock serves the same website and the same API as the device, with a 7-day demo history.

## Change the website

The whole website is one file, [`site/index.html`](site/index.html), with no outside libraries, so it fits in the ESP32's flash (about 16 KB once gzipped). The landing page writes the name in Playfair Display and Dancing Script (both SIL Open Font License), embedded as tiny subsets of only the letters used, so they show on the phone without internet. The greeting, status and buttons rise in after the name, cards fade up as you scroll to them, buttons and menu links react to a mouse, and the top bar and status pill are frosted glass. All of this switches off when the phone has "reduce motion" turned on. Saving a check-in shows "Saving...", then "Saved" or a clear error, and the footer holds the privacy note, the terms of use and the team's contact. A wrong link shows a small "page not found" page ([`site/404.html`](site/404.html)). After editing it, pack it into the firmware folder and check that the rules still match:

```bash
python tools/build_veyra_site.py     # site/index.html -> firmware/veyra/veyra_site.h
python tools/test_veyra_logic.py     # C++ rules = Python rules on a demo week and 200 random weeks (needs g++)
```

## Public website on AWS

The wearable serves its own website and needs no internet. For a public link (judges, a project page), the same `site/index.html` can be put on AWS with a 7-day demo snapshot, in its own S3 bucket behind its own CloudFront link. It shares nothing with EchinoAI and no wearer data is ever sent to AWS. In AWS CloudShell, from this repo:

```bash
bash deploy/aws/publish_veyra_site.sh                  # demo week with a "See a doctor" warning
STORY=normal bash deploy/aws/publish_veyra_site.sh     # a healthy week
```

It prints `https://xxxx.cloudfront.net` (live after 5-10 minutes the first time). The dashboard and the PDF report download work there; saving check-ins and the profile only works on the wearable. The public copy also gets a link preview picture, `robots.txt` and `sitemap.xml` with its own CloudFront address, and a "page not found" page for wrong links. Default region is Sydney (ap-southeast-2), the only one the hackathon AWS account allows.

Live demo copy: **https://dxqnhy0okgehb.cloudfront.net**

## Device API

| Method and path | What it does |
|---|---|
| `GET /` | the website (gzipped) |
| `GET /api/state` | wearer, area, risks, live vitals, baseline, last 20, most unusual 20, check-ins, alert, `sensors` (which parts are working) and `telemetry` (ECG, GSR, motion, gyroscope, environment, pressure/gas, GPS), all shown in the "Right now" card |
| `POST /api/checkin` | `{"symptoms": [...], "days": n}` saves a symptom check-in |
| `POST /api/profile` | `{"wearer": "...", "area": "...", "risks": [...]}` saves the wearer's details |
| `POST /api/time` | the phone sets the device clock when GPS has no fix |
| `GET /robots.txt` | tells search engines not to list the wearable's private site |
| any other path | a small "page not found" page (`/api/...` paths get a JSON error) |

## Layout

```
firmware/veyra/veyra.ino       the firmware (sensors, hotspot, website, alarms, SMS, SD log)
firmware/veyra/veyra_logic.h   warning rules in plain C++
firmware/veyra/veyra_site.h    the website, gzipped (made by tools/build_veyra_site.py)
site/index.html                the website source
site/404.html                  the "page not found" page (mock and AWS copy; the firmware has its own tiny copy)
site/og-image.png              link preview picture for the public AWS copy
deploy/aws/                     public demo copy of the website on AWS (S3 + CloudFront)
mock/mock_veyra_device.py      laptop mock of the device (same website and API)
mock/veyra_report.py           warning rules and report format in Python (the reference)
tools/build_veyra_site.py      packs the website for the firmware
tools/test_veyra_logic.py      checks that the C++ and Python rules give the same answers
docs/phone_top.png             screenshot
```

Not a diagnosis. VEYRA uses hobby sensors and prototype thresholds, and it is only to be used as an aid alongside a doctor.
