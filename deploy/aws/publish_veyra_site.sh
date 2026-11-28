#!/usr/bin/env bash
# VEYRA Health website on AWS, separate from EchinoAI (own bucket, own CloudFront link, no shared data or keys).
#
# Run in AWS CloudShell or Git Bash / WSL with the AWS CLI, from the VEYRA repo folder:
#   bash deploy/aws/publish_veyra_site.sh                 cattle-handler demo week (a "See a doctor" warning)
#   STORY=normal bash deploy/aws/publish_veyra_site.sh    a healthy week
#
# The real website lives on the wearable (VEYRA-01 hotspot, 192.168.4.1) and reads the wearable's own /api/state.
# This public copy is the same site/index.html with a 7-day demo snapshot from mock/ saved as /api/state, so anyone
# can open it and see the dashboard and download the doctor's PDF report. Check-in and profile saving only work
# on the wearable (the public site has no server, and no wearer data is ever sent to AWS).
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=build/aws_site
rm -rf "$OUT" && mkdir -p "$OUT/api"
cp site/index.html "$OUT/index.html"
python3 - "$OUT/api/state" "${STORY:-cattle_fever}" <<'PY'
import json, os, sys
sys.path.insert(0, os.path.join(os.getcwd(), "mock"))
from mock_veyra_device import Device
st = Device(sys.argv[2]).state()
st["wifi"] = {"mode": "demo", "ip": "public demo site"}
json.dump(st, open(sys.argv[1], "w"))
print("demo snapshot:", st["device"], "-", st["alert"]["level"], "-", len(st["last20"]), "readings")
PY
SITE="${SITE:-veyra-site}" DIST="$OUT" API_ORIGIN="" bash deploy/aws/site_aws.sh
