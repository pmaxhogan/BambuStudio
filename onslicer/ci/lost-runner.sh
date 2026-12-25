#!/usr/bin/env bash
# GitHub drops a job when it finds no runner for it within 15 to 20 minutes. Since late
# 2026 that is common for macOS arm64: https://github.com/actions/runner-images/issues/15291
#
#   lost-runner.sh state <run id> <attempt>   was this attempt dropped? Writes the state to
#                                             the job summary. Exit code: 0 = waiting for
#                                             the next try, 3 = gave up, 1 = not dropped
#   lost-runner.sh quiet <run id> <attempt>   call it last, in the run itself: if only
#                                             dropped jobs are missing and another try
#                                             follows, start onslicer-retry-lost-runner.yml,
#                                             which waits, and end the run as cancelled. A
#                                             failed run would send an email, and that every
#                                             hour
#   lost-runner.sh retry                      run the dropped jobs again (from
#                                             onslicer-retry-lost-runner.yml)
#
# A retry repeats only the jobs that are missing; finished ones keep their results and zips.
# Real failures and manual cancels are left alone. Environment: GH_TOKEN, GITHUB_REPOSITORY.
set -euo pipefail

# One try per hour, so about 48 hours. GitHub allows 50 re-runs of a run.
MAX_ATTEMPTS=48
MAX_ATTEMPTS_OTHER=6 # other branches than onslicer
WAIT_MINUTES=55
repo=$GITHUB_REPOSITORY

# Names of the jobs that never got a runner.
lost_jobs() {
  local jobs id name notes
  jobs=$(gh api --paginate "repos/$repo/actions/runs/$1/attempts/$2/jobs?per_page=100" \
    --jq '.jobs[] | select(.conclusion == "cancelled" and (.steps | length) == 0) | "\(.id) \(.name)"')
  while read -r id name; do
    [ -n "$id" ] || continue
    notes=$(gh api "repos/$repo/check-runs/$id/annotations" --jq '.[].message')
    if [[ $notes == *"not acquired by Runner"* ]]; then echo "$name"; fi
  done <<< "$jobs"
}

cap_for() { if [ "$1" = onslicer ]; then echo "$MAX_ATTEMPTS"; else echo "$MAX_ATTEMPTS_OTHER"; fi; }

cmd_state() {
  local run=$1 attempt=$2 lost facts branch since cap
  lost=$(lost_jobs "$run" "$attempt")
  if [ -z "$lost" ]; then
    echo "No job was dropped for lack of a runner."
    exit 1
  fi
  facts=$(gh api "repos/$repo/actions/runs/$run" --jq '"\(.created_at) \(.head_branch)"')
  read -r since branch <<< "$facts"
  since=$(TZ=America/Chicago date -d "$since" '+%b %-d, %-I:%M %p CT')
  cap=$(cap_for "$branch")
  {
    if [ "$attempt" -lt "$cap" ]; then
      echo "### Waiting for a macOS runner since $since"
      echo
      echo "GitHub had no runner for try $attempt of $cap. The next try starts by itself within about an hour."
    else
      echo "### No macOS runner since $since"
      echo
      echo "GitHub had none in $cap tries. Start it once more with \`gh run rerun $run --failed\`, or push a new commit."
    fi
    echo "Nothing is published before both the Mac and the Windows build are there."
  } | tee -a "$GITHUB_STEP_SUMMARY"
  if [ "$attempt" -lt "$cap" ]; then exit 0; else exit 3; fi
}

cmd_quiet() {
  local run=$1 attempt=$2 failed
  failed=$(gh api --paginate "repos/$repo/actions/runs/$run/attempts/$attempt/jobs?per_page=100" \
    --jq '.jobs[] | select(.conclusion == "failure" or .conclusion == "timed_out") | .name')
  if [ -n "$failed" ]; then
    echo "The run stays red, because these jobs failed: $failed"
    return
  fi
  if (cmd_state "$run" "$attempt"); then
    # GITHUB_TOKEN may start a workflow this way, but not through other events. If it fails,
    # the clock of that workflow is left.
    gh workflow run onslicer-retry-lost-runner.yml --repo "$repo" -f "wait=$WAIT_MINUTES" ||
      echo "::warning::The next try could not be planned. The hourly one is left."
    gh run cancel "$run" --repo "$repo"
    sleep 240 # this job is part of the run and ends with it
  fi
}

cmd_retry() {
  local workflow runs id attempt branch conclusion sha lost
  for workflow in onslicer-ci.yml onslicer-branch-checks.yml onslicer-sync-upstream.yml; do
    # Only the newest run per branch (the sync: per target, which is in its title). An
    # older one was replaced by it.
    runs=$(gh api "repos/$repo/actions/workflows/$workflow/runs?per_page=100" --jq '
      [.workflow_runs[] | select(.event != "pull_request")] |
      group_by(if .path | endswith("onslicer-sync-upstream.yml") then .display_title else .head_branch end) |
      map(max_by(.id)) | .[] | select(.status == "completed" and .conclusion != "success") |
      "\(.id) \(.run_attempt) \(.head_branch) \(.conclusion) \(.head_sha)"')
    while read -r id attempt branch conclusion sha; do
      [ -n "$id" ] || continue
      # Macs are scarce: none for the old state of a work branch.
      if [ "$branch" != onslicer ] &&
        [ "$(gh api "repos/$repo/branches/$branch" --jq .commit.sha 2> /dev/null || true)" != "$sha" ]; then
        echo "$workflow $id ($branch): the branch has moved on or is gone"
        continue
      fi
      if [ "$attempt" -ge "$(cap_for "$branch")" ]; then
        echo "$workflow $id ($branch): $conclusion, no tries left after $attempt"
        continue
      fi
      lost=$(lost_jobs "$id" "$attempt")
      if [ -z "$lost" ]; then
        echo "$workflow $id ($branch): $conclusion, but no job was dropped"
      else
        echo "$workflow $id ($branch): starting try $((attempt + 1)) for: $lost"
        gh run rerun "$id" --repo "$repo" --failed
      fi
    done <<< "$runs"
  done | tee -a "$GITHUB_STEP_SUMMARY"
}

case "${1:-}" in
  state | quiet | retry) "cmd_$1" "${@:2}" ;;
  *) echo "usage: $0 state <run id> <attempt> | quiet <run id> <attempt> | retry" >&2; exit 2 ;;
esac
