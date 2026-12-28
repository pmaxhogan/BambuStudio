#!/usr/bin/env bash
# Fail when an upstream file differs from the merged upstream tag and onslicer/HOOKS.md
# does not list it, or when a merge left an old row in that table.
#
#   onslicer/ci/check-hooks.sh [commit]     default: HEAD
#
# BEFORE_PUSH: for a push to onslicer, the commit that was its head before.
set -euo pipefail

commit=${1:-HEAD}
upstream=https://github.com/bambulab/BambuStudio.git
version=$(git show "$commit:version.inc" | sed -n 's/^set(SLIC3R_VERSION "\(.*\)").*/\1/p')
tag="refs/tags/v$version"
if ! git rev-parse --verify --quiet "$tag^{commit}" > /dev/null; then
  git fetch --quiet --no-tags --depth 1 "$upstream" "+$tag:$tag"
fi

# The first column of the table, with or without backticks.
# shellcheck disable=SC2016
listed=$({ git show "$commit:onslicer/HOOKS.md" 2> /dev/null || true; } |
  sed -n 's/^| *`\{0,1\}\([^`| ][^`|]*[^`| ]\)`\{0,1\} *|.*/\1/p')
# Without rename detection, a renamed upstream file shows up as deleted.
changed=$(git diff --no-renames --name-only --diff-filter=MDT "$tag" "$commit")

rc=0
while IFS= read -r file; do
  [ -n "$file" ] || continue
  if [ "$file" = version.inc ]; then
    echo "::error file=version.inc::version.inc must stay byte-identical to upstream's v$version (see FORK.md)."
    rc=1
  elif ! grep -qxF -- "$file" <<< "$listed"; then
    echo "::error file=$file::This upstream file differs from v$version but has no row in onslicer/HOOKS.md."
    rc=1
  fi
done <<< "$changed"

# Not an error: upstream may have taken over a change of ours in this very merge.
while IFS= read -r file; do
  if [[ $file == */* || $file == *.* ]] && ! grep -qxF -- "$file" <<< "$changed"; then
    echo "::warning file=onslicer/HOOKS.md::$file is listed but does not differ from v$version."
  fi
done <<< "$listed"

# A union merge of this file leaves a mess that git does not call a conflict.
hooks=$(mktemp)
git show "$commit:onslicer/HOOKS.md" > "$hooks" 2> /dev/null || true
if ! "$(dirname "$0")/tidy-hooks.sh" --check "$hooks"; then
  echo "::error file=onslicer/HOOKS.md::The table is not in order, see above. Run onslicer/ci/tidy-hooks.sh, change by hand what it still names, and commit the result."
  rc=1
fi
rm "$hooks"
# Merges that are on onslicer already were checked when they came. The run for a push to
# onslicer looks at the merges of that push, whether or not another branch had them before.
older=("$tag")
known=${BEFORE_PUSH:-refs/remotes/origin/onslicer}
if git rev-parse --verify --quiet "$known^{commit}" > /dev/null; then older+=("$known"); fi
"$(dirname "$0")/hooks-merges.py" "$commit" "${older[@]}" || rc=1

[ "$rc" = 0 ] && echo "Every changed upstream file is listed ($(grep -c . <<< "$changed") files, base v$version)."
exit "$rc"
