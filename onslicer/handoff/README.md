# Print hand-off

By default the fork starts no print and sends no file to a printer. The print and send buttons export the sliced plate, or all
plates, as `.gcode.3mf` into a temporary folder and open it in the official Bambu Studio or in Bambu Connect. The user
picks the AMS slots and starts the print there. The target is a row in the preferences, group "Onslicer".

The changed places in upstream files are in onslicer/HOOKS.md. There are two locks: the actions are rerouted, and the
functions that start a print, or upload a file to a printer or a print server, refuse, in case upstream adds another way
to them.

## Print from this app

The third choice lets upstream's own print path run: its menu, its dialogs, its calls and its messages, unchanged. The
fork adds nothing to it. Only right after the choice in the question "Send to ...", with a printer of another vendor,
it may say in a message of its own what is still missing for a print. One function decides, `prints_here()` in
NoPrint.cpp, and every lock asks it each time. It reads the saved choice and says yes only when that is exactly `here`.
Nothing opens the locks for one print: the button in the question "Send to ..." saves the choice first.

## Filament sync (AMS)

Reading the filament list from the printer goes through none of the changed places. The sync reads what the printer
reports about itself: Sidebar::sync_ams_list and the Device tab use MachineObject::parse_json,
command_request_push_all and publish_json. None of these is changed, and the messages that go to a printer are not
filtered. tests/onslicer/handoff/test_hooks.cpp checks both after each merge.

## Left as upstream has it

- The printer's self-test (MachineObject::command_start_calibration), pause, resume and stop of a running print, moving,
  heating and loading filament.
- The hand-off to the Bambu Farm Manager Client (Plater::priv::do_send_to_multi_app), which has no menu entry in the fork.
- The Helio button. It sends the sliced G-code of the plate to the simulation service of another company, Helio Additive
  (Plater::priv::on_helio_process, HelioBackgroundProcess::helio_thread_start, HelioQuery::upload_file_to_presigned_url).
  It is no print and does not go to a printer. The user has to turn Helio on and accept its terms, and confirms a dialog
  each time. Slicing alone sends nothing.

## Settings

`onslicer/settings.json` in the settings folder, section `handoff`: `target` is `ask`, `studio`, `connect` or
`here`. Anything else counts as `ask`, and the locks stay closed.
`studio_path` and `connect_path` name an app that is not in its normal place. A path that is set there is the only
choice: if it is wrong, nothing is opened. Tests put a stub there.

ForkSettings reads this section and the section `update`. For these two, the file may have up to 16 MB and 64 levels.
When it is longer, deeper or no JSON object, the defaults apply, and the log says so. The file stays as it is until a
setting is changed through ForkSettings. Then it becomes `settings.json.broken`, or `settings.json.broken-2` and so on,
the log has that name, and a new file begins with this one setting. When the file cannot be opened or read, the defaults
apply too, it stays where it is, and nothing is saved until it can be read again.
