#!/usr/bin/env bash
# Local builder: the macOS arm64 half of a release, for when GitHub has no arm64 runner.
#
#   onslicer/ci/local-mac-build.sh                one pass: build what is waiting, or do nothing
#   onslicer/ci/local-mac-build.sh --dry-run      only say what a pass would do
#   onslicer/ci/local-mac-build.sh --force        also build a commit that failed here before
#   onslicer/ci/local-mac-build.sh install        run a pass every 30 minutes (launchd)
#   onslicer/ci/local-mac-build.sh uninstall      stop that and remove the launchd file
#
# A pass looks at the newest commit of onslicer with a green Windows job on GitHub, then at
# the newest open sync merge. It builds one if GitHub has no arm64 result for it. Same steps and checks as CI (build-mac.sh). Then:
# - onslicer: publishes the release with the Windows zip from CI (release.sh). Never a
#   half release, and never a commit that is not on origin/onslicer.
# - sync merge: starts the sync again, which now finds all results and lands the merge.
# When GitHub's runners work, there is nothing left to do here.
#
# Everything it writes is in ~/code/onslicer-builder (own work tree and deps, about
# 15 GB) and ~/Library/Logs/onslicer-builder. DRAFT=true publishes only a draft.
# Needs: Xcode, gh (signed in), brew install ninja automake texinfo nasm yasm jq.
set -euo pipefail

REPO=pmaxhogan/BambuStudio
STATUS=onslicer/macos-arm64-local
HOME_DIR="$HOME/code/onslicer-builder"
SRC="$HOME_DIR/src"
LOGS="$HOME/Library/Logs/onslicer-builder"
LABEL=dev.maxhogan.onslicer-builder
PLIST="$HOME/Library/LaunchAgents/$LABEL.plist"
MIN_BATTERY=60 # percent; only matters on battery power
MIN_FREE_GB=25
MAX_FAILURES=2 # tries per commit before it counts as red

say() { echo "$(date '+%Y-%m-%d %H:%M:%S') $*" | tee -a "$LOGS/builder.log"; }

power_ok() {
  local batt percent
  batt=$(pmset -g batt)
  [[ $batt == *"Battery Power"* ]] || return 0
  percent=$(grep -oE '[0-9]+%' <<< "$batt" | head -n 1 | tr -d %)
  [ "${percent:-0}" -ge "$MIN_BATTERY" ]
}

set_status() {
  gh api --silent "repos/$REPO/statuses/$1" -f state="$2" -f context="$STATUS" -f description="$3"
}

version_of() { git -C "$SRC" show "$1:version.inc" | sed -n 's/^set(SLIC3R_VERSION "\(.*\)").*/\1/p'; }
build_number() { (cd "$SRC" && "$SCRIPTS/build-number.sh" "$1"); }

