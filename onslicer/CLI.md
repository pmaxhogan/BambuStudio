# onslicer-cli: contract, version 1

`onslicer-cli` reads, creates and updates Bambu Studio projects (.3mf) that are not open in the app. Other programs
call it through what is written here. Within version 1 things can be added, but nothing is renamed, removed or given
another meaning. `onslicer-cli --version` prints `{"contract": 1}`; a later version adds to this one.

Not part of the contract: the wording of `text`, `error`, `stay` and `follow`, the order of findings, and the names,
default values and levels of the policy (`--set`, `--policy`, `policy`).

    onslicer-cli inspect <project.3mf> [--source <mesh.stl>]...
    onslicer-cli create  <new.3mf> --template <project.3mf> --mesh <mesh.stl>[*copies]... [options]
    onslicer-cli update  <project.3mf> --part <part>=<mesh.stl>... [options]
    onslicer-cli --version | --help

Stdout always has exactly one JSON object, except for `--help`. A usage error also prints a line on stderr. Unknown
fields, finding codes and actions must be ignored by the caller. Mesh files are STL, in millimeters.

## Exit codes

| Exit | Meaning | JSON |
|---|---|---|
| 0 | done, planned, or nothing to do; no warnings | `status` written, planned or unchanged (`inspect` has no `status`) |
| 6 | the same as 0, with warnings | the same, see `findings` |
| 1 | error | `{"status": "error", "code", "error"}` |
| 2 | wrong usage | the same with `code` "usage" |
| 3 | refused | `status` refused, see `findings` |
| 4 | needs a decision (`update`) | `status` needs-decision, see `decision` |
| 5 | Bambu Studio has the project open (`update`) | `status` project-open, or an error with `code` "project-open" when it was opened during the update |

With 1 to 5 nothing was written. When several apply, 5 comes before 3, and 3 before 4. The `code` of an error is
"project-changed" (somebody saved the project during the update: inspect it again and retry), "project-open", "usage"
or "error". Treat an unknown `code` as "error" and an unknown exit code as 1.

## Naming parts

`--part <part>=<file>` puts a new mesh into one part. `<part>` is

- `guid:<guid>`: **the way for programs.** A name can also belong to a part from another document.
- `part:<object id>/<position>`, as printed by `inspect`
- `cut:<name>`: all pieces of the recorded cut of this file (`cut_record.files` of `inspect`)
- anything else: the name of the part

`--mesh <file>` takes all parts that have the name of the file. **It is for use by hand only**: it cannot tell two files with
the same name apart.

Take the guids from `inspect` right before the update, not from an older copy of the link data: `links[]` says which parts
and pieces belong to a link now, and `objects[].parts[].guid` has their guids. The app gives new guids to pieces when a
part is cut. Give one `--part` for each part of the link, with the same file; for pieces of a recorded cut one of them is
enough, and more do no harm. A guid that is not in the project is an error. The file should have the name `mesh_file` of
the link, because the app looks for that name when it reloads.

## Options

| Option | For | Meaning |
|---|---|---|
| `--part <part>=<file>` | update | see above |
| `--mesh <file>` | update | see above |
| `--mesh <file>[*n]` | create | one object per file, with n copies |
| `--old-part <part>=<file>`, `--old-mesh <file>` | update | what the part was made from; only needed when the project has no copy of it |
| `--when-moved stay` or `follow` | update | the answer to exit code 4; it holds for all parts of the call |
| `--output <file>` | update | write a new project and leave the original alone; must not exist |
| `--backup-dir <folder>` | update | default: `.onslicer/backups` beside the project |
| `--template <project>` | create | gives printer, filaments and print settings; its objects are not taken |
| `--link-data <file.json>` | create, update | a complete link.json, see below |
| `--metadata <name>=<value>` | create, update | model metadata |
| `--auxiliary <path>=<file>` | create, update | a file for `Auxiliaries/<path>` |
| `--dry-run` | create, update | the full plan, nothing is written; same exit codes |
| `--set <name>=<value>`, `--policy <file.json>` | create, update | policy; `--set` wins |
| `--source <file>` | inspect | mesh files to compare the parts with |
| `--temp-dir <folder>` | all | where running apps keep their open projects; found automatically |
| `--json` | all | accepted, changes nothing |

`create` never overwrites a file. `update` without any mesh is allowed when it brings link data, metadata or auxiliary files.

## Output of update

- `status`: written, planned, unchanged, refused, needs-decision or project-open
- `level`: the highest level of all findings: silent, warn, ask or refuse
- `schema`: "onslicer.update/1"; `path`; `sha256_before`
- `parts[]`: `mesh_file`; `action` (unchanged, replace, move, record, cut); `used_by[]` with `object_id`, `part`, `name`,
  `guid`; `triangles_before`, `triangles_after`; `old_center`, `old_center_from`, `new_center`, `shift`. With the action cut
  also `cut`: `volume_before`, `volume_after`, `section_overlap`, `open_edges`, and `outlines`, `holes` and `bodies`, each
  with `_before` and `_after`
- `objects[]`: `object_id`, `name`, and one value per copy in `raised[]`, `world_before[]` and `world_after[]`
- `dropped_connectors[]`: connectors that no longer fit into the cut face and are removed: `object_id`, `part`, `name`,
  `guid`, `connector` (number in the cut, from 1), `sticks_out` (mm). Each piece lists its own. Dowels that are objects
  of their own stay
