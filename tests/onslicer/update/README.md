# Tests of the updater

`onslicer_update_tests` tries the updater without a window: the manifest, the download from a server in the test, the package,
and the exchange of the app folder with the real helper program.

Many cases start programs that they make themselves: copies of a small program that stands in for the app, and of the
helper. The rule for such a case is at the top of `stand_ins.hpp`.

On macOS the whole program is left out, also its cases that start nothing, unless it runs on one of GitHub's machines
(`GITHUB_ACTIONS` is `true` there) or somebody asks for it:

    ONSLICER_TEST_OWN_PROGRAMS=1 ctest --test-dir build/tests/onslicer -R '^onslicer_update_tests$' --output-on-failure

Without that it says so in one line, starts nothing, and `ctest` lists it as skipped. That is also so when one case is asked
for by name. On Windows it always runs.
