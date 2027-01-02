#!/usr/bin/env bash
# Steps of .github/workflows/onslicer-sync-upstream.yml. See FORK.md for the design.
#
#   sync-upstream.sh mirror|prepare|land|report
#
# Environment: GH_TOKEN, GITHUB_REPOSITORY, GITHUB_OUTPUT, TARGET, plus the values the
# workflow passes from one job to the next.
set -euo pipefail

UPSTREAM=bambulab/BambuStudio
DEFAULT_TARGET=onslicer
TARGET=${TARGET:-$DEFAULT_TARGET}
TAG_GLOB='v[0-9][0-9].[0-9][0-9].[0-9][0-9].[0-9][0-9]'
TAG_RE='^v[0-9]{2}\.[0-9]{2}\.[0-9]{2}\.[0-9]{2}$'
LABEL=needs-manual-merge
# onslicer-ci.yml looks for this name too.
STATUS_CONTEXT=onslicer-sync/build
RUN_URL="${GITHUB_SERVER_URL:-https://github.com}/$GITHUB_REPOSITORY/actions/runs/${GITHUB_RUN_ID:-0}"
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)

# Test runs against another target get their own branch names and tracking issue.
if [ "$TARGET" = "$DEFAULT_TARGET" ]; then
  BRANCH_PREFIX="onslicer-sync/"
  ISSUE_TITLE="Upstream sync needs attention"
else
  BRANCH_PREFIX="onslicer-sync-test/$TARGET/"
  ISSUE_TITLE="Upstream sync needs attention (test target $TARGET)"
fi

output() { echo "$1=$2" | tee -a "$GITHUB_OUTPUT"; }

fetch_upstream() {
  git remote add upstream "https://github.com/$UPSTREAM.git" 2>/dev/null || true
  git fetch --quiet --no-tags upstream \
    '+refs/heads/master:refs/remotes/upstream/master' "+refs/tags/$1:refs/tags/$1"
}

# Workflow files in commit $1 that are neither the fork's own nor disabled at GitHub. Its list
# decides, not what was pushed before: a file that is not on the default branch and never ran
# is not in the list (measured), so it cannot be disabled, and a new version of it may run.
new_workflows() {
  local safe files
  safe=$(gh api --paginate "repos/$GITHUB_REPOSITORY/actions/workflows?per_page=100" \
    --jq '.workflows[] | select(.state | startswith("disabled")) | .path') || return 1
  files=$(git ls-tree --name-only "refs/remotes/origin/$TARGET" .github/workflows/) || return 1
  safe+=$'\n'$(grep '^\.github/workflows/onslicer-' <<< "$files" || true)
  files=$(git ls-tree --name-only "$1" .github/workflows/) || return 1
  grep -vxF -e "$safe" <<< "$files" || true
}

# Push without force. Sets PUSH_ERROR to none, workflows (no token here may touch
# .github/workflows), new-workflows or other. The built-in token goes first: its pushes start
# no other workflow. SYNC_TOKEN is only for what the built-in token may not push. Its pushes do
# start workflows, and GitHub cannot disable a file that it has never seen. So a person has to
# look at a new one first: it could publish something in the name of this repository.
try_push() {
  local log auth new key=http.https://github.com/.extraheader
  PUSH_ERROR=none
  if log=$(git push origin "$1" 2>&1); then
    echo "$log"
    return 0
  fi
  echo "$log"
  PUSH_ERROR=other
  grep -q "without .workflows. permission" <<< "$log" || return 1
  PUSH_ERROR=workflows
  if [ -z "${SYNC_TOKEN:-}" ]; then
    echo "SYNC_TOKEN is not set; upstream changes that touch workflow files cannot be pushed." >> "$GITHUB_STEP_SUMMARY"
    return 1
  fi
  if ! new=$(new_workflows "${1%%:*}"); then
    PUSH_ERROR=other
    echo "GitHub did not say which workflows are disabled. Nothing is pushed with SYNC_TOKEN."
    return 1
  fi
  if [ -n "$new" ]; then
    PUSH_ERROR="new-workflows"
    printf 'Upstream added workflows. A person has to push them:\n%s\n' "$new" | tee -a "$GITHUB_STEP_SUMMARY"
    return 1
  fi
  echo "Trying again with SYNC_TOKEN."
  auth=$(printf 'x-access-token:%s' "$SYNC_TOKEN" | base64 | tr -d '\n')
  echo "::add-mask::$auth"
  # The empty value drops the header with the built-in token that checkout configured.
  if log=$(GIT_CONFIG_COUNT=2 GIT_CONFIG_KEY_0=$key GIT_CONFIG_VALUE_0="" \
      GIT_CONFIG_KEY_1=$key GIT_CONFIG_VALUE_1="AUTHORIZATION: basic $auth" \
      git push origin "$1" 2>&1); then
    echo "$log"
    PUSH_ERROR=none
    return 0
  fi
  echo "$log"
  return 1
}

