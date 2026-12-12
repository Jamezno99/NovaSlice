#!/bin/bash
# NovaSlice: prints the release tag of the checked-out commit, "build-<UTC commit time>-<7-digit commit>". The app
# carries it (NOVASLICE_BUILD_TAG) and its updater compares it with the tags of the GitHub releases.
set -euo pipefail
stamp=$(TZ=UTC0 git log -1 --format=%cd --date=format-local:%Y%m%d%H%M%S)
echo "build-${stamp}-$(git rev-parse --short=7 HEAD)"
