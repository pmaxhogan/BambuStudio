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
   changed upstream line is a possible conflict at the next sync. List each one in
   `onslicer/HOOKS.md`; CI fails when an upstream file changed without a row there.
2. Fork-owned paths: `FORK.md`, `CLAUDE.md`, `onslicer/`, `.github/workflows/onslicer-*`,
   `.github/actions/onslicer-*`, and new directories named `onslicer` below `src/` or
   `tests/`. They are ASCII with LF line endings; CI checks all but the last.
   A binary file without a NUL byte in its first 8000 bytes counts as text there: give it the attribute `binary` in a
   `.gitattributes` of its folder.
3. **Never edit `version.inc`.** `SLIC3R_VERSION` stays byte-identical to upstream:
   components that upstream ships for one version expect that version, and the line would
   conflict at every sync. The sync refuses a merge that changes it.
4. Never edit upstream's workflow files. They are disabled in this repository with
   `gh workflow disable`; the sync does the same for any that upstream adds.
5. Do not add a root `.gitattributes`. It would renormalize upstream's files and make
   every sync conflict.
6. Never commit or publish Bambu's proprietary network plugin. The app downloads it at
   run time; CI fails if a package contains it.

## CI

| Workflow | When | What |
|---|---|---|
| `onslicer-ci.yml` | push to `onslicer`, pull requests to it, by hand | The full checks. A green build of `onslicer` becomes a release. |
| `onslicer-branch-checks.yml` | push to a work branch (listed in the file) | Tests only, on Windows x64 and Intel macOS. |
| `onslicer-sync-upstream.yml` | daily, by hand | See "Upstream sync". |
| `onslicer-macos-intel.yml` | push to `onslicer` that changes the engine code | Fills the Intel deps cache that the branch checks use. |
| `onslicer-retry-lost-runner.yml` | after a run | See below. |
| `onslicer-merge-updates.yml` | after the full checks, daily | Merges updates of the actions, see "Updates of the actions". |
| `onslicer-review-upstream.yml` | by hand | Publishes a release that waited, see "New upstream code". |

GitHub takes a workflow from the pushed branch, so a work branch gets its checks only after it merged `onslicer`.
A full app from a work branch: `gh workflow run onslicer-ci.yml --ref <branch>`.

The full checks (`onslicer-checks.yml`) are "Fork files and hooks" (ASCII, LF, `onslicer/HOOKS.md`) and one job
per OS, macOS arm64 and Windows x64 (`onslicer-build.yml`):

1. **Deps**: built once, then cached. The key holds the runner image, the CMake version and the hash of `deps/`.
   `onslicer/ci/check-deps.py` makes sure that every library comes from one fixed version.
2. **Tests**: builds and runs `libslic3r_cut_mesh_tests` and everything in `tests/onslicer` that is registered with
   `add_test`. The full `libslic3r_tests` does not compile upstream either.
3. **App**: the full app as an artifact, kept for 30 days. macOS: a zipped `.app` with an
   ad hoc signature (after a browser download: `xattr -dr com.apple.quarantine <app>`).
   Windows: a portable zip. No installers.

These parts switch on when their files exist: `onslicer/app/ci/build-helper.sh` (the Onshape engine; programs go to
`Contents/Helpers` or next to the exe), `onslicer/app/ci/test.sh`, `src/onslicer` (`onslicer-cli`, same place),
`onslicer/package-macos.sh` (renames and signs the bundle).

GitHub often has no macOS arm64 runner free and then drops the job after about 15 minutes.
The run then starts `onslicer-retry-lost-runner.yml`, which waits about an hour and starts such jobs again, up to 48
times on `onslicer`, on `merge-staging` and for Dependabot's pull requests (6 on other branches). Outside of
`onslicer` it does so only for the newest commit of the branch. It repeats nothing when another job really failed. To
try at once, start that workflow by hand. A build that runs into its time limit makes the run red; GitHub alone would
only call it cancelled. It also has an hourly schedule, but GitHub can run schedules of a fork many hours late.
Finished jobs keep their results. The summary of the run says since when it is waiting. A green Intel job says nothing
about arm64; the sync and the releases need the arm64 one.

Off `onslicer`, a newer commit does not cancel a full build or a tests-only run started by hand, but the next push still
cancels a retried run of a push. Once the branch has moved, no further try starts for the older commit.

