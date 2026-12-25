#!/usr/bin/env bash
# Publish one tested build as a GitHub release with a manifest for the in-app updater.
#
#   onslicer/ci/release.sh <folder with the two zips>
#   onslicer/ci/release.sh --dry-run <folder>
#       Everything up to the upload, and no change on GitHub. Every full build does this, so
#       that a check that no package can pass shows before the first release needs it. Also
#       takes the zip of one system alone, and builds without a number (BUILD 0).
#
# Environment: GH_TOKEN, GITHUB_REPOSITORY, SHA, VERSION (upstream's), BUILD (see
# build-number.sh), PUBLISH. DRAFT_ONLY=yes: the folder holds the files of the draft that is
# already there; never make a new one (upstream-review.sh).
# Nothing at all is made, not even a draft, when onslicer has a later commit that gets a
# build of its own, or when the commit is not on onslicer. GitHub can repeat an old run.
# A release goes public only if all of these are true, else it stays a draft:
# - PUBLISH is exactly "yes". It is the repository variable ONSLICER_PUBLISH, which the
#   owner sets when the fork is ready for others.
# - The packages carry the fork's own name and bundle id. Nobody should get a self-made
#   app under the vendor's name.
# - Upstream added nothing that may print, upload or update, or somebody has looked at it
#   (upstream-review.sh).
# Needs the full commit history and the upstream tags. Running it again is harmless.
# The app itself runs on macOS 11, but the Onshape engine in it is built for 13.
#
# The updater reads releases/latest/download/onslicer-update.json. That URL only follows
# full releases, so nothing here may ever be marked as a pre-release.
set -euo pipefail

DRY=false
if [ "$1" = --dry-run ]; then
  DRY=true
  shift
  # Also for upstream-review.sh: reads go through, everything else is only printed.
  # shellcheck disable=SC2329
  gh() {
    if [ "$1" = api ] && [[ " $* " != *" -f "* && " $* " != *" -X "* ]]; then command gh "$@"; else echo "Dry run: gh $1 $2"; fi
  }
  export -f gh
fi
dist=$1
repo=$GITHUB_REPOSITORY
base="onslicer-$VERSION-b$BUILD"
tag="onslicer-v$VERSION-b$BUILD"
if [ "$DRY" = true ] && [ "$BUILD" = 0 ]; then
  base="onslicer-$VERSION-$(git rev-parse --short=9 "$SHA")" # as in onslicer-build.yml
elif ! [[ $BUILD =~ ^[1-9][0-9]*$ ]]; then
  echo "::error::Bad build '$BUILD'"
  exit 1
fi
[[ $VERSION =~ ^[0-9]{2}(\.[0-9]{2}){3}$ ]] || { echo "::error::Bad version '$VERSION'"; exit 1; }

refuse() {
  if [ "$DRY" = true ]; then echo "Dry run: a real run would make nothing. $1"; return; fi
  echo "::notice::$1 No release is made."
  echo "**No release.** $1" >> "${GITHUB_STEP_SUMMARY:-/dev/null}"
  exit 0
}
head=$(git ls-remote origin refs/heads/onslicer | cut -f1)
[ -n "$head" ] || { echo "::error::The branch onslicer was not found."; exit 1; }
git cat-file -e "$head^{commit}" 2> /dev/null || git fetch --quiet --no-tags origin "$head"
if ! git merge-base --is-ancestor "$SHA" "$head"; then
  refuse "The commit $SHA is not on onslicer."
else
  later=$(git -c core.quotePath=false diff --name-only --no-renames "$SHA" "$head" | python3 "$(dirname "$0")/needs-build.py")
  if [ -n "$later" ]; then refuse "onslicer has a later commit that gets its own build."; fi
fi

state=""
[ "$DRY" = true ] || state=$(gh release view "$tag" --repo "$repo" --json isDraft --jq .isDraft 2> /dev/null || true)
if [ "$state" = false ]; then
  echo "$tag is already published."
  exit 0
elif [ "${DRAFT_ONLY:-}" = yes ] && [ "$state" != true ]; then
  echo "::error::The draft $tag is gone."
  exit 1
fi

mac="$base-macos-arm64.zip"
win="$base-windows-x64.zip"
zips=()
for file in "$mac" "$win"; do
  if [ -s "$dist/$file" ]; then
    zips+=("$dist/$file")
  elif [ "$DRY" = true ]; then
    echo "Dry run: without $file"
  else
    echo "::error::$file is missing. A release needs both."
    exit 1
  fi
done
[ "${#zips[@]}" -gt 0 ] || { echo "::error::No package of $base in $dist"; exit 1; }

checker="$(dirname "$0")/check-package.py"
python3 "$checker" openssl "${zips[@]}"
if git cat-file -e "$SHA:onslicer/update/app.cmake" 2> /dev/null; then
  python3 "$checker" build "$VERSION" "$BUILD" "${zips[@]}"
fi
# Only "not found" means that there is no public release. After any other error, an old build
# could become the latest one.
if ! previous=$(gh api "repos/$repo/releases/latest" --jq .tag_name 2>&1); then
  if [[ $previous != *"HTTP 404"* ]]; then
    echo "::error::GitHub does not say which release is the latest: $previous"
    exit 1
  fi
  previous=""