# The open sync PR for a head branch. gh's --head matches the branch name only, so a
# stranger's fork could use the same name: require a head in this repository.
find_pr() {
  gh pr list --repo "$GITHUB_REPOSITORY" --state open --base "$TARGET" --head "$1" \
    --json number,isCrossRepository \
    --jq '[.[] | select(.isCrossRepository | not)][0].number // empty'
}

set_status() {
  gh api --silent "repos/$GITHUB_REPOSITORY/statuses/$1" \
    -f state="$2" -f context="$STATUS_CONTEXT" -f description="$3" -f target_url="$RUN_URL"
}

# --- mirror: fast-forward master to upstream master -----------------------------------
cmd_mirror() {
  fetch_upstream 'v*'
  if try_push refs/remotes/upstream/master:refs/heads/master; then
    output result ok
  else
    echo "::warning::The master mirror was not updated ($PUSH_ERROR)."
    output result "$PUSH_ERROR"
  fi
}

# The branch on which somebody tests commits for onslicer and the time of the oldest of them, or
# nothing. A sync that lands before them would make their push fail, and all their tests would start
# again. updates.py waits for the same.
staged_commits() {
  local name list ahead first oldest="" branch=""
  [ "$TARGET" = "$DEFAULT_TARGET" ] || return 0
  list=$(git ls-remote origin refs/heads/merge-staging refs/heads/merge-staging-wip) || return 1
  git fetch --quiet --no-tags origin "+refs/heads/$TARGET:refs/remotes/origin/$TARGET" || return 1
  while read -r _ name; do
    [ -n "$name" ] || continue
    git fetch --quiet --no-tags origin "$name" || return 1
    ahead=$(git rev-list --count "refs/remotes/origin/$TARGET..FETCH_HEAD") || return 1
    [ "$ahead" != 0 ] || continue
    # The branch's own line only: a merge brings commits that can be much older.
    first=$(git log --first-parent --format=%ct "refs/remotes/origin/$TARGET..FETCH_HEAD" | sort -n | sed -n 1p) || return 1
    if [ -z "$oldest" ] || [ "$first" -lt "$oldest" ]; then
      oldest=$first
      branch=${name#refs/heads/}
    fi
  done <<< "$list"
  [ -z "$branch" ] || echo "$branch $oldest"
}

# --- prepare: find the tag, build the merge commit, open or reuse the PR --------------
finish_prepare() {
  output state "$1"
  exit 0
}

# stdin: upstream's releases. The highest stable one that is newer by date than $1 but
# lower by number.
newest_skipped() {
  jq -r --arg current "$1" --arg re "$TAG_RE" '
    ([.[] | select(.tag_name == $current)][0].published_at // "9999") as $since |
    [.[] | select((.draft or .prerelease) | not) | select(.published_at > $since) | .tag_name |
      select(test($re) and . < $current)] | max // empty'
}

cmd_prepare() {
  fetch_upstream 'v*'
  git fetch --quiet --no-tags origin "+refs/heads/$TARGET:refs/remotes/origin/$TARGET"
  local target tag tag_sha current branch head cand worktree rc
  target=$(git rev-parse "refs/remotes/origin/$TARGET")

  # Stable and pre-release versions share one numbering, so the highest number is the
  # newest. A stable hotfix with a lower number than a merged pre-release is skipped.
  tag=${TAG:-}
  if [ -z "$tag" ]; then
    tag=$(gh api "repos/$UPSTREAM/releases?per_page=50" \
      --jq '.[] | select(.draft | not) | .tag_name' |
      grep -E "$TAG_RE" | sort | tail -n 1)
  fi
  [[ $tag =~ $TAG_RE ]] || { echo "::error::Not an upstream version tag: '$tag'"; exit 1; }
  tag_sha=$(git rev-parse --verify "refs/tags/$tag^{commit}")
  current=$(git tag --merged "$target" --list "$TAG_GLOB" | sort | tail -n 1)
  output tag "$tag"
  output current "$current"
  output target_sha "$target"

  # A stable release that came out after the merged pre-release but has a lower number is
  # never merged by itself. Say so instead of passing over it in silence.
  if [ -z "${TAG:-}" ]; then
    local hotfix
    hotfix=$(gh api "repos/$UPSTREAM/releases?per_page=50" | newest_skipped "$current")
    if [ -n "$hotfix" ] && ! git merge-base --is-ancestor "refs/tags/$hotfix" "$target"; then
      output skipped "$hotfix"
    fi
  fi

  if git merge-base --is-ancestor "$tag_sha" "$target" || [[ ! $tag > $current ]]; then
    echo "$TARGET is on $current; $tag is not newer."
    finish_prepare up-to-date
  fi

  local staged
  staged=$(staged_commits)
  if [ -n "$staged" ]; then
    echo "::notice::$tag waits: ${staged% *} has commits that are not on $TARGET yet."
    # Days, counted from the oldest waiting commit: a newer tag does not start the count again.
    output reason "$((($(date +%s) - ${staged#* }) / 86400))"
    finish_prepare waits
  fi

  branch="$BRANCH_PREFIX$tag"
  output branch "$branch"
  head=$(git ls-remote origin "refs/heads/$branch" | cut -f1)
  [ -z "$head" ] || git fetch --quiet --no-tags origin "$head"

  # Merge in a separate work tree: this script must not change under its own feet.
  worktree=$(mktemp -d)/merge
  git worktree add --quiet --detach "$worktree" "$target"
  rc=0
  if [ -n "$head" ] && [ "$head" != "$tag_sha" ] && git merge-base --is-ancestor "$tag_sha" "$head"; then
    # A merge from an earlier run, or one that a person resolved and pushed. Keep it
    # and only add what is new on the target.
    if git merge-base --is-ancestor "$target" "$head"; then
      git -C "$worktree" checkout --quiet --detach "$head"
    else
      git -C "$worktree" merge --no-ff -m "chore(sync): merge $branch into $TARGET" "$head" || rc=1
    fi
  else
    (cd "$worktree" && "$here/merge-tag.sh" "$tag") || rc=$?
  fi

  if [ "$rc" = 1 ]; then
    output conflicts "$(git -C "$worktree" diff --name-only --diff-filter=U | jq -Rsc 'split("\n") | map(select(. != ""))')"
    # Push the bare tag so that the PR exists and shows the conflict.
    if [ -n "$head" ] || try_push "$tag_sha:refs/heads/$branch"; then
      open_pr "$branch" "$tag" "$current"
    fi
    finish_prepare conflict
  fi
  [ "$rc" = 0 ] || exit "$rc"

  cand=$(git -C "$worktree" rev-parse HEAD)
  output sha "$cand"

  # The fork has upstream's version, unchanged. See FORK.md.
  if [ "$(git rev-parse "$cand:version.inc")" != "$(git rev-parse "$tag_sha:version.inc")" ]; then
    output reason version
    finish_prepare blocked
  fi
  # A build does not notice conflict markers in JSON or text files.
  # Exit code 1 = no file has any. Above that, git could not search.
  local file marked
  marked=$(git -C "$worktree" grep -lIE '^(<<<<<<<|>>>>>>>) ') || rc=$?
  if [ "$rc" -gt 1 ]; then
    echo "::error::git could not search for conflict markers."
    exit "$rc"
  fi
  while IFS= read -r file; do
    [ -n "$file" ] || continue
    [ "$(git rev-parse "$cand:$file")" = "$(git rev-parse --verify --quiet "$tag_sha:$file")" ] && continue
    echo "Conflict marker left in $file"
    output reason markers
    finish_prepare blocked
  done <<< "$marked"

  if [ "$cand" != "$head" ] && ! try_push "$cand:refs/heads/$branch"; then
    output reason "$PUSH_ERROR"
    finish_prepare blocked
  fi
  open_pr "$branch" "$tag" "$current"

  if [ "${FORCE:-false}" != true ] && [ "$(gh api "repos/$GITHUB_REPOSITORY/commits/$cand/status" \
      --jq "[.statuses[] | select(.context == \"$STATUS_CONTEXT\")][0].state // empty")" = failure ]; then
    echo "$cand already failed its build and nothing changed since. Not building it again."
    finish_prepare known-red
  fi
  finish_prepare candidate
}

# New code of upstream that may need a hook of the fork, for example a new way to print. No
# conflict, build or test shows it. The text is upstream's, so it stays inside a code block.
new_code() {
  local list all rc=0
  all=$(python3 "$here/keep-hooks.py" --new "$1" "$2" 2>&1) || all="The search failed. Compare the versions by hand."$'\n'"$all"
  list=$(tr -d '`' <<< "$all" | cut -c1-240 | sed -n 1,100p)
  if [ "$(wc -l <<< "$all")" -gt 100 ]; then
    list="$list"$'\n'"... and $(($(wc -l <<< "$all") - 100)) more lines. All: onslicer/ci/keep-hooks.py --new $1 $2"
  fi
  printf '**New code of upstream that may need a hook of the fork**\n\n```\n%s\n```\n\n' "${list:-Nothing found.}"
  echo "The search only knows the patterns in \`onslicer/ci/new-code-patterns.txt\`. It can miss other new ways to print."
  python3 "$here/keep-hooks.py" --hold "$1" "$2" > /dev/null 2>&1 || rc=$?
  if [ "$rc" != 0 ]; then
    echo "The merge lands when it is green, but **the release stays a draft until somebody has looked** at the new code that may print, upload or update. An issue will say how to publish it."
  fi
}

open_pr() {
  local branch=$1 tag=$2 current=$3 pr old new
  pr=$(find_pr "$branch")
  if [ -z "$pr" ]; then
    new=$(new_code "$current" "$tag")
    echo "$new" >> "${GITHUB_STEP_SUMMARY:-/dev/null}"
    pr=$(gh pr create --repo "$GITHUB_REPOSITORY" --base "$TARGET" --head "$branch" \
      --title "chore(sync): merge upstream $tag" \
      --body "Automated merge of upstream \`$tag\` into \`$TARGET\` (currently on \`$current\`).

It lands by itself when the full build and the tests pass. If it conflicts or the build is red it stays open with the \`$LABEL\` label. See FORK.md.

$new" |
      grep -oE '[0-9]+$')
  fi
  output pr "$pr"
  # Only the newest tag matters: close PRs for older ones.
  gh pr list --repo "$GITHUB_REPOSITORY" --state open --base "$TARGET" \
    --json number,isCrossRepository,headRefName \
    --jq ".[] | select((.isCrossRepository | not) and (.headRefName | startswith(\"$BRANCH_PREFIX\")) and .number != $pr) | .number" |
    while IFS= read -r old; do
      gh pr close "$old" --repo "$GITHUB_REPOSITORY" --comment "Superseded by #$pr. The branch is kept."
    done
}

# --- land: fast-forward the target to the exact commit that was built ------------------
cmd_land() {
  local facts want i file
  want="false $BRANCH $SHA $TARGET"
  facts=$(gh pr view "$PR" --repo "$GITHUB_REPOSITORY" \
    --json isCrossRepository,headRefName,headRefOid,baseRefName \
    --jq '"\(.isCrossRepository) \(.headRefName) \(.headRefOid) \(.baseRefName)"')
  if [ "$facts" != "$want" ]; then
    echo "::error::PR #$PR is '$facts', expected '$want'. Not landing it."
    exit 1
  fi
  # Asked again, because the build took hours. The next run merges and builds again.
  local staged
  staged=$(staged_commits)
  if [ -n "$staged" ]; then
    echo "::notice::Not landed: ${staged% *} has commits that are not on $TARGET yet."
    output result waits
    exit 0
  fi
  set_status "$SHA" success "Build and tests passed"

  # No force: this fails if the target moved while the build ran, so what lands is
  # always exactly what was tested. GitHub marks the PR as merged by itself.
  if ! try_push "$SHA:refs/heads/$TARGET"; then
    # onslicer-ci.yml skips a commit with "success", because this workflow releases it. When a
    # person pushes it, nobody would.
    set_status "$SHA" pending "Tested, but not landed. The push by hand builds and releases it"
    git fetch --quiet --no-tags origin "+refs/heads/$TARGET:refs/remotes/origin/$TARGET"
    if ! git merge-base --is-ancestor "refs/remotes/origin/$TARGET" "$SHA"; then
      echo "::warning::$TARGET moved during the build. The next run merges and builds again."
      output result moved
      exit 0
    fi
    output result "$PUSH_ERROR"
    exit 0
  fi
  output result landed
  gh pr edit "$PR" --repo "$GITHUB_REPOSITORY" --remove-label "$LABEL" || true
  # Deleting the branch before GitHub noticed the merge would close the PR as unmerged.
  for i in 1 2 3 4 5 6 7 8; do
    if [ "$(gh pr view "$PR" --repo "$GITHUB_REPOSITORY" --json state --jq .state)" = MERGED ]; then
      git push origin --delete "$BRANCH"
      break
    fi
    echo "PR #$PR is not marked as merged yet ($i)"
    sleep 5
  done

  disable_inherited
}

# Upstream may have added workflows. Only the fork's own may run here, and GitHub's own ones
# (dynamic/dependabot/... and the like).
disable_inherited() {
  local i file
  gh workflow list --repo "$GITHUB_REPOSITORY" --json id,path \
    --jq '.[] | select(.path | startswith(".github/workflows/") and (startswith(".github/workflows/onslicer-") | not)) | "\(.id) \(.path)"' |
    while read -r i file; do
      echo "Disabling inherited workflow $file"
      gh workflow disable "$i" --repo "$GITHUB_REPOSITORY"
    done
}

# --- report: keep ONE tracking issue in step with the state ----------------------------
local_merge_steps() {
  cat <<STEPS
\`\`\`
git fetch upstream --tags && git fetch origin
git switch -C sync origin/$TARGET
onslicer/ci/merge-tag.sh $TAG      # on conflicts: fix the files, git add -A, git commit
git push origin HEAD:refs/heads/$BRANCH
gh workflow run onslicer-sync-upstream.yml --repo $GITHUB_REPOSITORY
\`\`\`
STEPS
}

token_note="Upstream changed files in \`.github/workflows\`. The built-in token may not push that, and the \`SYNC_TOKEN\` secret (see FORK.md) is missing, expired or lacks the Workflows permission."

new_note="Upstream added a new workflow file. The run's summary names it. A push starts it here if its \`on:\` says so, and it could publish something in the name of this repository. GitHub cannot disable a file that it has not seen yet. So look at it first. Right after the push: \`gh workflow disable <file name>\`, and cancel what it started. The daily sync also disables it."

cmd_report() {
  local problems="" kind="" body issue old old_kind failed facts days
  # The merge is not done yet. With nothing to report, that is not the same as "in sync".
  local pending=false
  # This run cannot say how the merge ends: "waits" (for a staging branch), "runner", or
  # "prepare" (that job failed).
  local unknown="" kept="" section k carried=""
  local kept_tag kept_commit earlier
  local note="This was found for an earlier commit and is not checked again while the sync waits."
  # Every day, because a person may have pushed the last merge.
  disable_inherited || echo "::warning::The inherited workflows could not be checked."
  # The marks around a problem let a later run take it over while it cannot check the merge.
  add() { kind="$kind $1"; problems="$problems<!-- problem: $1 -->"$'\n'"### $2"$'\n\n'"$3"$'\n'"<!-- /problem -->"$'\n\n'; }

  case "$MIRROR" in
    ok) ;;
    workflows) add mirror "The master mirror is behind upstream" "$token_note

\`\`\`
git fetch upstream && git push origin upstream/master:refs/heads/master
\`\`\`" ;;
    new-workflows) add mirror-new-workflow "Upstream added a new workflow, and the mirror is behind" "$new_note

\`\`\`
git fetch upstream && git push origin upstream/master:refs/heads/master
\`\`\`" ;;
    *) add mirror-error "The master mirror was not updated" "See the \`mirror\` job of the run. \`master\` must only ever hold upstream commits." ;;
  esac

  if [ -n "${SKIPPED:-}" ]; then
    add "skipped-$SKIPPED" "The stable release $SKIPPED is not merged" "It came out after \`$CURRENT\`, which \`$TARGET\` has, but its number is lower, and the sync only moves up. See \"Skipped stable release\" in \`onslicer/ci/FIX-SYNC.md\`."
  fi

  case "$STATE" in
    up-to-date) ;;
    waits)
      # REASON: how many days old the oldest waiting commit is.
      pending=true unknown=waits
      if [ "$REASON" -ge 7 ]; then
        add "waits-$TAG" "$TAG waits for merge-staging" "\`merge-staging\` or \`merge-staging-wip\` has commits that are not on \`$TARGET\`, and the oldest of them is more than a week old. They may still be in testing: do not merge or delete the branch to get the sync going; tell the owner. The sync goes on by itself when neither branch has commits that \`$TARGET\` lacks."
      fi ;;
    conflict) add "conflict-$TAG" "$TAG conflicts with the fork's changes" "$(local_merge_steps)" ;;
    known-red) add "red-$TAG" "$TAG does not build with the fork's changes" "The same commit failed before, so it was not built again. Fix it on \`$TARGET\` or on \`$BRANCH\`; to retry unchanged, run the sync workflow with \`force\`." ;;
    blocked)
      case "$REASON" in
        workflows) add "token-$TAG" "$TAG has to be pushed by hand" "$token_note

$(local_merge_steps)" ;;
        new-workflows) add "new-workflow-$TAG" "$TAG has a new workflow and has to be pushed by hand" "$new_note

$(local_merge_steps)" ;;
        version) add "version-$TAG" "version.inc differs from $TAG" "It must stay byte-identical to upstream: \`git checkout $TAG -- version.inc\` on \`$BRANCH\`." ;;
        markers) add "markers-$TAG" "Conflict markers are left on $BRANCH" "The \`prepare\` job log names the file." ;;
        *) add "push-$TAG" "The merge of $TAG could not be pushed" "See the \`prepare\` job of the run." ;;
      esac ;;
    candidate)
      # When a job gets no runner, the job is "cancelled" but the result above it can be
      # "failure". When a job runs into its time limit, both are "cancelled".
      # Only the jobs of the build count, not for example a failed "Mirror master".
      local dropped=0
      if [ "$BUILD" = failure ] || [ "$BUILD" = cancelled ]; then
        failed=$("$here/lost-runner.sh" failed "$GITHUB_RUN_ID" "${GITHUB_RUN_ATTEMPT:-1}" |
          jq -c 'select(.name | startswith("Build / "))')
        "$here/lost-runner.sh" state "$GITHUB_RUN_ID" "${GITHUB_RUN_ATTEMPT:-1}" || dropped=$?
        case $dropped in 0 | 3 | 4) ;; *) echo "::error::GitHub did not say why the build has no result."; exit 1 ;; esac
        if [ -n "$failed" ]; then BUILD=failure; elif [ "$dropped" != 4 ]; then BUILD=cancelled; fi
      fi
      case "$BUILD" in
        success)
          case "$LAND" in
            landed)
              if [ "$TARGET" = "$DEFAULT_TARGET" ] && [ "$RELEASE" != success ]; then
                add "release-$TAG" "$TAG landed but was not released" "Run \`gh workflow run onslicer-ci.yml --ref $TARGET\` to build and publish it again."
              fi ;;
            moved | waits) pending=true ;;
            workflows) add "land-$TAG" "$TAG is tested but has to be landed by hand" "$token_note

\`\`\`
git fetch origin && git push origin $SHA:refs/heads/$TARGET
\`\`\`" ;;
            new-workflows) add "land-new-workflow-$TAG" "$TAG is tested, but has a new workflow and has to be landed by hand" "$new_note

\`\`\`
git fetch origin && git push origin $SHA:refs/heads/$TARGET
\`\`\`" ;;
            *) add "land-error-$TAG" "$TAG passed its build but did not land" "See the \`land\` job of the run." ;;
          esac ;;
        cancelled)
          # When GitHub had no runner, onslicer-retry-lost-runner.yml tries again. For the first
          # two days, and after a manual cancel, there is nothing to report. Counted from the
          # pull request, because every daily run starts its own count of tries.
          days=$(gh pr view "$PR" --repo "$GITHUB_REPOSITORY" --json createdAt \
            --jq '(now - (.createdAt | fromdateiso8601)) / 86400 | floor')
          if [ "$dropped" = 4 ] || { [ "$dropped" = 0 ] && [ "$days" -lt 2 ]; }; then
            pending=true unknown=runner
          else
            add "no-runner-$TAG" "$TAG waits for a macOS runner" "GitHub had no macOS arm64 runner that could build it. Its pull request is $days days old. Nothing is broken, and nothing is lost by waiting: it is tried again about every hour, and it lands and is released by itself when GitHub has a runner.

To try at once:

\`\`\`
gh workflow run onslicer-retry-lost-runner.yml --repo $GITHUB_REPOSITORY
\`\`\`"
          fi ;;
        *)
          set_status "$SHA" failure "Build or tests failed"
          add "red-$TAG" "$TAG does not build with the fork's changes" "Merged, but the build or the tests failed. Fix it on \`$TARGET\` or on \`$BRANCH\`; the next sync picks it up." ;;
      esac ;;
    *)
      unknown=prepare
      add prepare-error "The sync failed before it could merge" "See the \`prepare\` job of the run." ;;
  esac

  issue=$(gh issue list --repo "$GITHUB_REPOSITORY" --state open --label "$LABEL" --limit 100 \
    --json number,title --jq "[.[] | select(.title == \"$ISSUE_TITLE\")][0].number // empty")
  old=""
  if [ -n "$issue" ]; then
    old=$(gh issue view "$issue" --repo "$GITHUB_REPOSITORY" --json body --jq .body | tr -d '\r')
  fi
  old_kind=$(sed -n 's/^<!-- kind: \(.*\) -->.*/\1/p' <<< "$old")

  # What the last run that could check the merge said about it stays while this run cannot.
  # When the fork or upstream has moved since then, the problem says that nobody has looked
  # again. A version that the fork has by now is no problem any more. Every other problem is
  # asked anew above.
  if [ -n "$unknown" ] && [ -n "$old" ]; then
    kept=$(sed -n '/^```json$/,/^```$/p' <<< "$old" | sed '/^```/d')
    kept_tag=$(jq -r '.tag // empty' <<< "$kept" || true)
    kept_commit=$(jq -r '.target_commit // empty' <<< "$kept" || true)
    # A failed prepare job may not know the tag or the commit.
    earlier=false
    if [ -n "${TAG:-}" ] && [ "$kept_tag" != "$TAG" ]; then earlier=true; fi
    if [ -n "${TARGET_SHA:-}" ] && [ "$kept_commit" != "$TARGET_SHA" ]; then earlier=true; fi
    if [[ -n $kept_tag && $kept_tag > ${CURRENT:-} ]]; then
      for k in $old_kind; do
        case $k in
          # A build that waits for a runner is of a merge that was made, checked and pushed.
          conflict-v* | version-v* | markers-v* | token-v* | new-workflow-v* | push-v*)
            [ "$unknown" != runner ] || continue ;;
          # What was said about a built commit says nothing about another one.
          red-v* | land*-v*)
            [ "$unknown" != runner ] || [ "$(jq -r .merge_commit <<< "$kept")" = "$SHA" ] || continue ;;
          no-runner-v*) { [ "$unknown" = runner ] && [ "$earlier" = false ]; } || continue ;;
          *) continue ;;
        esac
        section=$(awk -v mark="<!-- problem: $k -->" '$0 == mark { on = 1 } on { print } on && $0 == "<!-- /problem -->" { exit }' <<< "$old")
        [ -n "$section" ] || continue
        if [ "$unknown" != runner ] && [ "$earlier" = true ] && [[ $section != *"$note"* ]]; then
          section=$(awk -v note="$note" '{ print } !put && /^### / { print ""; print note; put = 1 }' <<< "$section")
        fi
        kind="$kind $k"
        problems="$problems$section"$'\n\n'
        carried=1
      done
    fi
  fi

  if [ -z "$problems" ]; then
    output needs_person false
    # An issue from before the marks: what in it is still true cannot be told while the merge waits.
    if [ -n "$unknown" ] && [ -n "$issue" ] && [[ $old != *"<!-- problem: "* ]]; then
      echo "Leaving the tracking issue as it is."
    elif [ -n "$issue" ]; then
      local done="Resolved: \`$TARGET\` and the \`master\` mirror are in sync."
      [ "$pending" = false ] || done="Nothing needs a person right now. The merge of \`$TAG\` has not landed yet; a later run goes on with it."
      gh issue close "$issue" --repo "$GITHUB_REPOSITORY" --reason completed --comment "$done $RUN_URL"
    fi
    return
  fi

  kind=${kind# }
  output needs_person true
  output kind "$kind"
  if [ -n "${PR:-}" ] && [[ $kind =~ (conflict|red|land|version|markers) ]]; then
    gh pr edit "$PR" --repo "$GITHUB_REPOSITORY" --add-label "$LABEL"
  fi
  # Everything a fixer needs, in one place that only this workflow writes.
  failed=$("$here/lost-runner.sh" failed "$GITHUB_RUN_ID" "${GITHUB_RUN_ATTEMPT:-1}" | jq -sc .)
  facts=$(jq -n --arg kind "$kind" --arg target "$TARGET" --arg target_commit "${TARGET_SHA:-}" \
    --arg tag "${TAG:-}" --arg base_tag "${CURRENT:-}" --arg fix_branch "${BRANCH:-}" --arg merge_commit "${SHA:-}" \
    --arg pr "${PR:-}" --arg run "$RUN_URL" --argjson conflicting_files "${CONFLICTS:-[]}" --argjson failed_jobs "$failed" \
    '$ARGS.named')
  # A run that cannot check the merge has no branch, pull request or files: those of a kept
  # problem stay. A run that waits for a runner has its own.
  local pr=${PR:-}
  if [ -n "$carried" ] && [ "$unknown" != runner ]; then
    facts=$(jq --arg kind "$kind" --arg run "$RUN_URL" --argjson failed_jobs "$failed" \
      '.kind = $kind | .run = $run | if $failed_jobs != [] then .failed_jobs = $failed_jobs else . end' <<< "$kept")
    pr=$(jq -r '.pr // empty' <<< "$kept")
  fi
  body="$problems${pr:+Pull request: #$pr
}Last run: $RUN_URL

Playbook for a fix, for a person or a Claude session: \`onslicer/ci/FIX-SYNC.md\`

\`\`\`json
$facts
\`\`\`

This issue is kept up to date by the sync workflow and closes itself when the sync works again.

<!-- kind: $kind -->"
  if [ -z "$issue" ]; then
    # The assignment is what notifies the owner: forks are not watched by default.
    issue=$(gh issue create --repo "$GITHUB_REPOSITORY" --title "$ISSUE_TITLE" --label "$LABEL" \
      --assignee "$GITHUB_REPOSITORY_OWNER" --body "$body" | grep -oE '[0-9]+$')
  else
    gh issue edit "$issue" --repo "$GITHUB_REPOSITORY" --body "$body"
    # Comment (and so notify) only when the problem changed, not once a day.
    if [ "$old_kind" != "$kind" ]; then
      gh issue comment "$issue" --repo "$GITHUB_REPOSITORY" --body "The state changed: \`$kind\`. $RUN_URL"
    fi
  fi
  output issue "$issue"
  echo "::warning::The upstream sync needs a person: $kind (issue #$issue)"
}

case "${1:-}" in
  mirror | prepare | land | report) "cmd_$1" ;;
  *) echo "usage: $0 mirror|prepare|land|report" >&2; exit 2 ;;
esac