CMake is pinned in `.github/actions/onslicer-toolchain`; the reasons are in that file.

### Updates of the actions

Dependabot looks every Monday for new versions of the pinned actions, and leaves each one alone for its first 14 days. The
full checks run in its pull request. `onslicer-merge-updates.yml` then pushes exactly the tested commit to `onslicer`, if
all of this is true (`onslicer/ci/updates.py`):

- Dependabot opened the pull request, from a branch of this repository, with one commit on top of the present `onslicer`.
- Only versions in the fork's own workflow files changed: the same action, from `actions` or `microsoft`, a higher minor or
  patch version, and the commit that the action's repository has for that version.
- "Fork files and hooks", macOS arm64, Windows x64 and the dry run of the release each ended in success. Skipped is not enough.
- Nobody merges at the moment: `merge-staging` and `merge-staging-wip` have nothing that `onslicer` lacks, there is no
  `onslicer-sync/*` branch, and the newest build of `onslicer` ended green.

Else it waits, and the summary of the run says why. A major update always waits for a person. Not covered: an update also
changes workflows that no pull request runs (sync, retry, review, branch checks, publishing). A fault there shows at their
next run. And nobody reads the new version of an action before it runs here.

A merged update gets a full build like every push, but its release stays a draft, also when `ONSLICER_PUBLISH` is `yes`: the
app is the same, so nobody has to install it. It can still go public in two ways, both started by a person: a full build by
hand, and the approval of a release that waits, which takes the newest draft (see "New upstream code"). Nothing deletes old
drafts. For no build at all, set `AFTER_MERGE` in `onslicer/ci/updates.py` to `success`.

It is off until the repository variable `ONSLICER_AUTOMERGE` is exactly `yes`; before that it only says what it would do. It
also needs `SYNC_TOKEN`, see below. So `gh variable list` shows that one name while it is on, and `ONSLICER_PUBLISH` only
after the owner has set it.

Whoever merges into `onslicer` by hand: push to `merge-staging-wip` first, then check that `onslicer` is an ancestor of it.
A forced update of `onslicer` always names the commit that it replaces: `--force-with-lease=onslicer:<sha>`.

## Releases

Every green build of `onslicer` is published as `onslicer-v<upstream version>-b<build>`, always with both zips and
`onslicer-update.json`, the manifest for the in-app updater:
<https://github.com/pmaxhogan/BambuStudio/releases/latest/download/onslicer-update.json>. A push that replaces a
running build cancels it, so only the newest commit is released. No release is made, not even a draft, when the commit is
not on `onslicer`, when `onslicer` has a later commit that gets its own build (updates of the actions do not count), or when a later build is public already.
Releases wait for each other. When GitHub does not answer a question, nothing is released and the job is red; repeat it.

In two cases the script expects such a build and GitHub starts none: a later push with `[skip ci]` in a commit message, and
one that changes more than 3000 files. Then nothing is released, the summary of the run says why, and the next normal push
ends it, or a full build by hand: `gh workflow run onslicer-ci.yml --ref onslicer`.

A release stays a draft, which only the owner sees, until all of these are true:

- The repository variable `ONSLICER_PUBLISH` is exactly `yes`. It is not set by default. Only the owner sets it, when the
  fork is ready for others: `gh variable set ONSLICER_PUBLISH --body yes`. Deleting it stops publishing again.
- The packages carry the fork's own name and bundle id (`onslicer/ci/check-package.py`).
- Upstream added no code that may print, upload or update since the last public release, or somebody has looked at it.
  See "New upstream code".

The summary of the run says why a release is a draft. Every release starts as a draft and is only published after GitHub
has stored the same files that were built. If not, the run fails and the draft stays. A complete draft is never deleted: a
repeated job uses its files. Never repeat a run from before
December 26, 2026 by hand: a repeated run uses the scripts of its own commit, and those do not know the rules above.

Every full build ends with a dry run of the release (`release.sh --dry-run`, job "Dry run of the release"): all checks and the
manifest, but nothing on GitHub changes. A check that no package can pass turns that build red, not the first real release.
Only the packages count there: a question that GitHub does not answer is a warning.

