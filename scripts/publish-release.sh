#!/usr/bin/env bash
set -euo pipefail

assets=("$1"/*)
title="Apium-3D-Viewer $RELEASE_VERSION"
repo="repos/$GITHUB_REPOSITORY"

check_tag() {
  local ref commit
  ref=$(gh api "$repo/git/ref/tags/$RELEASE_TAG")
  commit=$(jq -er '.object.sha' <<< "$ref")
  if [[ $(jq -er '.object.type' <<< "$ref") == tag ]]; then
    commit=$(gh api "$repo/git/tags/$commit" --jq 'select(.object.type == "commit") | .object.sha')
  fi
  if [[ "$commit" != "$(git rev-parse HEAD)" ]]; then
    echo "::error::Tag $RELEASE_TAG no longer points to the built commit."
    exit 1
  fi
}

check_tag
if release=$(gh release view "$RELEASE_TAG" --json apiUrl,isDraft,name,author); then
  if [[ $(jq -r '.isDraft' <<< "$release") == false ]]; then
    gh release verify "$RELEASE_TAG"
    exit
  fi
  if ! jq -e --arg title "$title" '.name == $title and .author.login == "github-actions[bot]"' <<< "$release" >/dev/null; then
    echo "::error::The existing draft for $RELEASE_TAG was not created by this release workflow."
    exit 1
  fi
else
  gh release create "$RELEASE_TAG" --verify-tag --draft --title "$title" --generate-notes
  release=$(gh release view "$RELEASE_TAG" --json apiUrl)
fi

gh release upload "$RELEASE_TAG" "${assets[@]}" --clobber
release_api=$(jq -er '.apiUrl' <<< "$release")
uploaded=$(gh api "$release_api/assets" --paginate --slurp | jq -r '.[][] | "\(.digest)  \(.name)"' | LC_ALL=C sort)
expected=$(cd "$1" && sha256sum --binary -- * | sed -E 's/^([a-f0-9]{64}) \*/sha256:\1  /' | LC_ALL=C sort)
if [[ "$uploaded" != "$expected" ]]; then
  echo '::error::The draft assets do not match the packaged files and checksum manifest.'
  exit 1
fi

check_tag
gh release edit "$RELEASE_TAG" --draft=false
for attempt in {1..6}; do
  if gh release verify "$RELEASE_TAG"; then
    exit 0
  fi
  if [[ $attempt -lt 6 ]]; then
    sleep 10
  fi
done
exit 1
