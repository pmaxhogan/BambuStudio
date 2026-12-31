# Self-update

The app reads `onslicer-update.json` from the newest release at start and once a day. After one click it downloads the
package for this system, checks size and SHA-256, unpacks it next to the app, and reads the build of the new version in
the file of its `onslicer-updater`. Then it runs the new version once with `--help`, asks its `onslicer-updater` once
for the build, and quits. `onslicer-updater`, copied out of the running version, then exchanges the two app folders and
starts the new one. If that one ends before its main window is up, the helper exchanges them again and starts the old
one.

Everything is in `.onslicer-update` next to the app until the exchange. A new version is made ready in its folder `next`
and moves to `new` when the app quits, unless another window of it is open. A download or an unpacking that is
interrupted leaves the app as it was, and the next update clears `next` first.

The old version stays in `new` until two sessions of the new one have lasted 90 seconds. When the app quits for another
update, that version moves to `old`. If the update is then not installed, the next session of any build but the new one
that lasts 90 seconds with no other window open, or the next update from such a build, puts it back. If it is installed,
the first session of the new build that lasts as long removes it. When two starts ended earlier, and the user had not
quit in the normal way, the next start offers to go back to the old version. Each build has its own count: when the user
puts another build in place by hand while a version is kept, that build begins at 0, for the offer and for the two
sessions.

A new version that was started for the check and is then not used stays in `next`, up to the size of one unpacked app.
It is removed by the next clean-up, a minute after its last program ended at the earliest, or by the next update, which
waits for the rest of that minute. The user can stop that wait. After an update that the helper did not install, and
after a way back, the
next one waits up to a minute, too. Each session cleans up once, 90 seconds after its start or later: not while an
update is offered or prepared, while another window is open, or while a program from the folder runs. What is tried
after that stays until the clean-up of a later session or the next update.

Nothing is exchanged, and the app says why, at once or at its next start, when

- another window of the app is open, or any other program from the app's folder still runs a minute after the app has quit.
  Only in the second case the app opens again;
- the app's folder has files that are not on the list that came with that version (below). They belong to the user, and
  an update would take them away. This is checked before the download and again right before the exchange. The list has
  only names: a file that came with the app and that the user edited is replaced, as with any updater;
- another copy of the app in the same folder still keeps its version from before. Two updates at the same place would take
  each other's versions away. The message says what to do: use the other copy two times for two minutes, or move this one;
- the package has another build in it than the manifest says, no complete list of its files, or a link that leads out;
- the new version, or the `onslicer-updater` in it, cannot be used on this computer.

The last two are always found before the app quits.

If other programs keep the folders locked so that the version that the user should have cannot be put in its place, the
helper tries to show a message that says where that version is and what to do. Before that it tries to write the same
words into a text file beside the app's place, from which the path can be copied. That file stays until an app in that
place has come up.

If something unexpected happens in the helper itself before the new version is up, it tries to have one of the two
versions in the app's place. Where that does not work, or where the one in the place does not start, it tries to show
the message and to write the text file. A version that still runs then and ends later without having come up is not
noticed: nobody hears of that one. The helper starts nothing: the user opens the app.

The key `check` in the section `update` of `onslicer/settings.json` in the settings folder turns the check off:
`"update": { "check": false }`. Then there is no request to GitHub, except after a click on Help > Check for Updates.

## What installed versions rely on

An installed version checks the next one, and a later release cannot repair it from outside. So these must stay:

- `onslicer-updater --version` prints `onslicer-updater <version> build <number>` and the end of the line. This line is
  one text in helper.cpp. An installed version first looks for the whole line, with the end of the line right after the
  number, in the program's file of the next version. After `onslicer-updater ` the line has to be shorter than 100
  characters, and there must not be a second one with another number. Nothing stands between the number and the end of
  the line, the number has at most 9 digits, and the program's file is not larger than 64 MB. Before a release
  onslicer/ci/check-package.py looks for this line by the same rule. It refuses a package when the line has another
  version or number, and when the program is not at `<folder>.app/Contents/MacOS/onslicer-updater` or
  `<folder>/onslicer-updater.exe`. It also refuses one without the app's own program or `onslicer-files.txt` in its
  place, or with a link that leads out of the app.
- `onslicer-updater --is-build <number>`: exit code 0 for its own number, else 1. An installed version starts the
  program of the next version once with this. It refuses the update, and says which of the three it was, when the
  program ends with another code, when the system does not start it, or when it has not answered within a minute.
  Versions from before the one that reads the file know the build only from this answer, and do not tell the three
  apart.
- In `.onslicer-update`: `started` has the build number of the version that is up. `result.txt` is one line, `updated`
  or `failed: <reason>`. `previous.txt` has four numbers: the build that is kept, starts that ended early, sessions
  that lasted, and the build whose starts and sessions these are, or 0 before its first one.
  The kept version is the only folder in `new`. When the helper does not install an update after the app
  has quit, that folder is the version that was not installed, until the kept one is put back or, without one, until the
  folder is removed. `old` has the version that was kept before. `old.txt` has the first line of `previous.txt` as it
  was, and in its second line the build that was to be installed: while any other build runs, the update counts as not
  installed. `tried.txt` in `next` is one line, `begun <time>` or `ended <time>`, in seconds since 1970. `begun` is
  written when the check begins, when the app quits for the way back,
  and in place of `ended` when the app sees that a program still runs there; `ended` when
  its programs were seen to have ended, and when the app reads that an update was not installed and nothing runs there
  any more. After `begun` the minute begins when the app next looks and nothing runs there. `app.txt` has the name of
  the app's folder. Another copy of the app next to it does not touch any of this and does not update itself as long as
  that app is there. Without `app.txt` the folder belongs to whoever asks.
