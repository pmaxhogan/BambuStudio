# onslicer: a personal Bambu Studio fork

This is a personal fork of [bambulab/BambuStudio](https://github.com/bambulab/BambuStudio)
(AGPL-3.0, see `LICENSE`). It is not affiliated with or supported by Bambu Lab. Do not
report problems with it upstream.

## Branches

| Branch | What it is |
|---|---|
| `onslicer` (default) | The newest merged upstream release tag, stable or pre-release, plus the fork's commits. |
| `master` | A pure mirror of upstream `master`, fast-forwarded daily. Never commit to it. |
| `onslicer-sync/<tag>` | Created by the sync workflow: the merge of one upstream tag, waiting for its build. |

Upstream cuts release tags on branches that are not all merged back to `master`
(v02.09.02.65 is not an ancestor of `master`). So `onslicer` follows tags, not `master`.

## Rules for fork code

1. **New files plus tiny hook points.** Put fork code in new files under fork-owned paths
   and touch upstream files only with the smallest possible hook, ideally one line. Every
   changed upstream line is a possible conflict at the next sync.
2. Fork-owned paths: `FORK.md`, `onslicer/`, `.github/workflows/onslicer-*`,
   `.github/actions/onslicer-*`, and new directories named `onslicer` below `src/` or
   `tests/`. They are ASCII with LF line endings; CI checks the first four.
3. **Never edit `version.inc`.** `SLIC3R_VERSION` stays byte-identical to upstream: the
   closed network plugin requires the first 8 characters to match, and the version line
   would conflict at every sync. The sync refuses a merge that changes it.
4. Never edit upstream's workflow files. They are disabled in this repository with
   `gh workflow disable`; the sync does the same for any that upstream adds.
5. Do not add a root `.gitattributes`. It would renormalize upstream's files and make
   every sync conflict.
6. Never commit or publish Bambu's proprietary network plugin. The app downloads it at
   run time; CI fails if a package contains it.

## CI

`onslicer-ci.yml` runs on every push to `onslicer`, on pull requests to it, and by hand.
For macOS arm64 and Windows x64 it calls `onslicer-build.yml`, one job per OS:

1. **Deps**: built once, then cached. The key holds the runner image, the CMake version,
   the wxWidgets commit and the hash of `deps/`.
2. **Tests**: builds and runs `libslic3r_cut_mesh_tests`. The full `libslic3r_tests` does
   not compile upstream either.
3. **App**: the full app as an artifact, kept for 30 days. macOS: a zipped `.app` with an
   ad hoc signature (after download: `xattr -dr com.apple.quarantine BambuStudio.app`).
   Windows: a portable zip. No installers.

Skip the slow app build with `gh workflow run onslicer-ci.yml -f app=false`.

GitHub often has no macOS arm64 runner free and then drops the job after about 15 minutes.
`onslicer-retry-lost-runner.yml` re-runs such jobs, up to 6 attempts per run.

`onslicer-macos-intel.yml` runs the deps and the tests natively on an Intel macOS runner,
which is always available. It is a stand-in while arm64 runners are scarce: it says nothing
about arm64, publishes no app, and the sync does not look at it.

CMake is pinned in `.github/actions/onslicer-toolchain`; the reasons are in that file.

## Upstream sync

`onslicer-sync-upstream.yml` runs daily and by hand
(`gh workflow run onslicer-sync-upstream.yml`):

1. Fast-forwards `master`.
2. If upstream has a newer release, stable or pre-release, merges its tag into
   `onslicer` on the branch `onslicer-sync/<tag>` and opens a PR, or reuses the open one.
3. Runs the whole CI on that exact merge commit.
4. Green: fast-forwards `onslicer` to the tested commit, which marks the PR as merged.
   Green means every CI job succeeded: Windows x64 and native macOS arm64. If GitHub had
   no macOS runner, nothing is merged. The retry workflow makes up to 6 attempts, then the
   tracking issue is opened and the next daily run starts over.
5. Conflict, red build or any other problem: the PR stays open with the label
   `needs-manual-merge`, and one issue, "Upstream sync needs attention", says what to do.
   The issue is updated in place and closes itself when the sync works again.

The highest version number wins. So after a pre-release is merged, a stable hotfix of an
older version is skipped, and `onslicer` stays on the pre-release line until upstream
releases something newer.

The merge uses the previously merged tag as merge base (`onslicer/ci/merge-tag.sh`).
A plain `git merge <tag>` conflicts between upstream's own release branches, even
without any fork change.

### Resolving a conflict by hand

```
git fetch upstream --tags && git fetch origin
git switch -C sync origin/onslicer
onslicer/ci/merge-tag.sh v02.09.03.50     # the tag from the issue
# fix the conflict markers, then:
git add -A && git commit
git push origin HEAD:refs/heads/onslicer-sync/v02.09.03.50
gh workflow run onslicer-sync-upstream.yml
```

The sync then builds the pushed merge and lands it.

### Optional: SYNC_TOKEN

GitHub does not let the built-in `GITHUB_TOKEN` push commits that change
`.github/workflows`. When an upstream release does that, the sync stops at the issue,
which lists the commands to run. A repository secret `SYNC_TOKEN` removes that step: a
fine-grained personal access token for this repository only, with read and write access
to Contents and Workflows.

### Testing the sync

The inputs `target`, `tag` and `checks` run it against a throwaway branch:

```
git push origin v02.09.02.62^{commit}:refs/heads/sync-test
gh workflow run onslicer-sync-upstream.yml -f target=sync-test -f tag=v02.09.02.65 -f checks=pretend-pass
```

## Building locally

macOS arm64 (Xcode, CMake 3.31, `brew install ninja automake texinfo nasm yasm`):

```
./BuildMac.sh -d -x -a arm64 -t 11.0     # deps, once
./BuildMac.sh -s -x -a arm64 -t 11.0     # app: build/arm64/BambuStudio/BambuStudio.app
```

Pass `-t 11.0` both times: Xcode 27 rejects older deployment targets.

Windows x64 (Visual Studio 2026, CMake 4.2 to 4.4, Strawberry Perl, pkgconfiglite): run
the commands of the Windows steps in `.github/workflows/onslicer-build.yml`.

Remotes: `origin` is this fork, `upstream` is bambulab/BambuStudio, both over HTTPS.