# Decide for one commit: prints "build <run id>", "publish <run id>" or "skip <why>".
decide() {
  local sha=$1 kind=$2 tag=$3 all files windows github here_result run busy
  all=$(gh api "repos/$REPO/commits/$sha/status?per_page=100") || { echo "skip GitHub does not answer"; return; }
  # State and link of one status.
  get() { jq -r --arg c "$1" '[.statuses[] | select(.context == $c)][0] | "\(.state) \(.target_url)"' <<< "$all"; }
  files=$(get onslicer/files)
  windows=$(get onslicer/windows-x64)
  github=$(get onslicer/macos-arm64)
  here_result=$(get "$STATUS")
  run=${windows##*/}

  if [ "$kind" = onslicer ] &&
      [ "$(gh release view "$tag" --repo "$REPO" --json isDraft --jq .isDraft 2> /dev/null)" = false ]; then
    echo "skip already released"
  elif [[ $files != success* || $windows != success* ]]; then
    echo "skip waiting for GitHub's Windows job and file checks"
  elif [[ $here_result == success* && $kind == sync ]]; then
    echo "skip built here, waiting for the sync to land it"
  elif [[ $here_result == success* ]] && ls "$HOME_DIR/out/$sha/"*-macos-arm64.zip > /dev/null 2>&1; then
    echo "publish $run"
  elif [[ $github == success* ]]; then
    echo "skip GitHub built arm64"
  elif [[ $here_result == failure* && $FORCE != true ]]; then
    echo "skip failed here before (--force tries again)"
  else
    busy=$(gh api "repos/$REPO/actions/runs/$run/jobs?per_page=100" \
      --jq '[.jobs[] | select((.name | contains("macOS arm64")) and .status == "in_progress")] | length') || busy=unknown
    if [ "$busy" = 0 ]; then echo "build $run"; else echo "skip GitHub is building arm64 right now ($busy)"; fi
  fi
}

# All steps for one commit. Runs as a process of its own (see handle), so that every
# error stops it.
build() {
  local sha=$1 zip=$2 out cmake key
  cd "$SRC"
  # This work tree belongs to the builder alone. Still, never throw away someone's edit.
  if [ -n "$(git status --porcelain --untracked-files=no)" ]; then
    echo "$SRC has local changes. Not touching it."
    exit 1
  fi
  git checkout --quiet --detach "$sha"
  git clean -xfdq -e deps/build -e deps/DL_CACHE -e onslicer/app/src-tauri/target

  out=$(onslicer/ci/install-cmake.sh "$HOME_DIR/cmake")
  cmake=$(sed -n 1p <<< "$out")
  PATH="$(sed -n 2p <<< "$out"):$PATH"
  # The app must not pick up Homebrew's libraries.
  echo 'set(CMAKE_IGNORE_PREFIX_PATH "/opt/homebrew;/opt/local")' > "$HOME_DIR/toolchain.cmake"
  BUILD_NUMBER=$(build_number "$sha")
  export BUILD_NUMBER ARCH=arm64 CMAKE_TOOLCHAIN_FILE="$HOME_DIR/toolchain.cmake"

  # deps/wxWidgets clones a branch, so its newest commit belongs to the key too.
  key="$(git rev-parse HEAD:deps) cmake $cmake $(xcodebuild -version | tr '\n' ' ')"
  key="$key wx $(git ls-remote https://github.com/bambulab/wxWidgets refs/heads/master | cut -f1)"
  if [ "$(cat deps/build/.onslicer-key 2> /dev/null || true)" != "$key" ]; then
    rm -rf deps/build
    onslicer/ci/build-mac.sh deps
    echo "$key" > deps/build/.onslicer-key
  fi
  onslicer/ci/build-mac.sh tests
  onslicer/ci/build-engine.sh macos arm64
  onslicer/ci/build-mac.sh app
  mkdir -p "$(dirname "$zip")"
  onslicer/ci/build-mac.sh package "$zip"
}

# The Windows zip that CI built from the same commit, checked against GitHub's digest.
fetch_windows() {
  local run=$1 name=$2 dir=$3 found id digest
  found=$(gh api "repos/$REPO/actions/runs/$run/artifacts?per_page=100" \
    --jq "[.artifacts[] | select(.name == \"$name\" and (.expired | not))][0] | \"\\(.id) \\(.digest)\"") || return 1
  read -r id digest <<< "$found"
  if [ "$id" = null ]; then
    say "run $run has no artifact $name"
    return 1
  fi
  gh api "repos/$REPO/actions/artifacts/$id/zip" > "$dir/$name" || return 1
  if [ "sha256:$(shasum -a 256 "$dir/$name" | cut -d' ' -f1)" != "$digest" ]; then
    say "$name does not match GitHub's digest"
    rm "$dir/$name"
    return 1
  fi
}

# Called with ||, where bash ignores errexit: every step here checks its own result.
handle() {
  local sha=$1 kind=$2 short=${1:0:9} version number base todo run dir zip log failures
  version=$(version_of "$sha") && number=$(build_number "$sha") || return 1
  base="onslicer-$version-b$number"
  todo=$(decide "$sha" "$kind" "onslicer-v$version-b$number")
  say "$kind $short (b$number): $todo"
  if [ "$DRY_RUN" = true ] || [[ $todo == skip* ]]; then return 0; fi
  SPENT=true
  run=${todo#* }
  dir="$HOME_DIR/out/$sha"
  zip="$dir/$base-macos-arm64.zip"
  log="$LOGS/$short.log"

  if [[ $todo == build* ]]; then
    say "building, log: $log"
    if ! bash "$SCRIPTS/local-mac-build.sh" --build "$sha" "$zip" > "$log" 2>&1; then
      mkdir -p "$HOME_DIR/failures"
      failures=$(($(cat "$HOME_DIR/failures/$sha" 2> /dev/null || echo 0) + 1))
      echo "$failures" > "$HOME_DIR/failures/$sha"
      say "FAILED (try $failures of $MAX_FAILURES), see $log"
      if [ "$failures" -ge "$MAX_FAILURES" ]; then
        set_status "$sha" failure "Local builder (owner's Mac): failed, log $short.log"
        # The sync then reports it as a red build.
        if [ "$kind" = sync ]; then gh workflow run onslicer-sync-upstream.yml --repo "$REPO"; fi
      fi
      return 1
    fi
    say "built $(basename "$zip")"
    set_status "$sha" success "Local builder (owner's Mac): tests passed, app built" || return 1
  fi

  if [ "$kind" = sync ]; then
    gh workflow run onslicer-sync-upstream.yml --repo "$REPO" || return 1
    say "started the sync to land $short; a later pass publishes it"
    return 0
  fi

  git -C "$SRC" fetch --quiet origin +refs/heads/onslicer:refs/remotes/origin/onslicer || return 1
  if ! git -C "$SRC" merge-base --is-ancestor "$sha" refs/remotes/origin/onslicer; then
    say "$short is not on origin/onslicer. Not publishing it."
    return 1
  fi
  fetch_windows "$run" "$base-windows-x64.zip" "$dir" || return 1
  if (cd "$SRC" && GITHUB_REPOSITORY=$REPO SHA=$sha VERSION=$version BUILD=$number \
      "$SCRIPTS/release.sh" "$dir") >> "$log" 2>&1; then
    say "$(tail -n 1 "$log")"
  else
    say "publishing FAILED, see the end of $log"
    return 1
  fi
}

# The newest commit of onslicer that GitHub built for Windows. Commits that only change
# documents get no build, so the newest commit of all is not always the one.
newest_windows() {
  local sha contexts
  while read -r sha; do
    contexts=$(gh api "repos/$REPO/commits/$sha/status?per_page=100" \
      --jq '.statuses[] | select(.state == "success") | .context') || return 1
    if grep -qxF onslicer/windows-x64 <<< "$contexts"; then
      echo "$sha"
      return 0
    fi
  done < <(git -C "$SRC" rev-list --first-parent --max-count=20 "$1")
}

one_pass() {
  local head ready sync tmp rc=0
  if ! power_ok; then
    say "on battery below $MIN_BATTERY%, not now"
    return 0
  fi
  if [ "$(df -g "$HOME" | awk 'NR == 2 { print $4 }')" -lt "$MIN_FREE_GB" ]; then
    say "less than $MIN_FREE_GB GB free, not now"
    return 0
  fi
  if [ ! -e "$SRC/.git" ]; then
    git -C "$here" fetch --quiet origin
    git -C "$here" worktree add --quiet --detach "$SRC" origin/onslicer
  fi
  git -C "$SRC" fetch --quiet --prune origin '+refs/heads/onslicer:refs/remotes/origin/onslicer' \
    '+refs/heads/onslicer-sync/*:refs/remotes/origin/onslicer-sync/*'
  git -C "$SRC" fetch --quiet --no-tags https://github.com/bambulab/BambuStudio.git '+refs/tags/v*:refs/tags/v*'
  head=$(git -C "$SRC" rev-parse refs/remotes/origin/onslicer)

  # A build checks out another commit, so work with a copy of the scripts.
  tmp=$(mktemp -d)
  git -C "$SRC" archive "$head" onslicer/ci | tar -x -C "$tmp"
  export SCRIPTS="$tmp/onslicer/ci"

  ready=$(newest_windows "$head")
  if [ -n "$ready" ]; then handle "$ready" onslicer || rc=1; else say "onslicer: no green Windows job yet"; fi
  sync=$(git -C "$SRC" for-each-ref --sort=-refname --count=1 --format='%(objectname)' refs/remotes/origin/onslicer-sync/)
  if [ "$SPENT" = false ] && [ -n "$sync" ] && ! git -C "$SRC" merge-base --is-ancestor "$sync" "$head"; then
    handle "$sync" sync || rc=1
  fi
  rm -rf "$tmp"

  # Leave the newest scripts in place for the timer, and drop old results.
  if [ "$DRY_RUN" = false ]; then
    git -C "$SRC" checkout --quiet --detach "$head"
    mkdir -p "$HOME_DIR/out"
    find "$HOME_DIR/out" -mindepth 1 -maxdepth 1 -type d -mtime +14 -exec rm -rf {} +
    find "$LOGS" -name '*.log' ! -name builder.log -mtime +30 -delete
  fi
  return "$rc"
}

install_timer() {
  if [ ! -e "$SRC/onslicer/ci/local-mac-build.sh" ]; then
    echo "Run one pass by hand first."
    exit 1
  fi
  sed "s|@HOME@|$HOME|g" "$SRC/onslicer/ci/local-mac-build.plist" > "$PLIST"
  plutil -lint "$PLIST"
  launchctl bootstrap "gui/$(id -u)" "$PLIST"
  echo "Installed. A pass runs every 30 minutes; log: $LOGS/builder.log"
}

uninstall_timer() {
  launchctl bootout "gui/$(id -u)/$LABEL" 2> /dev/null || true
  rm -f "$PLIST"
  echo "The timer is off. $HOME_DIR and $LOGS are still there."
}

# In a function, so that bash has read all of it before a checkout replaces this file.
main() {
  local rc=0
  DRY_RUN=false FORCE=false SPENT=false
  here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
  # launchd starts with a bare PATH.
  PATH="/opt/homebrew/bin:/opt/homebrew/opt/rustup/bin:$HOME/.local/share/fnm/aliases/default/bin:/usr/bin:/bin:/usr/sbin:/sbin"
  mkdir -p "$HOME_DIR" "$LOGS"
  case "${1:-}" in
    install) install_timer; exit ;;
    uninstall) uninstall_timer; exit ;;
    --build) build "$2" "$3"; exit ;; # internal
    --dry-run) DRY_RUN=true ;;
    --force) FORCE=true ;;
    "") ;;
    *) sed -n '2,8s/^# \{0,1\}//p' "${BASH_SOURCE[0]}"; exit 2 ;;
  esac
  if [ -z "${ONSLICER_BUILDER_LOCKED:-}" ]; then
    # The lock goes away with the process, whatever happens. caffeinate: no idle sleep.
    ONSLICER_BUILDER_LOCKED=1 lockf -s -k -t 0 "$HOME_DIR/lock" \
      caffeinate -i nice -n 10 bash "${BASH_SOURCE[0]}" "$@" || rc=$?
    if [ "$rc" = 75 ]; then
      say "another pass is running"
      rc=0
    fi
    exit "$rc"
  fi
  one_pass
  exit
}

main "$@"
