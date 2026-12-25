# Self-update

The app reads `onslicer-update.json` from the newest release at start and once a day. After one click it downloads the
package for this system, checks size and SHA-256, unpacks it next to the app, runs the new version once with `--help`,
and quits. `onslicer-updater`, copied out of the running version, then exchanges the two app folders and starts the new
one. If that one ends before its main window is up, the helper exchanges them again and starts the old one.

Everything is in `.onslicer-update` next to the app until the exchange. The old version stays there until the new one
has run for about two minutes. A download or an unpacking that is interrupted leaves the app as it was, and the next
update clears the folder first.

Upstream's own version check, its question about beta versions and its window for a new version are off. Nothing here
reads or changes anything of a printer. `onslicer-updater --version` prints its version and build number.

## Left as upstream has it, on purpose

- The version policy (VersionPolicyManager). With it the vendor warns about a version of Bambu Studio or stops it. The
  fork neither switches it off nor changes its text. The updater does not read it, so it is never taken for an update.
- The notice for a project from a newer Bambu Studio (Newer3mfVersionDialog). It has a download link only if the
  settings hold `cloud_software_url`, and nothing writes that any more: the code in PresetUpdater.cpp is in `#if 0`.
- Updates of presets, of the network plugin and of printer firmware.

## Limits

- Windows has no call that exchanges two folders at once, so there are two renames. If the computer stops between them,
  the app's folder is missing. Both versions are then in `.onslicer-update\new`, the old one with `.old` at the end of
  its name. The same goes for a macOS disk that is not APFS.
- A version that starts but hangs is left alone. When it ends without having come up, the old one returns.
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

The helper is copied byte by byte. A normal file copy keeps the mark of a browser download (measured), and macOS could
then refuse to run the helper on its own.

Not measured: an app that came from a browser and that the user allowed in System Settings. To check it once:

1. Download the macOS zip of a release that is not the newest one with a browser. Open it, move the app to Applications.
2. Open the app. macOS refuses. System Settings > Privacy & Security > Open Anyway.
3. Click "Update and restart" when the app offers the newer build. Expected: the app opens again and macOS asks nothing.
4. In Terminal, `xattr -p com.apple.quarantine <the app>`. Expected: "No such xattr".