- `onslicer-files.txt`, on macOS in Contents/Resources, else next to the program: UTF-8, one path per line, relative to
  the app folder, with `/`. Written by `onslicer-updater --write-file-list <app folder>` as the last step before signing.
  `--check-file-list` compares it with a folder and exits with 1 when a name is missing on either side. Folders named
  `_CodeSignature` and the files that Finder and Explorer leave are not counted.
- The tests with the tag `[github]` in tests/onslicer/update: the packaging runs them to try the certificates.

Upstream's own version check, its question about beta versions and its window for a new version are off. The notice for a
project from a newer Bambu Studio stays, but its link and its button open the fork's releases. Nothing here reads or
changes anything of a printer. `onslicer-updater --version` prints its version and build number.

## Left as upstream has it, on purpose

- The version policy (VersionPolicyManager). With it the vendor warns about a version of Bambu Studio or stops it. The
  fork neither switches it off nor changes its text. The updater does not read it, so it is never taken for an update.
- Updates of presets, of the network plugin and of printer firmware.

## Limits

- Windows has no call that exchanges two folders at once, so there are two renames. If the computer stops between them,
  the app's folder is missing, and nothing repairs that by itself. Nothing is lost: next to the app's place, in the
  hidden folder `.onslicer-update\new`, are both versions. The text file `<name of the app> - where is it.txt` beside
  the app's place has the full path of the version from before. Moved back to the app's place and renamed to the app's
  name, it is the app again. In an update that is the folder with `.old` at the end of its name. When the version from
  before was just being put back, it is the one without `.old`. In the rare case that both names end in `.old`, because
  an earlier update could not give the kept folder its usual name, it is the one with the shorter name. If that version
  does not start and the newer one returns, the text names the newer one. The text is written before the first rename and
  removed after the last, or by the next start of the app, also when the user quits it in the setup wizard. The same goes
  for a macOS disk that is not APFS.
- On a Windows disk that has no attribute for hidden files, the folder `.onslicer-update` is visible, although the message
  and the text file call it hidden. The path to paste that they name works either way.
- A version that starts but hangs is left alone. When it ends without having come up, the old one returns.
- While a version hangs at its start, the helper waits until that version ends or another start of it comes up. The program
  that hangs counts as another window of the app. Until it ends, the app does
  not remove the version from before, and refuses an update and the way back.
- If a new version hangs while it starts, end it by force: the version from before then comes back by itself. If you
  restart the computer instead, the new version may stay; then the one from before is still in the hidden folder
  `.onslicer-update/new` next to the app.
- An update that is ready is dropped without a word when the app does not end by a normal quit; it is offered again at a
  later check for updates.
- While a program runs from the folder `.onslicer-update`, for example a helper that hangs, the app refuses an update
  and the way back, and removes nothing there. The message says what to do when it does not end by itself: restart the
  computer.
- When an update was not installed, and the user puts the same build in place by hand before the kept version was put
  back, that counts as an update that worked, and the version in `old` is removed.
- When the disk takes no mark, for example because it is full, an update right after a way back does not wait for the
  minute.
- A version that comes up once and later always ends before its main window cannot offer the way back. The old version is
  then still in `.onslicer-update/new`.
- The folder `.onslicer-update` knows its app by name.
  If two copies of the app are in one folder and you rename the one that was just updated before you have used it two
  times for two minutes, the other copy can remove the version that the renamed one kept, or offer to go back to it. No
  copy of the app is replaced unless you accept. Give each copy a folder of its own.
  When the user accepts, the other copy is replaced by that version, and its own
  one is kept. The renamed copy loses its way back when the other one accepts, also if nothing is exchanged after that, when
  it updates itself, or when it has lasted and removes the kept version. It is not offered what the other one keeps. When
  the user of the other copy declines, the renamed one can still go back.
- The app must be in a folder that the user can write to.

## Measured on macOS 27.2, arm64, app signed ad hoc

| What | Result |
|---|---|
| App updates itself in /Applications, started by macOS (`open`) | Exchanged and opened again, no question from macOS |
| The same in ~/Applications and in another folder, started from a shell | The same |
| Attributes on all files of the new app | Only `com.apple.provenance`, no `com.apple.quarantine` |
| `codesign --verify --deep --strict` after the exchange | Valid |
| `spctl -a` | Rejected, as for every app without a Developer ID. macOS asks it only for files marked as downloaded. |
| New version that macOS cannot open | Old version back and opened again within a second |
| New version that crashes 2 seconds after it was opened | Old version back and opened again |
| App killed with `kill -9` while it unpacked the new version | Old version intact. The next try updated it. |
| New version killed twice within seconds of its start, then opened again | Went back to the old version, opened it, and does not offer the newer build again |
| Package with build 2 in it, manifest says 3 | Refused after the download. Old version and its folder as before. |
| `--check-file-list` on both versions after they had run | No file that is not on the list |
| `"check": false` | No request |

On Windows only the tests in tests/onslicer/update have run, on the CI runner. They exchange folders with the real helper
and a small program in the place of the app, also with files that are held open, so that a folder cannot be renamed.

The helper is copied byte by byte. A normal file copy keeps the mark of a browser download (measured), and macOS could
then refuse to run the helper on its own.

Not measured: an app that came from a browser and that the user allowed in System Settings. To check it once:

1. Download the macOS zip of a release that is not the newest one with a browser. Open it, move the app to Applications.
2. Open the app. macOS refuses. System Settings > Privacy & Security > Open Anyway.
3. Click "Update and restart" when the app offers the newer build. Expected: the app opens again and macOS asks nothing.
4. In Terminal, `xattr -p com.apple.quarantine <the app>`. Expected: "No such xattr".
