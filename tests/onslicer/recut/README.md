# Tests of the re-cut code

They need no window and no data: all parts are made in code.

A few checks also run on files of your own. They print one line, `skipped: <variable> is not set`, when there are none:

| Variable | Folder or file |
|---|---|
| RECUT_CORPUS | a set of parts and their changed versions with a manifest.json; RECUT_CORPUS_BASE and RECUT_CORPUS_CSV are optional |
| RECUT_PAIRS | folders with old.stl and new.stl; RECUT_PAIRS_ONLY picks one |
| RECUT_STLS | a folder with STL files, for the rule that tells a moved part from one that grew; RECUT_PART=2/8 runs a share of them |
| RECUT_PROJECT, RECUT_SOURCES | a project with cut objects, and the STL files they come from, separated by `\|` |
| RECUT_SAMPLES | an empty folder that gets sample projects for tests of the app by hand |

A test that shows no sign of life for 60 seconds ends the program with exit code 124. Time in which the whole machine stands
still does not count. `ONSLICER_TEST_SECONDS` sets another limit, 0 is none; large folders of your own may need it.

Windows headers define `near` and `far` as empty macros and `small` and `interface` as types. No variable, member or
function may have one of these names, here and in src/libslic3r/onslicer.
