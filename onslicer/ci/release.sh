#!/usr/bin/env bash
# Publish one tested build as a GitHub release with a manifest for the in-app updater.
#
#   onslicer/ci/release.sh <folder with the two zips>
#   onslicer/ci/release.sh --dry-run <folder>
#       Everything up to the upload, and no change on GitHub. Every full build does this, so
#       that a check that no package can pass shows before the first release needs it. Also
#       takes the zip of one system alone, and builds without a number (BUILD 0).
#
#   onslicer/ci/release.sh --draft
#       Publish the draft that is already there (upstream-review.sh). Exit code 0 = it is
#       public. 4 = it is too old, see below. Anything else = it is still a draft.
#
# Environment: GH_TOKEN, GITHUB_REPOSITORY, SHA, VERSION (upstream's), BUILD (see
# build-number.sh), PUBLISH.
# Nothing at all is made, not even a draft, when onslicer has a later commit that gets a
# build of its own, when the commit is not on onslicer, or when a later build is public.
# GitHub can repeat an old run. When GitHub does not answer a question, nothing is made and
# the run is red: no answer never counts as "there is none".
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
FROM_DRAFT=false
case $1 in
  --draft) FROM_DRAFT=true ;;
  --dry-run)
    DRY=true
    shift
    # Also for upstream-review.sh: reads go through, everything else is only printed.
    # shellcheck disable=SC2329
    gh() {
      if [ "$1" = api ] && [[ " $* " != *" -f "* && " $* " != *" -X "* ]]; then command gh "$@"; else echo "Dry run: gh $1 $2"; fi
    }
    export -f gh
    ;;
esac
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

REFUSED=""
refuse() {
  if [ "$DRY" = true ]; then
    REFUSED=$1
    return
  fi
  echo "::notice::$1 No release is made."
  echo "**No release.** $1" >> "${GITHUB_STEP_SUMMARY:-/dev/null}"
  if [ "$FROM_DRAFT" = true ]; then exit 4; else exit 0; fi
}
# The dry run is part of the checks of a merge. One failed request must not make them red.
unanswered() {
  if [ "$DRY" = true ]; then
    echo "::warning::Dry run: not checked, because GitHub did not say $1."
  else
    echo "::error::GitHub did not say $1. Nothing was released. Repeat this job."
    exit 1
  fi
}
in_source() {
  local found
  if ! found=$(git ls-tree --name-only "$SHA" "$1"); then unanswered "whether the source has $1"; fi
  [ -n "$found" ]
}

# Prints why this commit must not be released. Exit code 4 = it must not, 1 = no answer.
guard() {
  local head later rc=0
  head=$(git ls-remote origin refs/heads/onslicer | cut -f1) || return 1
  [ -n "$head" ] || return 1
  git cat-file -e "$head^{commit}" 2> /dev/null || git fetch --quiet --no-tags origin "$head" || return 1
  git merge-base --is-ancestor "$SHA" "$head" || rc=$?
  if [ "$rc" = 1 ]; then
    echo "The commit $SHA is not on onslicer."
    return 4
  fi
  [ "$rc" = 0 ] || return 1
  # An update of the actions does not count: the app in this build is the same.
  later=$(python3 "$(dirname "$0")/updates.py" other-changes "$SHA" "$head" |
    python3 "$(dirname "$0")/needs-build.py") || return 1
  if [ -n "$later" ]; then
    echo "onslicer has a later commit that gets its own build."
    return 4
  fi
}
rc=0
reason=$(guard) || rc=$?
case $rc in
  0) ;;
  4) refuse "$reason" ;;
  *) unanswered "whether $SHA is the newest build of onslicer" ;;
esac

mac="$base-macos-arm64.zip"
win="$base-windows-x64.zip"
state=none # none, or whether the release that is there is a draft
if [ "$DRY" = false ]; then
  if answer=$(gh release view "$tag" --repo "$repo" --json isDraft --jq .isDraft 2>&1); then
    state=$answer
  elif [[ $answer != *"release not found"* ]]; then
    unanswered "whether there is a release $tag: $answer"
  fi
fi
if [ "$state" = false ]; then
  echo "$tag is already published."
  exit 0
