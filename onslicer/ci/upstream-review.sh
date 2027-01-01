#!/usr/bin/env bash
# Keeps a release back when upstream added code that prints, uploads or updates by itself.
# The fork must not send a print unless the user chose "Print from this app", and a clean merge of such code shows in no
# build or test.
#
#   onslicer/ci/upstream-review.sh check <version> [<public version>]
#       May the release go out? <public version> is upstream's version in the newest public
#       release. Exit code 0 = yes. 3 = no, and one issue per version says why. Anything else =
#       GitHub did not answer.
#   onslicer/ci/upstream-review.sh approve <version> <id of the list>
#       Somebody has looked at the list with this id. Marks the issue and publishes the draft
#       that waited, after all checks of release.sh. Run by onslicer-review-upstream.yml, which
#       needs write access.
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
    sed -n 1p
}

# Is the approval from a workflow? A label that a person set counts for nothing. Workflows all
# have the same name here, and only this one sets the label. The highest id is the newest event.
label_is_ours() {
  local who
  who=$(gh api --paginate "repos/$repo/issues/$1/events?per_page=100" \
    --jq ".[] | select(.event == \"labeled\" and .label.name == \"$approved\") | \"\(.id) \(.actor.login)\"" |
    sort -n | tail -n 1) || exit 1
  [ "${who#* }" = "github-actions[bot]" ]
}

cmd_check() {
  local from=$HOOKS_WRITTEN_FOR list id rc=0 found number state ok old body cut="" todo
  # Zero-padded, so a plain comparison of text is one of versions.
  if [[ ${1:-} =~ ^[0-9]{2}(\.[0-9]{2}){3}$ && $1 > $from ]]; then from=$1; fi
  if [ "$from" = "$version" ]; then return 0; fi

  list=$(python3 "$here/keep-hooks.py" --hold "v$from" "v$version" 2>&1) || rc=$?
  case $rc in
    0)
      echo "Nothing new in $version (since $from) that prints, uploads or updates."
      # Left from a search that failed, or from other patterns.
      found=$(find_issue)
      read -r number state ok old <<< "${found:-}" || true
      if [ "${state:-}" = open ]; then
        gh issue close "$number" --repo "$repo" --reason "not planned" ||
          echo "::warning::Issue #$number is not needed any more, but could not be closed."
      fi
      return 0 ;;
    # git downloads the files only now, so this is one more question to GitHub. An approval stays.
    4)
      echo "$list"
      exit 1 ;;
    3) id=$(shasum -a 256 <<< "$list" | cut -c1-16) ;;
    # No list, so there is nothing that somebody could approve.
    *) id=none ;;
  esac
  echo "$list"

  found=$(find_issue)
  read -r number state ok old <<< "${found:-}" || true
  if [ -n "${number:-}" ] && [ "$ok" = true ] && [ "$old" = "$id" ] && [ "$id" != none ] && label_is_ours "$number"; then
    echo "Somebody has looked at this list: issue #$number"
    return 0
  fi

  if [ "$(wc -l <<< "$list")" -gt 150 ]; then
    cut="**This is not all: $(($(wc -l <<< "$list") - 150)) more lines are cut off here.** For all of them: \`onslicer/ci/keep-hooks.py --hold v$from v$version\`"$'\n\n'
  fi
  if [ "$id" = none ]; then
    body="**The search failed.** So nobody knows whether upstream's version $version has new code that may print, upload, or update the official app. The release stays a draft, and the app does not offer it, until the search has worked. Nobody can approve this one."
    todo="The error is above. When its cause is gone, build again. If the search then finds something, the list is here:

\`\`\`
gh workflow run onslicer-ci.yml --repo $repo --ref onslicer
\`\`\`"
  else
    body="Upstream's version $version has new code that may print, upload, or update the official app. The changes of this fork may not stop it. So the release stays a draft, and the app does not offer it, until somebody has looked."
    todo="1. For each line: can the app get there, and does a hook in \`onslicer/HOOKS.md\` stop it? If not, add a hook on \`onslicer\`.
2. When all are fine, publish. This also closes the issue:

\`\`\`
gh workflow run $workflow --repo $repo -f version=$version -f list=$id
\`\`\`

The last word stands for exactly this list. If the list here changes, that command no longer publishes anything."
  fi
  body="$body

\`\`\`
$(tr -d '\`' <<< "$list" | cut -c1-240 | sed -n 1,150p)
\`\`\`

${cut}New since $from. The search only knows the patterns in \`onslicer/ci/new-code-patterns.txt\`. It can miss other new ways to print.

**What to do**

$todo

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
    # Another list than the one somebody approved, no list, or a label set by hand.
    if [ "$ok" = true ]; then gh issue edit "$number" --repo "$repo" --remove-label "$approved"; fi
    if [ "$old" != "$id" ] || [ "$id" = none ]; then gh issue edit "$number" --repo "$repo" --body "$body"; fi
    if [ "$state" = closed ]; then gh issue reopen "$number" --repo "$repo"; fi
    echo "Issue #$number"
  fi
  return 3
}

cmd_approve() {
  local seen=$1 found number state ok list tag tags dist commit rc=0 result="has looked at the list"
  if [ "${PUBLISH:-}" != yes ]; then
    echo "::error::Nothing was approved or published: the repository variable ONSLICER_PUBLISH is not \"yes\"."
    exit 1
  fi
  found=$(find_issue)
  read -r number state ok list <<< "${found:-}" || true
  [ -n "${number:-}" ] || { echo "::error::No release of $version waits for a look."; exit 1; }
  if [ "$list" = none ]; then
    echo "::error::The search for new code failed, so issue #$number has no list that somebody could approve."
    exit 1
  fi
  if [ -z "$seen" ] || [ "$seen" != "$list" ]; then
    echo "::error::Issue #$number has the list $list, not '$seen'. Look at it again."
    exit 1
  fi
  # No answer is not the same as no draft. Without set -e in $(...), so in two steps.
  tags=$(gh release list --repo "$repo" --limit 100 --json tagName,isDraft --jq '.[] | select(.isDraft) | .tagName')
  tag=$(grep -E "^onslicer-v${version//./\\.}-b[1-9][0-9]*$" <<< "$tags" | sort -t b -k 2 -n | tail -n 1 || true)
  if [ -z "$tag" ]; then
    echo "::error::There is no draft of $version, so nothing was approved. This makes one: gh workflow run onslicer-ci.yml --ref onslicer"
    exit 1
  fi
  dist=$(mktemp -d)
  gh release download "$tag" --repo "$repo" --dir "$dist" --pattern onslicer-update.json
  commit=$(jq -r .commit "$dist/onslicer-update.json")
  if ! [[ $commit =~ ^[0-9a-f]{40}$ ]] || ! git merge-base --is-ancestor "$commit" HEAD; then
    echo "::error::$tag was not built from a commit of this branch."
    exit 1
  fi

  # First off: a label that is there already, set by hand, would make no event with our name.
  if [ "$ok" = true ]; then gh issue edit "$number" --repo "$repo" --remove-label "$approved"; fi
  gh issue edit "$number" --repo "$repo" --add-label "$approved"
  # All conditions and checks again. The draft stays as it is until it is published.
  SHA=$commit VERSION=$version BUILD=${tag##*-b} "$here/release.sh" --draft || rc=$?
  case $rc in
    0) ;;
    4)
      echo "::warning::$tag was not published, see above. The approval counts for the next green build, if its list is the same."
      result="$result. $tag is too old and stays a draft; the next green build is published" ;;
    *)
      echo "::error::$tag is not public. It is still there as a draft. When the cause is gone, start this again."
      exit 1 ;;
  esac
  gh issue close "$number" --repo "$repo" --reason completed \
    --comment "${GITHUB_ACTOR:-Somebody} $result: ${RUN_URL:-}"
}

case $command in
  check) cmd_check "${3:-}" ;;
  approve) cmd_approve "${3:-}" ;;
  *) echo "usage: $0 check <version> [<public version>] | approve <version> <list>" >&2; exit 2 ;;
esac
