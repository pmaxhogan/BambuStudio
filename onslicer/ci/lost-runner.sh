#!/usr/bin/env bash
# GitHub drops a job when it finds no runner for it within 15 to 20 minutes. Since late
# 2026 that is common for macOS arm64: https://github.com/actions/runner-images/issues/15291
#
#   lost-runner.sh state <run id> <attempt>   was this attempt dropped? Writes the state to
#                                             the job summary. Exit code: 0 = waiting for
#                                             the next try, 3 = gave up, 4 = not dropped.
#                                             Anything else: GitHub did not answer
#   lost-runner.sh quiet <run id> <attempt>   call it last, in the run itself: if only
#                                             dropped jobs are missing and another try
#                                             follows, start onslicer-retry-lost-runner.yml,
#                                             which waits, and end the run as cancelled. A
#                                             failed run would send an email, and that every
#                                             hour
#   lost-runner.sh failed <run id> <attempt>  the jobs that failed or ran into their time
#                                             limit, one line of JSON for each
#   lost-runner.sh retry                      run the dropped jobs again (from
#                                             onslicer-retry-lost-runner.yml)
#
# A retry repeats only the jobs that are missing; finished ones keep their results and zips.
# Real failures and manual cancels are left alone. Environment: GH_TOKEN, GITHUB_REPOSITORY.
set -euo pipefail

# One try per hour, so about 48 hours. GitHub allows 50 re-runs of a run.
MAX_ATTEMPTS=48
MAX_ATTEMPTS_OTHER=6 # other branches than onslicer, merge-staging and Dependabot's
WAIT_MINUTES=55
# What a newer run replaces: the one of the same branch, but tests by hand do not replace a
# full build (their titles are set in the workflows). The sync: per target, also in the title.
# shellcheck disable=SC2016
KEY='def key: if (.path | endswith("onslicer-sync-upstream.yml")) or
  (.display_title | test("^(Tests only, by hand|Quick look at )"))
  then [.head_branch, .display_title] else [.head_branch] end;'
repo=$GITHUB_REPOSITORY
# Pull requests are not repeated, except Dependabot's (the id of its account): nobody watches
# those, and onslicer-merge-updates.yml waits for them.
RUNS='[.workflow_runs[] | select(.event != "pull_request" or (.actor.id == 49699333 and
  (.head_branch | startswith("dependabot/")) and .head_repository.full_name == "'$repo'"))]'

# Names of the jobs that never got a runner.
lost_jobs() {
  local jobs id name notes
  jobs=$(gh api --paginate "repos/$repo/actions/runs/$1/attempts/$2/jobs?per_page=100" \
    --jq '.jobs[] | select(.conclusion == "cancelled" and (.steps | length) == 0) | "\(.id) \(.name)"') || return 1 # bash forgets set -e inside $(...)
  while read -r id name; do
    [ -n "$id" ] || continue
    notes=$(gh api "repos/$repo/check-runs/$id/annotations" --jq '.[].message') || return 1
    if [[ $notes == *"not acquired by Runner"* ]]; then echo "$name"; fi
  done <<< "$jobs"
}

# GitHub says "cancelled" also for a job that ran into its time limit (measured in December
# 2026). Only the note at the job tells the difference.
cmd_failed() {
  local jobs line id notes
  jobs=$(gh api --paginate "repos/$repo/actions/runs/$1/attempts/$2/jobs?per_page=100" \
    --jq '.jobs[] | select(.conclusion == "failure" or .conclusion == "timed_out" or
      (.conclusion == "cancelled" and (.steps | length) > 0)) | {id, name, conclusion, log: .html_url} | tojson') || return 1
  while read -r line; do
    [ -n "$line" ] || continue
    if [ "$(jq -r .conclusion <<< "$line")" = cancelled ]; then
      id=$(jq -r .id <<< "$line")
      notes=$(gh api "repos/$repo/check-runs/$id/annotations" --jq '.[].message') || return 1
      [[ $notes == *"exceeded the maximum execution time"* ]] || continue
      line=$(jq -c '.name += " (time limit)"' <<< "$line")
    fi
    jq -c '{name, log}' <<< "$line"
  done <<< "$jobs"
}

# Is run $3 of workflow $1 on branch $2 still the newest one of its kind?
is_newest() {
  [ "$(gh api "repos/$repo/actions/workflows/$1/runs?branch=$2&per_page=50" --jq "$KEY
    $RUNS | (map(select(.id == $3))[0] | key) as \$mine |
    map(select(key == \$mine)) | max_by(.id).id")" = "$3" ]
}

# Jobs that only look after the others. Without them, a failed request in one of them would
# end the tries for a build that only waits for a Mac.
BOOKKEEPING='^(Waiting for a runner\\?|Tracking issue|Mirror master)'
real_failures() { cmd_failed "$1" "$2" | jq -r --arg skip "$BOOKKEEPING" 'select(.name | test($skip) | not) | .name'; }