What the package step checks: `check-zip.sh` (no account names, no build folder, OpenSSL's folders are the ones that the
fork sets, the updater has the build number of the manifest, the app has the fork's own identity, every icon and
recolored file of the fork is in it byte for byte), the app and its helpers start, the updater's list of files is
complete, and on Windows a real HTTPS request. If only the look is wrong (`identity` or `laid-over`), the run keeps the
package for three days as `refused-...`. No release takes that name. Like the package of every build, it is an artifact
of a public repository, so others can download it in that time.

The build number is the number of fork commits (`onslicer/ci/build-number.sh`). It goes up with every push and every
upstream merge, as long as nobody force-pushes `onslicer`. CMake gets it as `ONSLICER_BUILD_NUMBER`; other builds
get 0. Never mark a release as a pre-release: the manifest URL would skip it.

### New upstream code

The fork must not send a print unless the user chose "Print from this app". Upstream can add a new way to print that
merges without a conflict, and then no build or test shows it. So `onslicer/ci/upstream-review.sh` searches what a new upstream version adds. If it finds something, or if
the search fails, the release stays a draft, the run stays green, and one issue per version lists the lines. The app does
not offer a draft. When the search failed, there is no list, and nothing can be approved until a later search has worked.
After somebody has looked at every line:

```
gh workflow run onslicer-review-upstream.yml -f version=02.09.03.50 -f list=<id>
```

The issue has the whole command. It publishes the draft and closes the issue. `list` stands for exactly the list that was
in the issue: when it changes, the old command publishes nothing. If the publishing fails, the run is red and the draft
stays; start it again. Closing the issue by hand publishes nothing.

Only the owner decides this, for each version. No Claude session starts it, sets `ONSLICER_PUBLISH`, sets or removes the
label `upstream-reviewed`, or edits or reopens such an issue. The label counts only when a workflow of this repository
has set it. Only the workflow above does that.

The search only knows the patterns in `onslicer/ci/new-code-patterns.txt`: it lowers the risk and does not remove it.

## Upstream sync

`onslicer-sync-upstream.yml` runs daily and by hand
(`gh workflow run onslicer-sync-upstream.yml`):

1. Fast-forwards `master`.
2. If upstream has a newer release, stable or pre-release, merges its tag into
   `onslicer` on the branch `onslicer-sync/<tag>` and opens a PR, or reuses the open one.
   It waits while `merge-staging` or `merge-staging-wip` has commits that `onslicer` lacks, and asks again
   before step 4. When the oldest waiting commit is a week old, the tracking issue says so.
   The week is counted from the commit date, so work committed long before its push is reported early,
   and a staging branch that is rebased or amended at least once a week is never reported.
3. Runs the whole CI on that exact merge commit.
4. Green: fast-forwards `onslicer` to the tested commit, which marks the PR as merged, and
   publishes that build as a release.
   Green means every CI job succeeded: Windows x64 and native macOS arm64. If GitHub had
   no macOS runner, nothing is merged and the retry workflow tries again. When the PR is two
   days old, the tracking issue says so; the tries go on. A build that runs into its time
   limit counts as red.
5. Conflict, red build or any other problem: the PR stays open with the label
   `needs-manual-merge`, and one issue, "Upstream sync needs attention", says what to do.
   The issue is updated in place and closes itself when the sync works again.
   While the sync waits for a staging branch, or when `prepare` failed, the issue keeps what was
   found about the merge. If `onslicer` or upstream has moved since, it says that this is not checked again.
   `onslicer/ci/FIX-SYNC.md` is the playbook for the fix. A fix goes to the same branch and
   lands only when the same checks are green.

The highest version number wins. So after a pre-release is merged, a stable hotfix of an
older version is skipped, and `onslicer` stays on the pre-release line until upstream
releases something newer.

The merge uses the previously merged tag as merge base (`onslicer/ci/merge-tag.sh`).
A plain `git merge <tag>` conflicts between upstream's own release branches, even
without any fork change.

### SYNC_TOKEN

GitHub does not let the built-in `GITHUB_TOKEN` push commits that change
`.github/workflows`. The sync then uses the repository secret `SYNC_TOKEN`: a fine-grained
personal access token for this repository only, with read and write access to Contents and
Workflows. The sync never pushes a new workflow file of upstream, also not with this token: the push could
start it, and GitHub cannot disable a file that it does not list. That is so for a file that is
not on the default branch and never ran. The issue then asks a person.
All workflows of upstream are disabled, and the sync checks that every day.
When a person pushes a tested merge, `onslicer-ci.yml` builds it once more and releases it.
When the token is missing or expired, the sync still works for all other releases, and
for one of these it stops at the issue, which lists the commands to run.

