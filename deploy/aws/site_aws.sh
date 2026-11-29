#!/usr/bin/env bash
# Static website on AWS: private S3 bucket + CloudFront (https://xxxx.cloudfront.net). Used by publish_veyra_site.sh.
# Its own bucket and its own CloudFront link: nothing is shared with EchinoAI.
#
# Normally run through:  bash deploy/aws/publish_veyra_site.sh   (it prepares build/aws_site first)
#   SITE=veyra-site          bucket veyra-site-<account-id>, CloudFront comment veyra-site
#   DIST=build/aws_site      folder to publish
set -euo pipefail

SITE="${SITE:-veyra-site}"
DIST="${DIST:-build/aws_site}"
API_ORIGIN="${API_ORIGIN:-}"      # VEYRA: no server, static site only
REGION="${AWS_REGION:-ap-southeast-2}"   # hackathon account: only Sydney is allowed
export AWS_DEFAULT_REGION="$REGION"
ACCOUNT=$(aws sts get-caller-identity --query Account --output text)
BUCKET="${SITE_BUCKET:-$SITE-$ACCOUNT}"
[ -f "$DIST/index.html" ] || { echo "No $DIST/index.html. Run bash deploy/aws/publish_veyra_site.sh"; exit 1; }

# AWS managed policies (fixed ids, same in every account)
CACHE_OPTIMIZED=658327ea-f89d-4fab-a63d-7e88639e58f6
CACHE_DISABLED=4135ea2d-6df8-44a3-9df3-4b5a84be39ad
ALL_VIEWER_EXCEPT_HOST=b689b0a8-53d0-40ab-baf2-68738e2966ac

echo "== 1/4  S3 bucket $BUCKET (private: only CloudFront can read it)"
if ! aws s3api head-bucket --bucket "$BUCKET" 2>/dev/null; then
  aws s3api create-bucket --bucket "$BUCKET" --region "$REGION" --create-bucket-configuration LocationConstraint="$REGION" >/dev/null
fi
aws s3api put-public-access-block --bucket "$BUCKET" --public-access-block-configuration \
  BlockPublicAcls=true,IgnorePublicAcls=true,BlockPublicPolicy=true,RestrictPublicBuckets=true
aws s3api put-bucket-encryption --bucket "$BUCKET" --server-side-encryption-configuration \
  '{"Rules":[{"ApplyServerSideEncryptionByDefault":{"SSEAlgorithm":"AES256"}}]}'

echo "== 2/4  CloudFront"
OAC=$(aws cloudfront list-origin-access-controls \
  --query "OriginAccessControlList.Items[?Name=='$SITE-oac'].Id | [0]" --output text 2>/dev/null || echo None)
if [ -z "$OAC" ] || [ "$OAC" = "None" ]; then
  OAC=$(aws cloudfront create-origin-access-control --origin-access-control-config \
    "Name=$SITE-oac,SigningProtocol=sigv4,SigningBehavior=always,OriginAccessControlOriginType=s3" \
    --query OriginAccessControl.Id --output text)
fi

DIST_ID=$(aws cloudfront list-distributions \
  --query "DistributionList.Items[?Comment=='$SITE'].Id | [0]" --output text 2>/dev/null || echo None)