cap_for() { if [[ $1 == onslicer || $1 == merge-staging || $1 == dependabot/* ]]; then echo "$MAX_ATTEMPTS"; else echo "$MAX_ATTEMPTS_OTHER"; fi; }

cmd_state() {
  local run=$1 attempt=$2 lost facts branch sha head since cap
  lost=$(lost_jobs "$run" "$attempt") || exit 1
  if [ -z "$lost" ]; then
    echo "No job was dropped for lack of a runner."
    exit 4
  fi
  facts=$(gh api "repos/$repo/actions/runs/$run" --jq '"\(.created_at) \(.head_branch) \(.head_sha)"')
  read -r since branch sha <<< "$facts"
  since=$(TZ=America/Chicago date -d "$since" '+%b %-d, %-I:%M %p CT')
  cap=$(cap_for "$branch")
  {
    if [ "$attempt" -lt "$cap" ]; then
      echo "### Waiting for a macOS runner since $since"
      echo
      echo -n "GitHub had no runner for try $attempt of $cap."
      head=$sha
      # cmd_retry asks the same: off onslicer only the branch's present commit gets another try.
      # gh prints the text of an error to stdout too: only the exit code tells.
      [ "$branch" = onslicer ] || head=$(gh api "repos/$repo/branches/$branch" --jq .commit.sha 2> /dev/null) || head=
      if [ -z "$head" ]; then
        echo " GitHub did not say where the branch \`$branch\` is, so it is not known whether another try starts."
      elif [ "$head" != "$sha" ]; then
        echo " The branch \`$branch\` has moved on, so no further try starts for this commit."
      elif [ "$branch" = onslicer ]; then
        echo " The next try starts by itself within about an hour."
      else
        echo " The next try starts by itself within about an hour, if the branch is still at this commit then."
      fi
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
  failed=$(real_failures "$run" "$attempt")
  if [ -n "$failed" ]; then
    echo "These jobs failed: $failed"
    # GitHub calls the whole run "cancelled" when nothing else failed (measured), and nobody
    # would hear of it. So this job fails too.
    if [[ $failed == *"(time limit)"* ]]; then
      echo "::error::A job ran into its time limit: $failed"
      exit 1
    fi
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
  local workflow runs id attempt branch conclusion sha lost head
  for workflow in onslicer-ci.yml onslicer-branch-checks.yml onslicer-sync-upstream.yml; do
    # Only the newest run of each kind. An older one was replaced by it.
    runs=$(gh api "repos/$repo/actions/workflows/$workflow/runs?per_page=100" --jq "$KEY $RUNS"' | group_by(key) |
      map(max_by(.id)) | .[] | select(.status == "completed" and .conclusion != "success") |
      "\(.id) \(.run_attempt) \(.head_branch) \(.conclusion) \(.head_sha)"')
    while read -r id attempt branch conclusion sha; do
      [ -n "$id" ] || continue
      # Macs are scarce: none for the old state of a work branch.
      if [ "$branch" != onslicer ]; then
        head=$(gh api "repos/$repo/branches/$branch" --jq .commit.sha 2> /dev/null) || head=
        if [ -z "$head" ]; then
          echo "$workflow $id ($branch): GitHub did not say where the branch is. Left for the next time"
          continue
        elif [ "$head" != "$sha" ]; then
          echo "$workflow $id ($branch): the branch has moved on"
          continue
        fi
      fi
      if [ "$attempt" -ge "$(cap_for "$branch")" ]; then
        echo "$workflow $id ($branch): $conclusion, no tries left after $attempt"
        continue
      fi
      if ! lost=$(lost_jobs "$id" "$attempt"); then
        echo "$workflow $id ($branch): GitHub did not answer. Left for the next time"
        continue
      fi
      if [ -z "$lost" ]; then
        echo "$workflow $id ($branch): $conclusion, but no job was dropped"
      elif [ -n "$(real_failures "$id" "$attempt")" ]; then
        echo "$workflow $id ($branch): a job was dropped, but another one failed. Not repeated"
      elif [ "$workflow" != onslicer-sync-upstream.yml ] && ! is_newest "$workflow" "$branch" "$id"; then
        # Asked again just before: the old run would cancel the new one.
        echo "$workflow $id ($branch): a newer run has started"
      else
        echo "$workflow $id ($branch): starting try $((attempt + 1)) for: $lost"
        gh run rerun "$id" --repo "$repo" --failed
      fi
    done <<< "$runs"
  done | tee -a "$GITHUB_STEP_SUMMARY"
}

case "${1:-}" in
  state | quiet | failed | retry) "cmd_$1" "${@:2}" ;;
  *) echo "usage: $0 state|quiet|failed <run id> <attempt> | retry" >&2; exit 2 ;;
esac
