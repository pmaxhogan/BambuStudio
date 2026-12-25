# Print hand-off

The fork starts no print and sends no file to a printer. The print and send buttons export the sliced plate, or all
plates, as `.gcode.3mf` into a temporary folder and open it in the official Bambu Studio or in Bambu Connect. The user
picks the AMS slots and starts the print there. The target is a row in the preferences, group "Onslicer".

The changed places in upstream files are in onslicer/HOOKS.md. There are two locks: the actions are rerouted, and the
functions that start a print or upload a file refuse, in case upstream adds another way to them.

## Filament sync (AMS)

Reading the filament list from the printer goes through none of the changed places. The sync reads what the printer
reports about itself: Sidebar::sync_ams_list and the Device tab use MachineObject::parse_json,
command_request_push_all and publish_json. None of these is changed, and the messages that go to a printer are not
filtered. tests/onslicer/handoff/test_hooks.cpp checks both after each merge.

## Left as upstream has it

The printer's self-test (MachineObject::command_start_calibration), pause, resume and stop of a running print, moving,
heating and loading filament, and the hand-off to the Bambu Farm Manager Client (Plater::priv::do_send_to_multi_app),
which has no menu entry in the fork.

## Settings

`onslicer/settings.json` in the settings folder, section `handoff`: `target` is `ask`, `studio` or `connect`.
`studio_path` and `connect_path` name an app that is not in its normal place. A path that is set there is the only
choice: if it is wrong, nothing is opened. Tests put a stub there.
