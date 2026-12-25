#!/usr/bin/env bash
# Keeps a release back when upstream added code that prints, uploads or updates by itself.
# The fork must never send a print, and a clean merge of such code shows in no build or test.
#
#   onslicer/ci/upstream-review.sh check <version> [<public version>]
#       May the release go out? <public version> is upstream's version in the newest public
#       release. Exit code 0 = yes. Anything else = no, and one issue per version says why.
#   onslicer/ci/upstream-review.sh approve <version>
#       Somebody has looked. Marks the issue and publishes the draft that waited, after all
#       checks of release.sh. Run by onslicer-review-upstream.yml, which needs write access.
#
# Environment: GH_TOKEN, GITHUB_REPOSITORY; for approve also PUBLISH (see release.sh).
# An approval counts for exactly the list in the issue. Closing the issue is not enough.
set -euo pipefail

# The fork's hooks were written against this version, so nothing up to it is new.
HOOKS_WRITTEN_FOR=02.09.02.65

here=$(cd "$(dirname "$0")" && pwd)
repo=$GITHUB_REPOSITORY
command=$1
version=$2
[[ $version =~ ^[0-9]{2}(\.[0-9]{2}){3}$ ]] || { echo "::error::Not an upstream version: '$version'"; exit 2; }
title="Release $version waits: look at upstream's new code"
label=upstream-review
approved=upstream-reviewed
workflow=onslicer-review-upstream.yml

# "<number> <state> <approved?> <id of the list>" of the issue. Only this workflow's own
# issue counts: anybody can open one with the same title.
find_issue() {
  gh api --paginate "repos/$repo/issues?state=all&labels=$label&per_page=100" |
    jq -r --arg title "$title" --arg approved "$approved" '.[] |
      select(.user.login == "github-actions[bot]" and .title == $title and (has("pull_request") | not)) |
      "\(.number) \(.state) \([.labels[].name] | index($approved) != null) \(.body | capture("<!-- list: (?<id>\\w+) -->").id // "none")"' |
    head -n 1
}

cmd_check() {
  local from=$HOOKS_WRITTEN_FOR list id rc=0 found number state ok old body
  # Zero-padded, so a plain comparison of text is one of versions.
  if [[ ${1:-} =~ ^[0-9]{2}(\.[0-9]{2}){3}$ && $1 > $from ]]; then from=$1; fi
  if [ "$from" = "$version" ]; then return 0; fi

  list=$(python3 "$here/keep-hooks.py" --hold "v$from" "v$version" 2>&1) || rc=$?
  case $rc in
    0) echo "Nothing new in $version (since $from) that prints, uploads or updates."; return 0 ;;
    3) id=$(shasum -a 256 <<< "$list" | cut -c1-16) ;;
    *) list="The search failed, so nobody knows. Compare the two versions by hand."$'\n'"$list"; id=failed ;;
  esac
  echo "$list"

  found=$(find_issue)
  read -r number state ok old <<< "${found:-}" || true
  if [ -n "${number:-}" ] && [ "$ok" = true ] && [ "$old" = "$id" ]; then
    echo "Somebody has looked at this list: issue #$number"
    return 0
  fi

  body="Upstream's version $version has new code that may print, upload, or update the official app. The changes of this fork may not stop it. So the release stays a draft, and the app does not offer it, until somebody has looked.

\`\`\`
$(tr -d '\`' <<< "$list" | cut -c1-240 | head -n 150)
\`\`\`

New since $from. The search only knows the patterns in \`onslicer/ci/new-code-patterns.txt\`. It can miss other new ways to print.

**What to do**

1. For each line: can the app get there, and does a hook in \`onslicer/HOOKS.md\` stop it? If not, add a hook on \`onslicer\`.
2. When all are fine, publish. This also closes the issue:

\`\`\`
gh workflow run $workflow --repo $repo -f version=$version
\`\`\`

Closing this issue by hand does not publish anything.

<!-- list: $id -->"
  if [ -z "${number:-}" ]; then
    gh label create "$label" --repo "$repo" --color D93F0B --force \
      --description "A release waits until somebody has looked at new upstream code"
    gh label create "$approved" --repo "$repo" --color 0E8A16 --force \
      --description "Set by $workflow. Do not set it by hand"
    # The assignment is what notifies the owner: forks are not watched by default.
    gh issue create --repo "$repo" --title "$title" --label "$label" \
      --assignee "${repo%%/*}" --body "$body"
  else
    # Another list than the one somebody approved.
    if [ "$ok" = true ]; then gh issue edit "$number" --repo "$repo" --remove-label "$approved"; fi
    if [ "$old" != "$id" ]; then gh issue edit "$number" --repo "$repo" --body "$body"; fi
    if [ "$state" = closed ]; then gh issue reopen "$number" --repo "$repo"; fi
    echo "Issue #$number"
  fi
  return 1
}

cmd_approve() {
  local found number tag dist commit file
  found=$(find_issue)
  number=${found%% *}
  [ -n "$number" ] || { echo "::error::No release of $version waits for a look."; exit 1; }
  gh issue edit "$number" --repo "$repo" --add-label "$approved"

  tag=$(gh release list --repo "$repo" --limit 100 --json tagName,isDraft \
    --jq '.[] | select(.isDraft) | .tagName' | grep -E "^onslicer-v${version//./\\.}-b[1-9][0-9]*$" |
    sort -t b -k 2 -n | tail -n 1 || true)
  if [ -z "$tag" ]; then
    echo "::notice::There is no draft of $version. Its next green build is published."
  else
    dist=$(mktemp -d)
    gh release download "$tag" --repo "$repo" --dir "$dist"
    commit=$(jq -r .commit "$dist/onslicer-update.json")
    if ! [[ $commit =~ ^[0-9a-f]{40}$ ]] || ! git merge-base --is-ancestor "$commit" HEAD; then
      echo "::error::$tag was not built from a commit of this branch."
      exit 1
    fi
    while read -r file; do
      [ "$(jq -r --arg name "$file" '.assets[] | select(.name == $name) | .sha256' "$dist/onslicer-update.json")" = \
        "$(shasum -a 256 "$dist/$file" | cut -d' ' -f1)" ] || { echo "::error::$file is not the file that was built."; exit 1; }
    done < <(jq -r '.assets[].name' "$dist/onslicer-update.json")
    # Makes the release again from the same files, with all checks.
    SHA=$commit VERSION=$version BUILD=${tag##*-b} "$here/release.sh" "$dist"
    # release.sh takes the label away when the list is not the one in the issue any more.
    found=$(find_issue)
    if [[ $found != "$number "*" true "* ]]; then
      echo "::error::The list has changed. Look at issue #$number again."
      exit 1
    fi
  fi
  gh issue close "$number" --repo "$repo" --reason completed \
    --comment "${GITHUB_ACTOR:-Somebody} has looked at the list: ${RUN_URL:-}"
}

case $command in
  check) cmd_check "${3:-}" ;;
  approve) cmd_approve ;;
  *) echo "usage: $0 check|approve <version>" >&2; exit 2 ;;
esac
