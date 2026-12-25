# Testing the bridge without clicks

    ONSLICER_BRIDGE_SCRIPT=<file.js> <app> --datadir <empty folder>

Runs the script once in the page of the Onshape tab, after the page has sent `host.ready`. It works with the real engine
and with the stand-in (`ONSLICER_ENGINE=<program>` picks one). Both variables are ignored when the app runs on its normal
settings folder, so use `--datadir` or `ONSLICER_SETTINGS_ROOT`.

`<settings folder>/log/onslicer-bridge.log` then gets one line per message, in both directions, and the lines of `log()`.
The script ends with the line `test done` or `test failed: <reason>`.

The script is the body of an async function. It can use:

| Call | Does |
|---|---|
| `await send(type, payload, seconds)` | sends a message as the page does and returns its `host.result` |
| `await wait(type, seconds)` | returns the next message of this type from the app, such as `host.applyResult`; call it before the `send` that causes it |
| `await app(action)` | `objects`, `undo`, `redo`, `delete` (the last object) or `save` in the app. Returns all objects with the names, positions and sizes of their parts, and the box and the plate (from 0; -1: none) of each copy. `save` works for a project that has a file. `slice` slices all plates, `paint` and `ears` open the tool for painted supports or brim ears on the last object. `state` returns the open tool (18: none), the name of the next undo step, whether the app is slicing, and for each plate whether its slice result is valid. `close` closes the window. `rebuild` builds the window again, as after the choice of another language, and the script runs once more in the new tab. `reload` (macOS) does "Reload from disk" with the last object; if a file picker opens, it is canceled after 6 seconds. `links` returns the link data of the open project instead, `updates` the number on the tab and whether it came from the engine |
| `await sleep(seconds)` | waits |
| `log(value)` | writes a line |

    log((await send('host.focus')).ok);
    const opened = wait('host.projectChanged');
    await send('host.openProject', {path: '/tmp/test/p.3mf'});
    log(await opened);

The app does not offer to restore the last project, and it closes without a question about unsaved changes, and it
does not look for newer printer profiles. Any other dialog of the app still needs a click. While one is open, messages that
open a project or change its parts are refused with `Close the open window first.`