fi
# A draft with all files of this build is never deleted and made again. It may have waited for
# the owner, and if the new upload failed, it would be gone.
load_draft() {
  local names folder
  names=$(gh release view "$tag" --repo "$repo" --json assets --jq '.assets[].name' | sort) || unanswered "what is in the draft $tag"
  [ "$names" = "$(printf '%s\n' "$mac" "$win" onslicer-update.json | sort)" ] || return 1
  folder=$(mktemp -d)
  gh release download "$tag" --repo "$repo" --dir "$folder" || unanswered "what is in the draft $tag"
  jq -e --arg version "$VERSION" --argjson build "$BUILD" --arg commit "$SHA" \
    --arg mac "$(shasum -a 256 "$folder/$mac" | cut -d' ' -f1)" --arg win "$(shasum -a 256 "$folder/$win" | cut -d' ' -f1)" \
    '.version == $version and .build == $build and .commit == $commit and
     .assets["macos-arm64"].sha256 == $mac and .assets["windows-x64"].sha256 == $win' \
    "$folder/onslicer-update.json" > /dev/null || return 1
  dist=$folder
}
have_draft=false
if [ "$state" = true ] && load_draft; then
  have_draft=true
  echo "Using the files of the draft $tag"
elif [ "$FROM_DRAFT" = true ]; then
  echo "::error::There is no complete draft $tag."
  exit 1
fi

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
if in_source onslicer/update/app.cmake; then
  python3 "$checker" build "$VERSION" "$BUILD" "${zips[@]}"
fi
# Only "not found" means that there is no public release. After any other error, an old build
# could become the latest one.
if ! previous=$(gh api "repos/$repo/releases/latest" --jq .tag_name 2>&1); then
  if [[ $previous != *"HTTP 404"* ]]; then unanswered "which release is the latest: $previous"; fi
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
  if in_source onslicer/shell/identity.cmake; then
    echo "::error::The source has the fork's identity, but the packages do not."
    exit 1
  fi
  stay_draft "The packages do not have the fork's identity."
fi
public=${previous#onslicer-v}
rc=0
"$(dirname "$0")/upstream-review.sh" check "$VERSION" "${public%-b*}" || rc=$?
case $rc in
  0) ;;
  3) stay_draft "Somebody has to look at upstream's new code first, see the issue \"Release $VERSION waits\"." ;;
  *) unanswered "whether upstream's new code waits for a look" ;;
esac
if [ "$FROM_DRAFT" = true ] && [ "$DRAFT" = true ]; then
  echo "::error::$tag was not published, see above."
  exit 1
fi

# Commit subjects since the previous release, without upstream's own commits. Whole lines,
# at most 4 KB. awk reads to the end: git must not write into a closed pipe.
exclude=$(git tag --merged "$SHA" --list 'v[0-9]*' | sed 's|^|^refs/tags/|')
if [ -n "$previous" ] && git rev-parse --verify --quiet "refs/tags/$previous^{commit}" > /dev/null; then
  exclude="$exclude"$'\n'"^refs/tags/$previous"
fi
notes=$(git log --format='- %s' "$SHA" --stdin <<< "$exclude" |
  awk 'cut || /^- Merge / { next } { n += length($0) + 1; if (n > 4000) { print "- ..."; cut = 1 } else print }')
[ -n "$notes" ] || notes="- No changes in the fork's own code."

asset() {
  if ! [ -s "$dist/$1" ]; then echo null; return; fi # only in a dry run
  jq -n --arg name "$1" --arg url "https://github.com/$repo/releases/download/$tag/$1" \
    --argjson size "$(wc -c < "$dist/$1")" --arg sha256 "$(shasum -a 256 "$dist/$1" | cut -d' ' -f1)" \
    '{name: $name, url: $url, size: $size, sha256: $sha256}'
}
manifest="$dist/onslicer-update.json"
if [ "$have_draft" = false ]; then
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

Do not open a project saved with this build in an older build of Onslicer: the older build updates parts that you said no to.

The macOS app is not notarized. After a download with a browser: \`xattr -dr com.apple.quarantine <app>\`.

The Windows app needs Microsoft's Visual C++ runtime. If it does not start and names VCRUNTIME140.dll or MSVCP140.dll, install https://aka.ms/vc14/vc_redist.x64.exe.
BODY
if [ "$DRY" = true ]; then
  cat "$body"
  echo "Dry run: every check up to the upload passed for ${#zips[@]} of 2 packages. A real run of this build on onslicer would make $([ "$DRAFT" = true ] && echo "a draft" || echo "a public release")."
  if [ -n "$REFUSED" ]; then echo "Right now it would make nothing: $REFUSED"; fi
  exit 0
fi
# Always a draft first: nobody gets a file that GitHub did not store as we made it.
if [ "$have_draft" = false ]; then
  # Not complete: left over from a run that was cancelled during the upload.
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
  # The target again: somebody could have changed it in the draft, and the tag goes there.
  gh release edit "$tag" --repo "$repo" --target "$SHA" --draft=false --latest=true
  echo "Published $tag"
fi
