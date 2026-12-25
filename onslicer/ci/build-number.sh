#!/usr/bin/env bash
# Print the fork build number of a commit: how many commits it has on top of the merged
# upstream tags. It depends on the commit alone, so a re-run gives the same number, and
# it only goes up as onslicer moves forward, also across an upstream merge.
#
#   onslicer/ci/build-number.sh [commit]     default: HEAD
#
# Needs the full commit history and the upstream tags.
set -euo pipefail

commit=${1:-HEAD}
tags=$(git tag --merged "$commit" --list 'v[0-9]*')
[ -n "$tags" ] || { echo "build-number: no upstream tag is merged; fetch the tags first" >&2; exit 2; }
sed 's|^|^refs/tags/|' <<< "$tags" | git rev-list --count "$commit" --stdin