### Testing the scripts

`python3 onslicer/ci/tests/test_release_ci.py` runs the release, approval, sync and retry scripts against a stand-in for
`gh`, and `test_updates.py` beside it the rules for updates of the actions. The job "Fork files and hooks" does it too.

### Testing the sync

The inputs `target`, `tag` and `checks` run it against a throwaway branch:

```
git push origin v02.09.02.62^{commit}:refs/heads/sync-test
gh workflow run onslicer-sync-upstream.yml -f target=sync-test -f tag=v02.09.02.65 -f checks=pretend-pass
```

## Name in upstream's texts

Where a text of upstream means this app, "Onslicer" is shown. The upstream files stay as they are:
`onslicer/theme/names.txt` lists the texts, and the step that recolors pages and C++ files puts the name into its
copies. A line that no longer finds its text fails the build or a test. The pages get the name only in a package: an app that runs
from the build folder shows upstream's name there.

## Main color

The fork's main color is one line in `onslicer/theme/colors.txt`. No upstream `.cpp` file is changed for it:
the build runs `onslicer_recolor` (onslicer/theme) over src/slic3r/GUI and compiles the copies, which it writes to
`<build>/onslicer/themed`. Errors, debug information and crash reports name the original file and line. The
package gets copies of the pictures (SVG) and web pages in the same way. PNG and GIF files stay as they are.

- `colors.txt` says what becomes of each upstream green; `keep.txt` names the places where a green stays, because it
  means a filament, a printer, somebody's logo, or that something went well.
- Only the look of the app changes. The rule does not touch libslic3r, profiles, or anything that is saved.
- A new upstream file is covered without any work. Every green from yellow-green to teal needs a decision: a shade that
  `colors.txt` does not know fails the test `onslicer_theme_check` with file and line, also in the source of the device
  page (`.ts`, `.tsx`), which is recolored after the build has made the page. Add one line to `colors.txt`, or
  an exception to `keep.txt`. An exception can be one text instead of a whole line, and it can ask for another shade.
  A line for a `.ts` or `.tsx` file is only for the check: the finished page needs a line of its own.
- Text in the main color that is drawn by hand has to ask for the dark theme (`StateColor::darkModeColorFor`, or
  `::Onslicer::link_color` in the 3D view). The test finds a color that stands in the
  line of the text call, and a few known variables; a new color in a variable it does not see. `onslicer/theme/left.txt` lists
  the texts that stay as they are, with their contrast, or as `not measured` after a sync. Such a shade is never worth a stuck sync: see `Look only:` in onslicer/ci/FIX-SYNC.md.
- The rule and the test read `#RRGGBB`, `#RRGGBBAA`, `rgb(1, 2, 3)`, `0xRRGGBB`, and three numbers in `wxColour`, `ImVec4`
  and the like. They do not see `#RGB`, `rgb()` with blanks or percent, `hsl()` and newer forms of CSS, names of colors
  (`green`, `*wxGREEN`), and Tailwind names (`bg-green-500`). Look for those by hand in what a sync brings.
- A green in a header fails the test too. Include `onslicer/ThemeColors.hpp` there, use the name of the color, and
  add a row to HOOKS.md.
- An app that runs from the build folder uses `resources/` itself, so its pictures and web pages are still green.

## The app's mark

The fork has a mark of its own. `onslicer/shell/make_branding.py` draws every file that shows it into
`onslicer/shell/branding/`, which the packages lay over `resources/`. Its first lines say how to run it. Never edit a
file in that folder by hand.

`onslicer/ci/pictures.py` searches every packaged picture for the official app's mark, by its shape, and a find stops the
release. For a new picture from upstream there are two answers: draw a file of our own with `make_branding.py`, or, if
the picture means the vendor or its products, add it to `STAYS` there. It also wants the fork's own icon in
`onslicer.exe`, byte for byte. For a picture that it cannot read, the log has the SHA-256, the length, the place in the
file and the first 40 bytes. Look at the picture, then add that SHA-256 to `LOOKED_AT`.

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