fi
previous_build=0
if [[ $previous =~ ^onslicer-v.*-b([0-9]+)$ ]]; then previous_build=${BASH_REMATCH[1]}; else previous=""; fi
if [ "$previous_build" -ge "$BUILD" ] && [ "$BUILD" != 0 ]; then refuse "Build $previous_build is public, and this is build $BUILD."; fi
DRAFT=false
stay_draft() {
  echo "::notice::$1 The release stays a draft."
  echo "**Draft, not published.** $1" >> "${GITHUB_STEP_SUMMARY:-/dev/null}"
  DRAFT=true
}
if [ "${PUBLISH:-}" != yes ]; then stay_draft "The repository variable ONSLICER_PUBLISH is not \"yes\"."; fi
if ! python3 "$checker" identity "${zips[@]}"; then
  if git cat-file -e "$SHA:onslicer/shell/identity.cmake" 2> /dev/null; then
    echo "::error::The source has the fork's identity, but the packages do not."
    exit 1
  fi
  stay_draft "The packages do not have the fork's identity."
fi
public=${previous#onslicer-v}
if ! "$(dirname "$0")/upstream-review.sh" check "$VERSION" "${public%-b*}"; then
  stay_draft "Somebody has to look at upstream's new code first, see the issue \"Release $VERSION waits\"."
fi

# Commit subjects since the previous release, without upstream's own commits. Whole lines,
# at most 4 KB.
exclude=$(git tag --merged "$SHA" --list 'v[0-9]*' | sed 's|^|^refs/tags/|')
if [ -n "$previous" ] && git rev-parse --verify --quiet "refs/tags/$previous^{commit}" > /dev/null; then
  exclude="$exclude"$'\n'"^refs/tags/$previous"
fi
notes=$(git log --format='- %s' "$SHA" --stdin <<< "$exclude" | grep -v '^- Merge ' |
  awk '{ n += length($0) + 1; if (n > 4000) { print "- ..."; exit } print }' || true)
[ -n "$notes" ] || notes="- No changes in the fork's own code."

asset() {
  if ! [ -s "$dist/$1" ]; then echo null; return; fi # only in a dry run
  jq -n --arg name "$1" --arg url "https://github.com/$repo/releases/download/$tag/$1" \
    --argjson size "$(wc -c < "$dist/$1")" --arg sha256 "$(shasum -a 256 "$dist/$1" | cut -d' ' -f1)" \
    '{name: $name, url: $url, size: $size, sha256: $sha256}'
}
manifest="$dist/onslicer-update.json"
if [ "${DRAFT_ONLY:-}" = yes ]; then
  jq -e --arg version "$VERSION" --argjson build "$BUILD" --arg commit "$SHA" \
    '.version == $version and .build == $build and .commit == $commit' "$manifest" > /dev/null ||
    { echo "::error::The manifest of the draft is not for build $BUILD."; exit 1; }
else
  jq -n --arg version "$VERSION" --argjson build "$BUILD" --arg tag "$tag" --arg commit "$SHA" \
    --arg published "$(date -u +%Y-%m-%dT%H:%M:%SZ)" --arg notes "$notes" \
    --arg notes_url "https://github.com/$repo/releases/tag/$tag" \
    --argjson mac "$(asset "$mac")" --argjson win "$(asset "$win")" \
    '{schema: 1, version: $version, build: $build, tag: $tag, commit: $commit,
      published_at: $published, notes: $notes, notes_url: $notes_url,
      min_os: {macos: "13.0", windows: "10.0"},
      assets: {"macos-arm64": $mac, "windows-x64": $win}}' > "$manifest"
fi
cat "$manifest"

body=$(mktemp)
cat > "$body" <<BODY
Bambu Studio $VERSION with the changes of this fork, build $BUILD. Personal build, not affiliated with Bambu Lab.

$notes

The macOS app is not notarized. After a download with a browser: \`xattr -dr com.apple.quarantine <app>\`.

The Windows app needs Microsoft's Visual C++ runtime. If it does not start and names VCRUNTIME140.dll or MSVCP140.dll, install https://aka.ms/vc14/vc_redist.x64.exe.
BODY
if [ "$DRY" = true ]; then
  cat "$body"
  echo "Dry run: every check up to the upload passed for ${#zips[@]} of 2 packages. A real run would make $([ "$DRAFT" = true ] && echo "a draft" || echo "a public release")."
  exit 0
fi
# Always a draft first: nobody gets a file that GitHub did not store as we made it.
if [ "${DRAFT_ONLY:-}" != yes ]; then
  # Left over from a run that was cancelled during the upload.
  if [ "$state" = true ]; then gh release delete "$tag" --repo "$repo" --yes; fi
  gh release create "$tag" "$dist/$mac" "$dist/$win" "$manifest" --repo "$repo" --target "$SHA" \
    --title "Onslicer $VERSION build $BUILD" --notes-file "$body" --draft
fi

stored=$(gh release view "$tag" --repo "$repo" --json assets --jq '.assets[] | "\(.name) \(.size) \(.digest)"' | sort)
wanted=$({
  jq -r '.assets[] | "\(.name) \(.size) sha256:\(.sha256)"' "$manifest"
  asset "$(basename "$manifest")" | jq -r '"\(.name) \(.size) sha256:\(.sha256)"'
} | sort)
if [ "$stored" != "$wanted" ]; then
  echo "::error::The uploaded files are not the ones that were built. The release stays a draft."
  printf 'stored:\n%s\nwanted:\n%s\n' "$stored" "$wanted"
  exit 1
fi
if [ "$DRAFT" = true ]; then
  echo "$tag is a draft"
else
  gh release edit "$tag" --repo "$repo" --draft=false --latest=true
  echo "Published $tag"
fi
