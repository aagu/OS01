#!/usr/bin/env bash
# One-time setup for OS01 GCS candidate persistence (aagu/os01-packages -> gs://craton-repo/candidates/)
# and safe bucket lifecycle rules.
# Run in an environment where `gcloud` is authenticated on project weaarmap and `gh` can configure
# repository variables on aagu/os01-packages.
set -euo pipefail

PROJECT_ID="${PROJECT_ID:-weaarmap}"
BUCKET="${BUCKET:-craton-repo}"
OS01_REPO="${OS01_REPO:-aagu/OS01}"
PACKAGES_REPO="${PACKAGES_REPO:-aagu/os01-packages}"
POOL_ID="${POOL_ID:-ospkg-github}"
PROVIDER_ID="${PROVIDER_ID:-github}"
CANDIDATES_SA_NAME="${CANDIDATES_SA_NAME:-os01-candidates-uploader}"
CANDIDATES_SA="${CANDIDATES_SA_NAME}@${PROJECT_ID}.iam.gserviceaccount.com"

PROJECT_NUMBER="$(gcloud projects describe "$PROJECT_ID" --format='value(projectNumber)')"

if ! gcloud iam service-accounts describe "$CANDIDATES_SA" --project "$PROJECT_ID" >/dev/null 2>&1; then
  gcloud iam service-accounts create "$CANDIDATES_SA_NAME" \
    --display-name='OS01 candidate package uploader' \
    --project "$PROJECT_ID"
fi

CONDITION="expression=resource.name.startsWith(\"projects/_/buckets/${BUCKET}/objects/pkg-cache/\") || resource.name.startsWith(\"projects/_/buckets/${BUCKET}/objects/candidates/\"),title=pkg-cache-prefix-only,description=Restrict candidate uploads to gs://${BUCKET}/pkg-cache/ and legacy candidates/"
LATEST_CONDITION="expression=resource.name.startsWith(\"projects/_/buckets/${BUCKET}/objects/pkg-cache/latest/\") || resource.name.startsWith(\"projects/_/buckets/${BUCKET}/objects/pkg-cache/by-version/\"),title=pkg-cache-mutable-pointers,description=Allow replacing mutable latest and by-version pointers under gs://${BUCKET}/pkg-cache/"

# Least privilege: create + read (for 412 idempotency verification) under candidates/ only.
# Deletion is intentionally excluded and handled exclusively by OS01's lock-aware GC job.
gcloud storage buckets add-iam-policy-binding "gs://${BUCKET}" \
  --member="serviceAccount:${CANDIDATES_SA}" \
  --role=roles/storage.objectCreator \
  --condition="$CONDITION"

gcloud storage buckets add-iam-policy-binding "gs://${BUCKET}" \
  --member="serviceAccount:${CANDIDATES_SA}" \
  --role=roles/storage.objectViewer \
  --condition="$CONDITION"

gcloud storage buckets add-iam-policy-binding "gs://${BUCKET}" \
  --member="serviceAccount:${CANDIDATES_SA}" \
  --role=roles/storage.objectUser \
  --condition="$LATEST_CONDITION"

# Expand the shared GitHub OIDC provider condition so:
#   - aagu/OS01 can authenticate for package-release, package-release-stable, package-candidates-gc
#   - aagu/os01-packages can authenticate for package-candidates
# Per-SA Workload Identity User bindings still strictly isolate which repository can impersonate which SA.
gcloud iam workload-identity-pools providers update-oidc "$PROVIDER_ID" \
  --location=global \
  --workload-identity-pool="$POOL_ID" \
  --attribute-condition="(assertion.repository == '${OS01_REPO}' && (assertion.environment == 'package-release' || assertion.environment == 'package-release-stable' || assertion.environment == 'package-candidates-gc')) || (assertion.repository == '${PACKAGES_REPO}' && assertion.environment == 'package-candidates')" \
  --project "$PROJECT_ID"

gcloud iam service-accounts add-iam-policy-binding "$CANDIDATES_SA" \
  --role=roles/iam.workloadIdentityUser \
  --member="principalSet://iam.googleapis.com/projects/${PROJECT_NUMBER}/locations/global/workloadIdentityPools/${POOL_ID}/attribute.repository/${PACKAGES_REPO}" \
  --project "$PROJECT_ID"

# Apply safe bucket lifecycle rules ONLY for noncurrent object versions and aborted multipart uploads.
# Live candidates/ and objects/sha256/ are NEVER given blind age-based TTLs.
LIFECYCLE_JSON="$(mktemp)"
trap 'rm -f "$LIFECYCLE_JSON"' EXIT
cat > "$LIFECYCLE_JSON" <<'JSON'
{
  "lifecycle": {
    "rule": [
      {
        "action": { "type": "Delete" },
        "condition": {
          "age": 7,
          "isLive": false
        }
      },
      {
        "action": { "type": "AbortIncompleteMultipartUpload" },
        "condition": {
          "age": 1
        }
      }
    ]
  }
}
JSON
gcloud storage buckets update "gs://${BUCKET}" --lifecycle-file="$LIFECYCLE_JSON"

PROVIDER="projects/${PROJECT_NUMBER}/locations/global/workloadIdentityPools/${POOL_ID}/providers/${PROVIDER_ID}"

echo "Setting GitHub Actions repository variables on ${PACKAGES_REPO}..."
gh variable set GCP_WORKLOAD_IDENTITY_PROVIDER --body "$PROVIDER" -R "$PACKAGES_REPO"
gh variable set GCP_SERVICE_ACCOUNT --body "$CANDIDATES_SA" -R "$PACKAGES_REPO"
gh variable set GCS_CANDIDATES_BUCKET --body "$BUCKET" -R "$PACKAGES_REPO"

echo "Done."
echo "  CANDIDATES_SA=${CANDIDATES_SA}"
echo "  PROVIDER=${PROVIDER}"
