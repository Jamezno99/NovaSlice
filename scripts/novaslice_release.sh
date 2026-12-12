#!/bin/bash
# NovaSlice: adds installers to the checked-out commit's GitHub release, making the release when it is the first, and
# keeps the newest KEEP_RELEASES build releases. The Windows and macOS builds each call it with their own installers.
# Needs GH_TOKEN with contents: write.
#   scripts/novaslice_release.sh FILE...
set -euo pipefail
KEEP_RELEASES=${KEEP_RELEASES:-10}
[ "$#" -gt 0 ] || { echo "No installers to publish" >&2; exit 1; }

tag=$("$(dirname "$0")/novaslice_build_tag.sh")
stamp=${tag#build-}
stamp=${stamp%%-*}
title="NovaSlice ${stamp:0:4}-${stamp:4:2}-${stamp:6:2} ${stamp:8:2}:${stamp:10:2} UTC"

if ! gh release view "$tag" >/dev/null 2>&1; then
    # The other platform's build may make it at the same moment: then this create fails and the upload still works.
    gh release create "$tag" --target "$(git rev-parse HEAD)" --title "$title" --notes "$(git log -1 --format=%B)" ||
        gh release view "$tag" >/dev/null
fi
gh release upload "$tag" "$@" --clobber

# Older build releases go, with their tags.
gh release list --limit 200 --json tagName --jq '.[].tagName' | { grep -E '^build-[0-9]{14}-' || true; } | sort -r |
    tail -n +"$((KEEP_RELEASES + 1))" | while read -r old; do
    gh release delete "$old" --yes --cleanup-tag || true
done