if [ -z "$DIST_ID" ] || [ "$DIST_ID" = "None" ]; then
  S3_ORIGIN="{\"Id\":\"site-s3\",\"DomainName\":\"$BUCKET.s3.$REGION.amazonaws.com\",
    \"S3OriginConfig\":{\"OriginAccessIdentity\":\"\"},\"OriginAccessControlId\":\"$OAC\"}"
  if [ -n "$API_ORIGIN" ]; then
    ORIGINS="{\"Quantity\":2,\"Items\":[$S3_ORIGIN,{\"Id\":\"pi-api\",\"DomainName\":\"$API_ORIGIN\",
      \"CustomOriginConfig\":{\"HTTPPort\":80,\"HTTPSPort\":443,\"OriginProtocolPolicy\":\"https-only\",
      \"OriginSslProtocols\":{\"Quantity\":1,\"Items\":[\"TLSv1.2\"]},\"OriginReadTimeout\":60,\"OriginKeepaliveTimeout\":5}}]}"
    BEHAVIORS="{\"Quantity\":1,\"Items\":[{\"PathPattern\":\"/api/*\",\"TargetOriginId\":\"pi-api\",
      \"ViewerProtocolPolicy\":\"https-only\",\"CachePolicyId\":\"$CACHE_DISABLED\",
      \"OriginRequestPolicyId\":\"$ALL_VIEWER_EXCEPT_HOST\",\"Compress\":true,
      \"AllowedMethods\":{\"Quantity\":7,\"Items\":[\"GET\",\"HEAD\",\"OPTIONS\",\"PUT\",\"POST\",\"PATCH\",\"DELETE\"],
        \"CachedMethods\":{\"Quantity\":2,\"Items\":[\"GET\",\"HEAD\"]}}}]}"
  else
    ORIGINS="{\"Quantity\":1,\"Items\":[$S3_ORIGIN]}"
    BEHAVIORS="{\"Quantity\":0}"
  fi
  CONFIG="{\"CallerReference\":\"$SITE-$(date +%s)\",\"Comment\":\"$SITE\",\"Enabled\":true,
    \"DefaultRootObject\":\"index.html\",\"HttpVersion\":\"http2and3\",\"PriceClass\":\"PriceClass_200\",
    \"CustomErrorResponses\":{\"Quantity\":2,\"Items\":[{\"ErrorCode\":403,\"ResponsePagePath\":\"/404.html\",\"ResponseCode\":\"404\",\"ErrorCachingMinTTL\":10},{\"ErrorCode\":404,\"ResponsePagePath\":\"/404.html\",\"ResponseCode\":\"404\",\"ErrorCachingMinTTL\":10}]},
    \"Origins\":$ORIGINS,\"CacheBehaviors\":$BEHAVIORS,
    \"DefaultCacheBehavior\":{\"TargetOriginId\":\"site-s3\",\"ViewerProtocolPolicy\":\"redirect-to-https\",
      \"CachePolicyId\":\"$CACHE_OPTIMIZED\",\"Compress\":true,
      \"AllowedMethods\":{\"Quantity\":2,\"Items\":[\"GET\",\"HEAD\"],\"CachedMethods\":{\"Quantity\":2,\"Items\":[\"GET\",\"HEAD\"]}}}}"
  DIST_ID=$(aws cloudfront create-distribution --distribution-config "$CONFIG" --query Distribution.Id --output text)
  echo "   created $DIST_ID (goes live in ~5-10 minutes)"
else
  echo "   exists: $DIST_ID"
fi
DOMAIN=$(aws cloudfront get-distribution --id "$DIST_ID" --query Distribution.DomainName --output text)

echo "== 3/4  only this CloudFront may read the bucket"
aws s3api put-bucket-policy --bucket "$BUCKET" --policy "{
  \"Version\":\"2012-10-17\",
  \"Statement\":[{\"Sid\":\"CloudFrontOnly\",\"Effect\":\"Allow\",\"Principal\":{\"Service\":\"cloudfront.amazonaws.com\"},
    \"Action\":\"s3:GetObject\",\"Resource\":\"arn:aws:s3:::$BUCKET/*\",
    \"Condition\":{\"StringEquals\":{\"AWS:SourceArn\":\"arn:aws:cloudfront::$ACCOUNT:distribution/$DIST_ID\"}}}]}"

echo "== 4/4  upload $DIST"
# Files that need the site's own address (link previews, sitemap) carry __SITE_URL__: fill it in now
grep -rl "__SITE_URL__" "$DIST" 2>/dev/null | while read -r f; do sed -i "s#__SITE_URL__#https://$DOMAIN#g" "$f"; done
if [ -d "$DIST/assets" ]; then        # hashed file names: cache for a year
  aws s3 sync "$DIST/assets" "s3://$BUCKET/assets" --delete --only-show-errors \
    --cache-control "public,max-age=31536000,immutable"
fi
aws s3 sync "$DIST" "s3://$BUCKET" --delete --only-show-errors --exclude "assets/*" --cache-control "public,max-age=60"
aws cloudfront create-invalidation --distribution-id "$DIST_ID" --paths "/*" --query Invalidation.Id --output text >/dev/null

echo
echo "Website: https://$DOMAIN"
[ -n "$API_ORIGIN" ] && echo "API:     https://$DOMAIN/api/health  (passed through to the Pi at $API_ORIGIN)"
echo "First time? CloudFront needs ~5-10 minutes before the link works."