- `findings[]`: `code`, `level` (info, warn, ask, refuse), `text`, and details that depend on the code
- `policy`: all values that were used
- `entries`: `replaced`, `added`, `removed`; for written and planned
- `backup` (not with `--output`), `output`, `sha256_after`; for written

Positions of parts are those before the update.

### decision

Only for needs-decision. A part was moved as a whole inside its file, and nobody has said what that means for the plate.

- `about`: "moved"; `option`: "--when-moved"
- `moved[]`: `link` (id or null), `mesh_file`, `cut`, `by` (mm, in the CAD file), `parts[]`, `stay` and `follow` (a sentence
  each about what this answer does). With `cut` false it is about a whole part: it stays on the plate, or moves on the plate
  as it did in the file. With `cut` true it is about the plane of a cut: it stays in the file, or moves along with the part
- `choices.stay` and `choices.follow`: `status`, `level`, `parts`, `objects`, `dropped_connectors` and `findings` of the plan
  with this answer. One of them can be refused; when both are, the result is "refused" and there is no question

`parts` and `objects` of the main output are empty then. When different parts need different answers, call `update` once
for each.

## Output of create

`status` (written, planned, refused), `level`, `schema` ("onslicer.create/1"), `output`, `plates`, `objects[]` (`object_id`,
`name`, `guid`, `mesh_entry`, `triangles`, `center`, `instances[]` with `plate` and `world`), `policy`, `findings[]`, and
`sha256_after` when written.

## Output of inspect

- `schema`: "onslicer.inspect/1"; `path`; `sha256`; `open` with `open` and `pids[]`; `metadata`
- `presets`: `printer_settings_id`, `printer_model`, `print_settings_id`, `filament_settings_id[]`, `version`; each only when
  the project has it
- `link_data`: link.json parsed and printed again, or null; `auxiliaries[]` with `name` and `size`; `has_gcode`
- `plates[]`: `index`, `name`, `instances[]`; `cut_record`: null, or `readable` and `files[]`
- `objects[]`: `id`, `position`, `name`, `cut`, `connectors[]`, `settings`, `instances[]`, `parts[]`
- `objects[].parts[]`: `index`, `id`, `type`, `name`, `guid`, `mesh`, `paint`, `source`, `settings`, `transform`, `world[]`
- `parts[].mesh`: `entry`, `id`, `users`, `vertices`, `triangles`, `hash`, `volume`, `size`, `box_center`
- `parts[].source`: `file` (the stored name, only a hint), `file_kind` (mesh, project, other, null), `stored_offset` (can be
  wrong), `computed_offset` and `computed_from` (proved with a mesh file), `link` (id or null), `cut_from`, `split_from`
  (null, or `mesh`, `by` (mesh or name), `bodies[]` from 1, `of`)
- `links[]`: `id`, `mesh_file`, `state`, `by` (hash, vertices, null), `parts[]` and `pieces[]` with `object_id` and `part`

| `links[].state` | Meaning |
|---|---|
| applied | the project has the mesh that the link speaks of |
| differs | it has another one, for example after a reload by hand |
| unverified | the project has no copy of the mesh to compare with |
| only-pieces | only pieces of it are left, from cuts or splits |
| no-part | nothing in the project belongs to this link |

## link.json

`Auxiliaries/Onshape/link.json`, schema `onslicer.link/1`. Pass the complete file with `create` and `update`.

- The caller owns `schema`, `project_id`, and for each link `id`, `source`, `route`, `request_key`, `mesh_file`,
  `applied.sig`, `applied.sig16`, `applied.mid`, `applied.exported_at`, `history`, and all fields unknown to the tool.
- The tool fills in `applied.fp`, `applied.cad_center`, `applied.src_entry` and `bind`, for the links whose mesh is part of
  the call, and `applied.applied_at` and `applied.by` when they are missing.
- `project_id` is copied to the model metadata `OnslicerProjectId`.
- When a mesh changes and no link data is passed, the revision fields of its link become null.
- Two links with the same `id` or the same `mesh_file` (ignoring case) are an error, and so is a newer schema.

`tests/onslicer/project/tri_set/` has mesh files with their fingerprints, for other implementations of `applied.fp.cad`.

## Known limits

- An open project is found by what the app writes down after it has read the file. A project that the app is still loading
  is not seen as open.
- On Windows, finding open projects has not been tried with a running app yet.
- A connector of a cut that was made before there was a record of cuts is not removed when it no longer fits. The finding
  `connectors-unchecked` says so.

## Findings to handle by code

| Code | Meaning |
|---|---|
| split-part | the part is one body that the app split off from its file; it cannot be updated yet |
| split-part-left | such a part is in the project and stays as it is |
| cut-part | a piece of a cut that is not known; give the file that was cut with `--old-part` |
| different-part | the new mesh does not look like a new version of the old one |
| center-unverified | cannot prove where the old mesh was in its file; give it with `--old-part` |
| paint-dropped | paint on the part is lost |
| moved-in-file, cut-part-moved | see `decision` |
| cut-connector-sticks-out | see `dropped_connectors` |
| connectors-unchecked | the cut was worked out from its pieces, so nobody checked whether the connectors still fit; they stay |

Codes that begin with `cut-` and are not in this table are reasons of the re-cut engine (`Recut::to_string`). A dry run
lists all codes with their levels in `policy.levels`.
