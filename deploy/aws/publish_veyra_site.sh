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
cp site/404.html site/og-image.png "$OUT/"
# Public copy only: link previews, robots and sitemap. __SITE_URL__ becomes https://<cloudfront link> in site_aws.sh.
python3 - "$OUT/index.html" <<'PY'
import sys
p = sys.argv[1]; s = open(p).read()
tags = ('<link rel="canonical" href="__SITE_URL__/">\n'
        '<meta property="og:type" content="website">\n<meta property="og:site_name" content="VEYRA Health">\n'
        '<meta property="og:title" content="VEYRA Health: see a doctor early">\n'
        '<meta property="og:description" content="A wearable that learns your normal, watches for warning signs and gives you a report PDF for your doctor. Demo week.">\n'
        '<meta property="og:url" content="__SITE_URL__/">\n<meta property="og:image" content="__SITE_URL__/og-image.png">\n'
        '<meta property="og:image:width" content="1200">\n<meta property="og:image:height" content="630">\n'
        '<meta name="twitter:card" content="summary_large_image">\n<meta name="twitter:image" content="__SITE_URL__/og-image.png">\n')
s = s.replace("</title>\n", "</title>\n" + tags, 1)
open(p, "w").write(s)
PY
printf 'User-agent: *\nAllow: /\nDisallow: /api/\n\nSitemap: __SITE_URL__/sitemap.xml\n' > "$OUT/robots.txt"
printf '<?xml version="1.0" encoding="UTF-8"?>\n<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">\n  <url><loc>__SITE_URL__/</loc><lastmod>%s</lastmod></url>\n</urlset>\n' "$(date +%F)" > "$OUT/sitemap.xml"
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
