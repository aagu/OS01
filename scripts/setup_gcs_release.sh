#!/usr/bin/env bash
# One-time setup for OS01 ospkg v2 GCS publishing via GitHub Actions WIF.
# Run this in an environment where `gcloud` is logged in with IAM/storage admin
# permissions on project weaarmap and `gh` is authenticated for aagu/OS01.
set -euo pipefail

PROJECT_ID="${PROJECT_ID:-weaarmap}"
BUCKET="${BUCKET:-craton-repo}"
GITHUB_REPO="${GITHUB_REPO:-aagu/OS01}"
POOL_ID="${POOL_ID:-ospkg-github}"
PROVIDER_ID="${PROVIDER_ID:-github}"
SA_NAME="${SA_NAME:-os01-packages-publisher}"
SA="${SA_NAME}@${PROJECT_ID}.iam.gserviceaccount.com"

PROJECT_NUMBER="$(gcloud projects describe "$PROJECT_ID" --format='value(projectNumber)')"

gcloud services enable \
  iam.googleapis.com \
  iamcredentials.googleapis.com \
  sts.googleapis.com \
  storage.googleapis.com \
  --project "$PROJECT_ID"

if ! gcloud iam service-accounts describe "$SA" --project "$PROJECT_ID" >/dev/null 2>&1; then
  gcloud iam service-accounts create "$SA_NAME" \
    --display-name='OS01 ospkg publisher' \
    --project "$PROJECT_ID"
fi

gcloud storage buckets add-iam-policy-binding "gs://${BUCKET}" \
  --member="serviceAccount:${SA}" \
  --role=roles/storage.objectUser

if ! gcloud iam workload-identity-pools describe "$POOL_ID" --location=global --project "$PROJECT_ID" >/dev/null 2>&1; then
  gcloud iam workload-identity-pools create "$POOL_ID" \
    --location=global \
    --display-name='OS01 ospkg GitHub' \
    --project "$PROJECT_ID"
fi

if ! gcloud iam workload-identity-pools providers describe "$PROVIDER_ID" \
  --location=global \
  --workload-identity-pool="$POOL_ID" \
  --project "$PROJECT_ID" >/dev/null 2>&1; then
  gcloud iam workload-identity-pools providers create-oidc "$PROVIDER_ID" \
    --location=global \
    --workload-identity-pool="$POOL_ID" \
    --display-name='GitHub' \
    --issuer-uri=https://token.actions.githubusercontent.com \
    --attribute-mapping='google.subject=assertion.sub,attribute.repository=assertion.repository,attribute.repository_owner=assertion.repository_owner,attribute.environment=assertion.environment' \
    --attribute-condition="assertion.repository == '${GITHUB_REPO}' && (assertion.environment == 'package-release' || assertion.environment == 'package-release-stable')" \
    --project "$PROJECT_ID"
fi

gcloud iam service-accounts add-iam-policy-binding "$SA" \
  --role=roles/iam.workloadIdentityUser \
  --member="principalSet://iam.googleapis.com/projects/${PROJECT_NUMBER}/locations/global/workloadIdentityPools/${POOL_ID}/attribute.repository/${GITHUB_REPO}" \
  --project "$PROJECT_ID"

PROVIDER="projects/${PROJECT_NUMBER}/locations/global/workloadIdentityPools/${POOL_ID}/providers/${PROVIDER_ID}"

echo "Verifying public read IAM on gs://${BUCKET}..."
gcloud storage buckets get-iam-policy "gs://${BUCKET}" --format=json

echo "Setting GitHub Actions repository variables on ${GITHUB_REPO}..."
gh variable set GCP_WORKLOAD_IDENTITY_PROVIDER --body "$PROVIDER" -R "$GITHUB_REPO"
gh variable set GCP_SERVICE_ACCOUNT --body "$SA" -R "$GITHUB_REPO"

echo "Done."
echo "  GCP_WORKLOAD_IDENTITY_PROVIDER=${PROVIDER}"
echo "  GCP_SERVICE_ACCOUNT=${SA}"
