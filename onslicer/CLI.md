# onslicer-cli: contract, version 7

`onslicer-cli` reads, creates and updates Bambu Studio projects (.3mf) that are not open in the app. Other programs
call it through what is written here. Things can be added, but nothing is renamed, removed or given another meaning.
What came with version 2 is marked (2), what came with version 3 is marked (3).

## Which version is it?

- **Every JSON result starts with the field `contract`** (now 7), errors too. Results of versions 1 and 2 do not have it.
- `onslicer-cli --version` prints `contract` and, since version 3, `features`, a list of names:
  `{"contract": 7, "features": ["add", "new-bodies", "old-splits", "one-object", "parent-pid", "reading", "same-name", "same-part", "split", "strip", "when-unsure"]}`
- `onslicer-cli --supports <feature>` (3) prints `contract`, `feature` and `supported`. Exit code 0 means yes, any other one no: this version
  ends with 1 for a name that it does not know, and older versions end with 2, because they do not know the option.

| Version | New | `features` |
|---|---|---|
| 1 | `inspect`, `create`, `update` with `--part`, `--mesh`, `--old-part`, `--old-mesh`, `--when-moved` | - (no list) |
| 2 | `update --add` | add |
| 2 | `--one-object` | one-object |
| 2 | `--when-unsure`, `cuts[]`, `skipped[]`, `readings[]`, exit code 4 about "unsure" | when-unsure |
| 3 | `--reading`, `selectable` in `readings[]`, finding `cut-reading-chosen` | reading |
| 3 | `update` of parts that the app split into their bodies and recorded, see "Parts that were split" | split |
| 3 | `strip` | strip |
| 3 | `contract` in every result, `features`, `--supports` | - (always, from 3 on) |
| 4 | a new body of a split part becomes a new part, `new_parts[]`; `cut-body-added` is a warning and no refusal any more | new-bodies |
| 4 | `update` of parts from a split without a record, when their old mesh file is known; finding `cut-inferred-split` | old-splits |
| 4 | `cut-body-replaced`, exit 3: in a split, one body is gone and another one is new | - |
| 5 | the same is a question, exit 4 about "unsure"; `--same-part`; `replaced[]` in `cuts[]`, `unsure[]` and `skipped[]`; policy `cut_pair_bodies`; findings `split-by-number` and `split-by-place` | same-part |
| 5 | `--parent-pid` | parent-pid |
| 5 | an update that would change no entry is "unchanged" and makes no backup; an empty `guid:` is wrong usage | - |
| 6 | a part that only has the name of a linked part can be a question, exit 4 about "unsure"; `--same-name`; `bound` and `same_name[]` in `unsure[]`; `links[].undecided[]` and the state "undecided"; finding `same-name-other-shape` | same-name |
| 6 | `skipped[]` also has links with nothing updated for the reasons `split-part-left` and `same-name-other-shape` | - |
| 6 | `bind.left` and `links[].left[]`: pieces that an update left behind; `split-part-left` also for pieces that the call did not name | - |
| 6 | `--when-unsure skip` leaves all parts of a link alone when its cut is left, not only the cut pieces | - |
| 6 | exit 4 about "moved" also for most cut parts that got thicker on both sides, or were moved and made longer; before, they were taken as grown | - |
| 6 | the first link data of a project takes over the mesh files that it has | - |
| 7 | which parts and pieces belong to a link is what the app says, see "Which parts belong to a link". Pieces of a cut can be a question, too, exit 4 about "unsure" with `same-name-other-shape` | - |
| 7 | the finding `cut-record-shared`, exit 3: two links know the pieces of one cut | - |
| 7 | CHANGED: `--when-unsure apply` is no answer to `same-name-other-shape` any more. Before, it left such parts alone and updated the others, exit 6; now exit 4, and nothing is written. "skip" leaves the whole link | - |
| 7 | CHANGED: a part without a guid and with another shape, beside one that has the kept mesh, is no question any more. Before, exit 4 with `same-name-other-shape`; now the one with the kept mesh is updated and the other one is left, exit 6 with `same-name-not-linked`. When only a piece of a cut has the kept mesh, it is still a question | - |
| 7 | CHANGED with the line above: a call by name, `--part <name>`, no longer gets the question when one part has the kept mesh: every part of the name gets the mesh; use `--mesh` to update a link | - |
| 7 | CHANGED: a part that only has the name of a link, or is in `not_this`, gets no new mesh through another part that shares its mesh: exit 3 with `shared-mesh`. Before, it got the mesh when nothing was in question | - |
| 7 | CHANGED: `--mesh` leaves modifiers and negative parts alone | - |
| 7 | an update that the app refuses for parts that a link only takes by their name is refused with the reason of the app, exit 3 | - |
| 7 | the finding `converted-unit`, exit 3, and the question `cut-record-other-file`, exit 4 about "unsure" | - |
| 7 | the questions `cut-older-place` and `cut-found-by-shape`, exit 4 about "unsure"; `by` "shape" in `unsure[].parts[]` | - |
| 7 | the refusals `cut-too-large` and `cut-record-full`, exit 3 (an update is refused when the record is full, also where the app goes on and forgets older states); a record of the cuts above its limits is one that cannot be read; a project whose meshes take too much work to compare ends with exit 1 | - |
| 7 | a part in `bind.not_this` of a link is none of its parts | - |
| 7 | bodies of a file that share an edge are counted one by one, so `split_from.of` and the numbers in `split_from.bodies[]` can be others than before for such a file; `bodies[]` has several when they are one part | - |
| 7 | `skipped[]` also has links with nothing updated for the reasons `shared-mesh` and `cut-found-by-shape` | - |
| 7 | CHANGED: a copy of a part with a cut that cannot be made again no longer stops the update of the other copies. Before, exit 3 with `cut-contour-cut`, `cut-self-check-failed` or `cut-anchor-not-supported`; now that copy is left and the others are updated, exit 6 with the same code as a warning. When the call updates no other copy, it is still exit 3 | - |

Two versions that can do different things never have the same number, once one of them was released. Names of features stay.
A caller that needs a feature should ask at its start and say plainly when it is missing: an older version ends with exit code 2 for an
option that it does not know, and writes nothing.

Not part of the contract: the wording of `text`, `error`, `stay` and `follow`, the order of findings, and the names,
default values and levels of the policy (`--set`, `--policy`, `policy`).

    onslicer-cli inspect <project.3mf> [--source <mesh.stl>]...
    onslicer-cli create  <new.3mf> --template <project.3mf> --mesh <mesh.stl>[*copies]... [options]
    onslicer-cli update  <project.3mf> --part <part>=<mesh.stl>... [--add <mesh.stl>[*copies]]... [options]
    onslicer-cli strip   <project.3mf> [--output <new.3mf>] [--backup-dir <folder>] [--dry-run]
    onslicer-cli --version | --supports <feature> | --help

Stdout always has exactly one JSON object, except for `--help`. A usage error also prints a line on stderr. Unknown
fields, finding codes and actions must be ignored by the caller. Mesh files are STL, in millimeters.

## Exit codes

| Exit | Meaning | JSON |
|---|---|---|
| 0 | done, planned, or nothing to do; no warnings | `status` written, planned or unchanged (`inspect` has no `status`) |
| 6 | the same as 0, with warnings | the same, see `findings` |
| 1 | error | `{"contract", "status": "error", "code", "error"}`, and `findings` when a part with the name of the mesh file belongs to another link, (7) or when it was answered before that it is not the one of the link, or when only its shape says that it is a piece |
| 2 | wrong usage | the same with `code` "usage" |
| 3 | refused | `status` refused, see `findings` |
| 4 | needs a decision (`update`) | `status` needs-decision, see `decision` |
| 5 | Bambu Studio has the project open (`update`, `strip`) | `status` project-open, or an error with `code` "project-open" when it was opened during the update |

With 1 to 5 nothing was written. When several apply, 5 comes before 3, and 3 before 4. The `code` of an error is
"project-changed" (somebody saved the project during the update: inspect it again and retry), "project-open", "usage"
or "error". Treat an unknown `code` as "error" and an unknown exit code as 1.

## Naming parts

`--part <part>=<file>` puts a new mesh into one part. `<part>` is

- `guid:<guid>`: **the way for programs.** A name can also belong to a part from another document.
- `part:<object id>/<position>`, as printed by `inspect`. The way for a part without a guid: `guid` in `inspect` is empty when the
  project was saved by an older app that has no guids. `guid:` with nothing after it is a usage error (5)
- `cut:<name>`: all pieces of the recorded cut of this file (`cut_record.files` of `inspect`)
- anything else: the name of the part

`--mesh <file>` takes all parts that have the name of the file, but none of another link, see "Which parts belong to a link". **It is for use by hand only**: it cannot tell two files with
the same name apart.

Take the guids from `inspect` right before the update, not from an older copy of the link data: `links[]` says which parts
and pieces belong to a link now, and `objects[].parts[].guid` has their guids. The app gives new guids to pieces when a
part is cut. Give one `--part` for each part of the link, with the same file; for pieces of a recorded cut one of them is
enough, and more do no harm. A guid that is not in the project is an error. The file should have the name `mesh_file` of
the link, because the app looks for that name when it reloads.

A path can have a "=" in it. After `guid:` and `part:` the first "=" ends the part, after a name the one that a file follows.

## Is it still the same part? (2)

A part that is named by `guid:` is the same part, whatever its new shape is. A change of shape alone is never a reason to refuse it,
with two exceptions for a cut part: its cut does not meet the new part any more (`cut-piece-empty`), or nobody can tell which
body of the new file it is (`cut-body-not-found`). The only body of a file is always the part, whatever its size.
`--when-unsure skip` leaves a part that was not found alone and updates the others.

| Change | A whole part | A part that was cut |
|---|---|---|
| small, or only stretched by up to 25 percent along X, Y or Z | replaced, no warning about the shape, exit 0 | cut again, no warning about the shape, exit 0 |
| large | replaced, warning `different-part` with the sizes, exit 6 | question, exit 4, see `--when-unsure` |
| the cut does not meet the new part any more | - | refused, `cut-piece-empty`, exit 3 |
| the new file has several bodies, and it cannot be told which one is the part | - | refused, `cut-body-not-found`, exit 3 |

"Exit 0" is about the shape: a lost paint, for example, is still a warning and exit 6. How much of the surface is in another place
is in `cut-surface-changed`; for a part that was only stretched it has the level info. When a cut part changed in another
way and more than a fifth of its surface is gone, it is a warning, so such a small change ends with exit 6.

Other reasons still stop the update of a part that is named by guid:

| Stop | Exit | Why |
|---|---|---|
| moved-in-file, cut-part-moved | 4 | it was moved inside its file, see `--when-moved` |
| cut-inferred-ambiguous | 4 | an old cut can be read in several ways, see `--when-unsure` |
| cut-found-by-shape | 4 | (7) only its shape says that the part is a piece of this file, and nobody has confirmed it. Both "apply" and "skip" leave everything from this file as it is. When the project knows another part there is no question: such a part is left with a warning, and the call ends with exit 1 when it has no other |
| cut-body-replaced | 4 | (5) in a split, a body is gone and another one is new: is it the same part after a large change? See `--when-unsure`. Exit 3 in version 4 |
| split-part | 3 | a body that the app split off, without a record of it, and no old mesh file shows which body it is (before 4: always) |
| cut-body-added | 3 | only in version 3: the new file has a new body. From 4 on it is a warning, and the body is added |
| cut-body-ambiguous, cut-bodies-merged | 3 | (3) equal bodies moved and cannot be told apart, or the bodies of two parts are one now |
| cut-part, cut-record-unreadable | 3 | it is a piece, and nobody knows of which cut; for the first one give the old file with `--old-part` |
| center-unverified, old-mesh-differs | 3 | cannot prove where the old mesh was in its file, or the given old file is not the one in the project |
| cut-too-large | 3 | (7) to repeat the cuts and splits of the part takes too much work, because the mesh has very many triangles or there are very many cuts |
| nested-part | 3 | components inside of components |
| cut-piece-edited, cut-piece-ambiguous | 3 | a piece was changed in the app after the cut, or two pieces cannot be told apart |
| cut-contour-cut, cut-self-check-failed, cut-anchor-not-supported | 3 | a kind of cut that cannot be made again, and the call updates no other copy of the part. See below |
| too-large | 3 | only for new parts (`create`, `--add`): it fits on no plate. An updated part that leaves its plate is the warning `off-plate` |
| project-open | 5 | the app has the project open |

With every other way to name a part, a large change is refused, because the file may be a wrong one: `different-part`, or
`cut-another-part` for a cut. When one call names some cut parts by guid and others in another way, this strict rule
holds for all cut parts of the call.

A project can have several copies of one part, each with cuts of its own. When a cut of one copy cannot be made again and the call updates
another copy, one that was cut in a way that can or one that was never cut, the first one stays as it is with all its pieces, and the
other one is updated: exit 6, the file is written, and `cut-contour-cut`, `cut-self-check-failed` or `cut-anchor-not-supported` is a
warning, one for each copy that stays, with its pieces in `piece` and `part`. The link gets the new mesh file. With the same file again
the status is "unchanged", with the same warning and exit 6. This holds only when every cut and split of the copies was recorded when it
was made. When one was read off its pieces later (`cut-inferred-cut`, `cut-inferred-split`), nothing says which pieces are of one copy,
and the update is refused, exit 3. So it is when a cut part holds only some bodies of the file.

## Parts that were split (3)

"Split to parts" and "split to objects" in the app make a part of each separate body of a mesh. The fork records that like a cut, and
`update` treats such parts like pieces of a cut: they are in `cuts[]`, have the action cut, and need one `--part` for one of them.
Each part gets its own body of the new file.

- The body is gone: the part stays as it is, warning `cut-body-gone`. When that is so for all parts that are left, exit 3.
- The body moved while others did not: parts of one object move along, an object of its own stays on the plate. Warning `cut-body-moved`.
- The file has a new body: when the parts are in one object, it becomes a new part at the end of that object, in its place next to the
  others, with the settings of a part of the same split. Warning `cut-body-added`, and `new_parts[]` in the result (4; version 3 ends with
  exit 3). When the parts are objects of their own, the body is left out with the warning `cut-body-left-out`, once.
- (5) One body is gone and another one is new in the same update: it may be the same part after a large change. That is a question, exit 4
  with `cut-body-replaced`, also when the parts are objects of their own. There is no question when at least half of the surface, of the old
  body or of the new one, is still where it was. There is none either when the body only has another size at its place and no other new body
  overlaps that place.
  `--same-part <link>=yes:<id>` gives the old part the new shape, `no` changes nothing from this mesh file. `--when-unsure apply` is a yes
  only when that is likely for all bodies of the file: the box around each of the two bodies holds the middle of the other one. The policy
  `levels.cut-body-replaced=warn` answers this question the same way and leaves the others open. (6) `info` does so, too, and the finding
  is still a warning unless a person has said yes. To the rest only a person can say yes, there is no other way. `cut_pair_bodies=false`
  asks nothing: the old part stays, and the new body is added or left out as above. Several bodies that are gone and several that are new
  are only paired where they overlap.
- A body that was gone is in the file again: its old part gets it. (5) With another shape it counts as a new body.
- All bodies moved together: the parts stay on the plate. There is no question about it unless one of them was cut, too.

### Without a record (4)

A project that was split without a record has parts with only a name like "x.stl_2" and no source file. `inspect` shows them with `split_from`.
The old mesh file proves which body each part is, and from then on they are parts with a record. `update` takes it

- from `--old-part` or `--old-mesh`, when one of the parts is in that file as one of several bodies,
- else from the project, when it has a copy: the source file of the link, or a file with that name in `Auxiliaries/Onshape/src/`.

So a file is needed only when `split_from.by` is "name" and not "mesh", and a wrong one does no harm when the project has the right one.

One part is enough. The others of the same split get their record and their body in the same call, because the old file is gone
afterwards. Warning `cut-inferred-split` for each, once. A part that was cut after the split follows, too, when its cut can be read
off its shape, as for any old cut (`cut-inferred-cut`). A part that cannot follow stays as it is, with the warning `split-part-left`; when
that is so for all, exit 3 with `split-part`. Both have a `reason`:

| `reason` | Meaning |
|---|---|
| no-old-file | the old mesh file was not given, and the project has no copy |
| not-in-old-file | the part is no body of the old file: it is another version, or the part was changed or cut in a way that cannot be read |
| equal-bodies | the old file has several equal bodies, and nothing says which one the part is; (5) also for a piece of an old cut |

Equal bodies are told apart by their places to each other inside an object, then by the number in the name (`x.stl_2`), then by the places
of the objects. A part is `equal-bodies` when all three fail, for example when parts were renamed and their objects moved. Copies of a part
follow, too, and keep their guids. (5) Where that was needed, the result says what decided, in `matched_by`: "place" or "object-place" with the
finding `split-by-place` (info), "number" with the warning `split-by-number`. A number is wrong when somebody has given the parts each other's names.

(5) When all pieces from a mesh file stay as they are and the call updates other files, the link of that file keeps its version and the project
keeps its old mesh, also when `--link-data` says something else about it. (6) That is also so for the first link data of a project: a link that
is new to it gets the copy that the project has under the name of the mesh file as its `src_entry`.

## Options

| Option | For | Meaning |
|---|---|---|
| `--part <part>=<file>` | update | see above |
| `--mesh <file>` | update | see above |
| `--output <file>`, `--backup-dir <folder>`, `--dry-run` | strip | (3) as for `update` |
| `--mesh <file>[*n]` | create | one object per file, with n copies |
| `--old-part <part>=<file>`, `--old-mesh <file>` | update | what the part was made from. Give it only when the project has no copy (then the link has no `applied.src_entry`): a wrong one is refused with `old-mesh-differs` or `cut-part`, also when the copy in the project is right. For parts from a split the copy is used then |
| `--when-moved stay` or `follow` | update | the answer to exit code 4 about "moved"; it holds for all parts of the call |
| `--when-unsure apply` or `skip` | update | (2) the answer to exit code 4 about "unsure"; it holds for all parts of the call |
| `--same-name <link>=yes:<id>` | update | (6) a part that only has the name of a linked part is that part, with the `id` of this part from `same_name[]`; can be given for several parts. See `decision`, "unsure" |
| `--same-part <link>=yes:<replaced_id>` or `no` | update | (5) whether the new bodies in `replaced[]` are the parts whose bodies are gone. Only a person can say yes, see `decision`, "unsure"; can be given for several parts |
| `--reading <link>=<n>` | update | (3) which reading of an old cut is right, see `decision`, "unsure"; can be given for several parts |
| `--add <file>[*n]` | update | (2) a new object with n copies, on free space or on new plates; parts of the project stay where they are on their plates |
| `--one-object <name>` | create, update | (2) all files of `--mesh` (create) or `--add` (update) become parts of one object, placed to each other as in the files; no copies |
| `--output <file>` | update | write a new project and leave the original alone; must not exist |
| `--backup-dir <folder>` | update | default: `.onslicer/backups` beside the project. Projects with the same name can share a folder: with this option, a backup also has a code for the folder of its project in its name (5) |
| `--template <project>` | create | gives printer, filaments and print settings; its objects are not taken |
| `--link-data <file.json>` | create, update | a complete link.json, see below |
| `--metadata <name>=<value>` | create, update | model metadata, but not the record of the cuts, `OnslicerRecut` |
| `--auxiliary <path>=<file>` | create, update | a file for `Auxiliaries/<path>`, but not link.json, see `--link-data`. No folder or file name in the path can be empty or end with a dot or a space, and it cannot have `..` or a backslash |
| `--dry-run` | create, update | the full plan, nothing is written; same exit codes |
| `--set <name>=<value>`, `--policy <file.json>` | create, update | policy; `--set` wins |
| `--source <file>` | inspect | mesh files to compare the parts with |
| `--temp-dir <folder>` | all | where running apps keep their open projects; found automatically |
| `--parent-pid <pid>` | all | (5) the process id of the program that starts the tool: when that one is gone, the tool ends, too. On Windows it does nothing, use a job object there |
| `--json` | all | accepted, changes nothing |

`create` never overwrites a file. `update` without any mesh is allowed when it brings link data, metadata or auxiliary files.

`--add` works with and without `--part` in the same call. A file name that a part of the project already has is an error, as
in `create`. New parts keep a distance to the boxes of all others; a locked plate gets none. Pass link data that has the
new links, or their revision stays empty.

## Output of update

- `status`: written, planned, unchanged, refused, needs-decision or project-open. Unchanged (5): no entry of the project would be
  another one, so nothing is written and there is no `backup`, also with `--link-data` when all parts of the call were skipped (exit
  code 6 then). Line breaks and the order of the keys in the link data do not count
- `level`: the highest level of all findings: silent, warn, ask or refuse
- `schema`: "onslicer.update/1"; `path`; `sha256_before`
- `parts[]`: `mesh_file`; `action` (unchanged, replace, move, record, cut); `used_by[]` with `object_id`, `part`, `name`,
  `guid`; `triangles_before`, `triangles_after`; `old_center`, `old_center_from`, `new_center`, `shift`. With the action cut
  also `cut`: `volume_before`, `volume_after`, `section_overlap`, `open_edges`, and `outlines`, `holes` and `bodies`, each
  with `_before` and `_after`
  In version 2 also `size_before`, `size_after` and `fit` (null for a cut)
- `objects[]`: `object_id`, `name`, and one value per copy in `raised[]`, `world_before[]` and `world_after[]`
- `dropped_connectors[]`: connectors that no longer fit into the cut face and are removed: `object_id`, `part`, `name`,
  `guid`, `connector` (number in the cut, from 1), `sticks_out` (mm). Each piece lists its own. Dowels that are objects
  of their own stay
- `cuts[]` (2): one per file that is cut again: `link` (id or null), `mesh_file`, `parts[]` (the pieces), `reasons[]` (codes of
  the findings that make it doubtful, mostly none), `size_before` and `size_after` (the whole part, X, Y and Z), `fit` (share of
  the surface that is near the other version, 0 to 1), `stayed` (share of the old surface that is still in its place), and
  `planes[]` with `normal`, `offset_before`, `offset_after`, `range_before` and `range_after`. An offset is where the plane is
  along its normal, a range is where the part begins and ends there; all in mm, in the CAD file. What is not
  known is null. `readings[]` is empty, except when an old cut without a record can be read in several ways. Then it has these
  ways: `n` (from 1), `text` ("cut at x = 18.00 mm, part turned by 180 degrees"), `used` (`--when-unsure apply` takes this one),
  `selectable` ((3), `--reading` can take it), `planes[]` with `normal` and `offset`, `turn` (degrees between the file and the piece), `ways` (so many turns give the same
  planes), `matched` (0 to 1) and `pieces[]` (names). A cut turns nothing, so a reading is `used` when it is the only one without
  a turn. When the part was turned on the plate before it was cut, none is: nothing in the project says which one is right. There
  can be a single one with `ways` over 1: the plane is certain then, but not how the part was turned. `replaced[]` (5): parts of a split
  whose body is gone, with the new body that may be the same one: `part` (name), `guid`, `size_before`, `size_after` (X, Y and Z in mm) and `likely`.
  `replaced_id` (5): the id of this question, or null when `replaced[]` is empty
- `skipped[]` (2): the parts that were left alone because of a doubt: `link`, `mesh_file`, `reason`, `readings[]` and (5) `replaced[]`. `reason` is
  `cut-large-change`, `cut-body-not-found`, `cut-inferred-ambiguous`, or `cut-reading-undecided`: no reading is `used`. Only then
  `readings[]` has them, as in `cuts[]`. (5) Also `cut-body-replaced`; when "apply" was the answer, `replaced[]` has the bodies, as in `cuts[]`.
  (6) Also `split-part-left`: all pieces from this file stayed as they are, because nothing says which body they are, and the link keeps the
  entry that the project had. There was no question about it, the finding of that name says why. `readings[]` and `replaced[]` are empty.
  Or `same-name-other-shape`: nothing in the project belongs to the link for sure, only a part with its name does or did, and that one was
  not updated. When other parts of the link were updated, only the finding says so
  (7) Or `cut-found-by-shape`: only the shape of its parts says that they are pieces from this file; and `shared-mesh`: a part that is none of
  the link, or that only looks like a piece, has the mesh of its part. `readings[]` and `replaced[]` are empty for both
- `new_parts[]` (4): bodies that became new parts of an object: `object_id`, `part` (its position), `name`, `guid`, `next_to` (guid of the
  part whose settings it got), `mesh_entry`, `triangles`, `center`, `size`. Objects with the same split share the guid and the mesh. With link
  data the new part is in `bind.pieces` of its link
- `added[]` (2): the new objects, with the fields of `objects[]` of `create`
- `findings[]`: `code`, `level` (info, warn, ask, refuse), `text`, and details that depend on the code. Of the pairs of copies that
  overlap now (`overlap`) only the first 100 are in the list, and the text of the last one says how many more there are
- `policy`: all values that were used
- `entries`: `replaced`, `added`, `removed`; for written and planned
- `backup` (not with `--output`), `output`, `sha256_after`; for written. The last `keep_backups` backups of a project are kept
  (`policy.keep_backups` in the result, 5 by default). A backup has its name only when it is complete, and an update that fails leaves none

A run can be ended at any moment, for example by a job object on Windows or with `--parent-pid`: the project is then the old one
or the new one, never something in between, and a new one has its backup. What such a run leaves is deleted by the next one
after a day: `.<project>.<8 characters>.onslicer-tmp` beside the project, `.tmp` files among the backups, and folders
`onslicer-<4 groups of 4 characters>` for temporary files.

Positions of parts are those before the update.

### decision

Only for needs-decision. `about` says what the question is, `option` which option answers it, and `choices` has the plan for
each answer: `status`, `level`, `parts`, `objects`, `dropped_connectors`, `findings`, (2) `cuts`, `skipped` and `added`, and (4) `new_parts`.
One of them can be refused; when all are, the result is "refused" and there is no question. `parts` and `objects` of the
main output are empty then. When different parts need different answers, call `update` once for each link, never for
some parts of a link only: the link says the new revision after the first call.

There is one question at a time, "moved" first. After its answer the next call can end with 4 again, about "unsure". Give both
options then.

**`about` "moved"**, `option` "--when-moved": a part was moved as a whole inside its file, and nobody has said what that means
for the plate. (6) Also most cut parts that got thicker on both sides: the mesh looks the same as after a move with one end made longer. Not asked
about: a part that got longer at one end only, and one that was never cut, which grows to both sides of its place.

- `moved[]`: `link` (id or null), `mesh_file`, `cut`, `by` (mm, in the CAD file), `parts[]`, `stay` and `follow` (a sentence
  each about what this answer does). With `cut` false it is about a whole part: it stays on the plate, or moves on the plate
  as it did in the file. With `cut` true it is about the plane of a cut: it stays in the file, or moves along with the part
- `choices.stay` and `choices.follow`
- Given without this question, `--when-moved` also decides for a part that is like the old one in only one of the two readings:
  it is updated, also with the other answer, and `cut-section-changed` warns when the cut faces are no longer like the old ones

**`about` "unsure"** (2), `option` "--when-unsure": a part changed so much, or its old cut can be read in so many ways, that the
cut may end up in the wrong place; or (5) a body of a split is gone and another one is new, so that nobody knows whether it is the same part.
  This is a question also when one reading is likely, while the app takes that one with a warning: the tool writes into a closed
  project, where nobody sees the result before the print and there is no undo.

- `unsure[]`: the parts in doubt, with the fields of `cuts[]`; `reasons[]` is `cut-large-change`, `cut-inferred-ambiguous` or (5)
  `cut-body-replaced`, (7) `cut-older-place` or `cut-found-by-shape`, or several of them. (7) For `cut-found-by-shape` the parts that
  only their shape tells have `by` "shape" in `parts[]`, and both answers leave all parts from this file as they are. For `cut-body-replaced` see `replaced[]`: "apply" does nothing for a file where one of them is not `likely`.
  The code `cut-body-replaced` in `findings[]` is the question (level ask) or a new shape that was taken (warn). A part that was left alone has the
  code `cut-skipped` there, and `cut-body-replaced` is only its `reason`
  `size_after` is null when nothing in the new file was recognized as the part; "apply" is refused then
- `choices.apply`: the same cut on the new part, with a warning. An old cut without a `used` reading is not guessed: that part
  is left alone and is in `skipped[]`, and the others are updated. `choices.skip`: these parts stay as they are, all others are
  updated. The result has the warning `cut-skipped`. The links of skipped parts keep the entry that the project had, so that
  a new revision is not recorded for a part that does not have it. (6) All parts of such a link stay as they are, with "apply" as well as with "skip", also
  its parts in one piece, and the project keeps the mesh file that it had for the link. So the next update asks about the cut again. Version 5 and
  older gave the parts in one piece the new mesh, and the entry got its `fp` and `src_entry`
- `--reading <link>=<n>` (3) answers for one part with the `n` of one of its `readings[]`: `link` from the same entry, or its
  `mesh_file` when `link` is null. The project keeps the answer, so nobody is asked again. The result has the finding
  `cut-reading-chosen` (info). Only the pieces in `pieces[]` of that reading are decided. If others of the same part still have a
  question, there is a new one, with new numbers: then give the option again behind the first one, in the order of the questions.
  A number that is not listed, a reading that is not `selectable`, or a part without this question is an error (exit code 1). The
  other doubt, `cut-large-change`, still needs `--when-unsure`
- `--same-part <link>=yes:<replaced_id>` or `no` (5) answers for all of `replaced[]` of one part, with `link` as above, and counts
  more than `--when-unsure`. "yes" also takes bodies that are not `likely`, so it has to come from a person who has seen both sizes, never
  from a program by itself. It is only good for the question with this `replaced_id`: when the project file, the triangles of the new
  mesh or the pairs have changed since then, nothing is written, and the question comes again with a new id, also with `--when-unsure`. The
  result has the finding `cut-body-replaced` (warn) with both sizes and `answered` true. **The way back** after a wrong yes is the project from
  before: `backup` in the result is its path. Close the project in the app and copy that file over the project. An update in place keeps
  the last 5 backups (policy `keep_backups`). The app cannot undo it, and with `--output` the old project was not changed. "no" leaves all that comes from this mesh file as it is, with the
  warning `cut-skipped`; to keep the old part and get the other changes, delete it in the app, save, and update again. Both options can
  be given in one call, for the same part, too. A part without this question is an error (exit code 1)

- `--same-name <link>=yes:<id>` (6) answers for one part of `same_name[]`. An entry has that list, and `same-name-other-shape` in its
  `reasons[]`, when parts of the project only have the name of the linked part, and nothing says whether they are that part. (7) Pieces of a cut are one entry, that of the first piece. This is so after a
  reload by hand in the app, which gives the part a new guid, and also when an unrelated part has the same name. For each such part: `id`, `name`, `guid` (or null),
  `object_id`, `part`, `object_name`, `size_here`, and `size_stored`, the size of the mesh that the project keeps for the link (null when there
  is none). `bound` says whether another part that belongs to the link for sure is in the project as well; that one gets the new mesh together with
  those that have a "yes". It stays as it is, too, when a cut of the link is left alone, or when "skip" puts the question off. Without `--when-unsure` all parts of the list need a "yes" in the same call, or nothing is written and the question comes
  again. So it does for an `id` that is not in the question, also with `--when-unsure`. To name such a part with `--part` is not an answer. "yes" gives
  the part the new mesh, and it is known by its guid from now on. (7) A part with another shape beside one that has the kept mesh is no question, whether
  that part has an id of its own in the project (`guid`) or none: it is another part, stays as it is and is named in `same-name-not-linked`. There is no "no": it is wrong usage (exit code 2). A "no" can only be given in the app: open the project there,
  update the link, and answer the question.
  When a cut of the same link is left alone, a part with a "yes" stays as it is, too, but the project keeps the answer.
  (7) No answer in advance says whose a part is: with `--when-unsure apply` the question comes as without it, exit 4, and nothing is written. "skip" puts it
  off: nothing of this link is updated in this call, also not a part that belongs to it for sure, with the warning `same-name-other-shape`, and the next
  update asks again. Before 7 both left only the parts without a "yes" alone. When one part of the list has a "yes", the link knows its part: with
  "apply" and "skip" the others are other parts then, are left alone with the warning, and nobody asks about them again.
  Parts that share one mesh cannot get different answers: when only one of them has a "yes", the question comes again for the others, also
  with `--when-unsure`

## Output of create

`status` (written, planned, refused), `level`, `schema` ("onslicer.create/1"), `output`, `plates`, `objects[]` (`object_id`,
`name`, `guid`, `mesh_entry`, `triangles`, `center`, `instances[]` with `plate` and `world`), `policy`, `findings[]`, and
`sha256_after` when written.

(2) `objects[].parts[]` has `name`, `guid`, `mesh_entry`, `triangles` and `center` of each part. For an object with several parts
the same fields of the object itself are null.

## Output of strip (3)

`strip` removes what Onslicer wrote into a project, for a project that is shared: with only one piece of a cut part in it, the
whole part is still there, for later updates. What goes is everything below `Auxiliaries/Onshape/` and `Auxiliaries/.recut/`,
and the metadata of the model whose name begins with `Onslicer`. All other entries keep their bytes. The parts stay as they
are, with their names, and the app opens the project like any other. It cannot be updated from Onshape any more. None of the
removed data is read, so `strip` also helps with a project whose link data is damaged.

`status` (written, planned, unchanged, project-open), `level`, `schema` ("onslicer.strip/1"), `path`, `sha256_before`,
`removed` with `entries[]` (`name`, `size`) and `metadata[]` (names), `findings[]`, and when written `output`, `sha256_after` and
`backup` (not with `--output`). With `--output` a file is written also when there was nothing to remove.

**The backup still has everything**, and so have older backups in `.onslicer/backups`. Do not share that folder.

## Output of inspect

- `schema`: "onslicer.inspect/1"; `path`; `sha256`; `open` with `open` and `pids[]`; `metadata`
- `presets`: `printer_settings_id`, `printer_model`, `print_settings_id`, `filament_settings_id[]`, `version`; each only when
  the project has it
- `link_data`: link.json parsed and printed again, or null. A string when it is no JSON, too long,
  or has too many links or a name in a link that is too long, and then the string says so; `auxiliaries[]` with `name` and
  `size`; `has_gcode`
- `plates[]`: `index`, `name`, `instances[]`; `cut_record`: null, or `readable` and `files[]`
- `objects[]`: `id`, `position`, `name`, `cut`, `connectors[]`, `settings`, `instances[]`, `parts[]`
- `objects[].parts[]`: `index`, `id`, `type`, `name`, `guid`, `mesh`, `paint`, `source`, `settings`, `transform`, `world[]`
- `parts[].mesh`: `entry`, `id`, `users`, `vertices`, `triangles`, `hash`, `volume`, `size`, `box_center`
- `parts[].source`: `file` (the stored name, only a hint), `file_kind` (mesh, project, other, null), `stored_offset` (can be
  wrong), `computed_offset` and `computed_from` (proved with a mesh file), `link` (id or null), `cut_from`, `split_from`
  (null, or `mesh`, `by` (mesh or name), `bodies[]` from 1, `of`). (7) When a part is two or more bodies that share an edge, `bodies[]` has all
  of them and `computed_offset` is known; with several equal bodies it is null
  A renamed part that belongs to a link by its source file has the id of this link in `link`, and it is in `links[].parts[]`
- `links[]`: `id`, `mesh_file`, `state`, `by` (hash, vertices, null), `parts[]` and `pieces[]` with `object_id` and `part`, and
  `same_name[]` (5) with the same fields: parts that have the name `mesh_file` and do not belong to the link; `undecided[]` (6), the same for
  parts of which only a person can say it. An update of the link asks about them, (7) also when they are pieces of a cut. `left[]` (6), the same for pieces with an older shape, see `bind.left`

Which parts belong to a link (7): the app decides it, and this tool asks the code of the app. It goes by what the link lists in its `bind`, by the
mesh that the project keeps for it, and by the name last. A copy that was pasted or loaded again has a guid of its own, and names repeat. So:

| The part, or the pieces of one recorded cut | It |
|---|---|
| are listed in `bind`, or the record says that the listed part was cut | belong to the link |
| the name fits, and it has the mesh that the project keeps for the link | belong to the link |
| only the name fits, and a part of the first two kinds is in the project | is another part: it stays as it is and is named |
| only the name fits, and the record says that a part with another guid was cut | is another part, too |
| only the name fits, the link never listed anything, not even in `not_this`, the project keeps no mesh for it, and nothing else has the name | belong to the link: it is new |
| only the name fits, in all other cases | undecided: somebody has to say it |
| `not_this` lists it | is none of the link, whatever its name and mesh are |

The kept mesh does not decide when only a piece of a cut has it and another part or piece has no id. The name fits when the part or its source file has the name `mesh_file`, or when the record has the pieces under this name. Upper and lower case are
the same. Several whole parts of one shape count as one candidate, and so do all pieces of one cut. A part from a split that has this name with a
number counts as something else that has the name. The second of two different files with one name is `a.stl~2` in the record (`cut_from`). Its pieces
do not belong to the link of `a.stl` by the name; when they have the kept mesh, they are undecided, but left and named when the link has its part or when a whole part has the kept mesh, too.

An update leaves other parts alone, also with `--mesh`, and names each one in a finding `same-name-not-linked`. A part that only has the name gets a new
mesh only when the call names it: with `--part guid:<guid>` or `--part part:<object id>/<position>`, for a recorded cut also with `cut:<name>`, or with `--part <name>`, which stands for
every part that has this name. A part in `not_this` never gets the mesh file of this link itself. When the call is about another part that shares its mesh, the call is refused, see `shared-mesh` below. An update asks about undecided ones, see
`--same-name`. When no other part is in question, one that has the new mesh already is noted in `bind` without a question, if the link has listed a part before. The size, the turn and the mirroring that a copy got on the
plate do not count. A body or a piece without a record needs the old mesh file, see "Without a record".

`--part guid:<guid>` says which part to update, and not whose it is. An undecided part is a question then, too. Another part gets the new mesh, and the
data of a link that it does not belong to stays as it was. `--part cut:<name>` names the cut itself: all pieces with this name in the record get the
new mesh, undecided ones as well, the data of a link that they do not belong to stays as it was, and a finding `same-name-not-linked` (info) says so.
When several links know pieces with this name, the call is refused with `cut-record-shared`, because each link has a mesh for its own pieces only.
`--mesh` updates the pieces of its own link then; it is refused only when two links know pieces of the same cut. No `--part` gets past a refusal,
and no `levels.<code>` of the policy past `converted-unit` or `split-part` for one body that has the name of the whole file.

The pieces of a link can have the name of another file in the record. An update by `--mesh` asks whether they get this mesh file: `cut-record-other-file`.
After an update with this mesh file the record has them with the link, and nobody asks again.

The project has to be loaded as the app does it to find this out. For a project with links that takes about as long again as the rest of the call.
A project that the app cannot load can still be inspected. Then only the parts in `bind` are shown with their link.

`--mesh` is for solid parts, as in the app (7). A modifier or a negative part with the name is left and named, with its `type` in the finding. `--part` can name it.

A mesh file that has a link is only for the parts of that link: `--mesh` leaves a part alone that belongs to another link, or may belong
to it, although it has the name of the mesh file or of a body of it, was loaded from a file with this name, or was cut from one.
A finding `same-name-not-linked` names the part, with the id of its link in `linked_to`. When there is no other part
for the mesh file, the call ends with an error, and the error has these `findings`. A mesh file
without a link leaves such a part alone, too, and the `link` of the finding is null then. A part that the call names with `--part` gets the mesh,
whatever its link is: the data of that link then speaks of this mesh, with the `mesh_file` that it had. When parts of two links share one mesh, no call
can replace it, also not with `--part`: the finding `shared-mesh` has level refuse then, and the ids in `links`. The same happens when a part without
a link shares its mesh with a part of a link, and the call is only about the part without a link, and also when a part that only has the name of a link has this mesh, and the call does not name that part. The way out is to name that part as well, or to give it a mesh of its own in the app. A modifier with the name of the mesh file counts as a part of the link here, but not as the linked part itself. When it is about the part of the link, both get the
new mesh, the level is info, and `not_linked[]` names the parts without a link: `object_id`, `part`, `name` and `guid`. The level is info otherwise.

| `links[].state` | Meaning |
|---|---|
| applied | the project has the mesh that the link speaks of |
| differs | it has another one, for example after a reload by hand |
| unverified | the project has no copy of the mesh to compare with |
| only-pieces | only pieces of it are left, from cuts or splits |
| no-part | nothing in the project belongs to this link |
| undecided | (6) the same, but there are parts in `undecided[]` |

## link.json

`Auxiliaries/Onshape/link.json`, schema `onslicer.link/1`. Pass the complete file with `create` and `update`.

- The caller owns `schema`, `project_id`, and for each link `id`, `source`, `route`, `request_key`, `mesh_file`,
  `applied.sig`, `applied.sig16`, `applied.mid`, `applied.exported_at`, `history`, and all fields unknown to the tool.
- The tool fills in `applied.fp`, `applied.cad_center`, `applied.src_entry` and `bind`, for the links whose mesh is part of
  the call, and `applied.applied_at` and `applied.by` when they are missing. A link that is written without its mesh has no
  bound part, and its first update goes by the name of the part: so add a new link only together with its mesh.
- A project from an older app has parts without a guid. When `update` writes the entry of a link, each whole part of that link
  gets one, in the project and in `bind.guids`, so that the next update knows it by more than its name. The output has the
  guids from before the update: `inspect` shows the new ones. A part that was renamed and still has `mesh_file` as its
  source file is such a part, too. This is also done when the mesh file of the link changes nothing and the call has other data,
  such as `--link-data`, even when the project has all of that data already: the first such call then writes the project.
  A program that keeps its own copy of link.json has to read it again after every update: an old copy that is passed with its
  `bind` does not have the new guids, and the link goes by the name of the part again. Pieces of a cut and parts without a link do not get one this way.
- A project has one mesh file for each link, the one that the present shape was made from: `Auxiliaries/Onshape/src/<link id>.stl`,
  named by `applied.src_entry`. An update replaces it and removes the files in that folder that no link names. Files of parts
  without a link stay, under the name of the mesh file. So does a file with the name or the source file of a linked part, until
  the link of that part is updated: it can be the one with the present shape, and the tool looks there, too, when the file of the
  link has another mesh. `Auxiliaries/.recut/` has the solids that recorded cuts were made
  from, also one for each part, and an update removes the older ones. Another mesh that `--auxiliary` puts in the place of one
  counts as missing. An entry that is passed without `src_entry` keeps the one that the
  project has.
- (6) An entry that is passed without `bind` keeps all of it, and one whose `bind` lacks a field, other than `guids`, `pieces` and `object_names`,
  keeps that field as the project has it, also one that is unknown to the tool.
- `bind.left` (6): `guid` and `name` of pieces that an update left as they were while the link got the new mesh file, see the finding
  `split-part-left`. Every update of the link writes the list again; there is none when nothing is left. A piece can be gone since then, or cut or split
  again: `links[].left[]` of `inspect` only has those that still count. A left piece that is cut in the app gets new guids: the next
  update puts its halves on the list. A program should tell the user as long as there are any
- `project_id` is copied to the model metadata `OnslicerProjectId`.
- When a mesh changes and no link data is passed, the revision fields of its link become null.
- Two links with the same `id` or the same `mesh_file` (ignoring case) are an error, and so is a newer schema.

`tests/onslicer/project/tri_set/` has mesh files with their fingerprints, for other implementations of `applied.fp.cad`.

## Known limits

- An open project is found by what the app writes down after it has read the file. A project that the app is still loading
  is not seen as open.
- On Windows, finding open projects has not been tried with a running app yet.
- On Windows, paths over 259 characters do not work: exit code 1, and nothing is changed. The names that an update writes are
  longer than the one of the project: 19 characters more for a temporary file beside it, and 38 for the backup below
  `.onslicer`. With a project path of more than 221 characters, give a short folder as `--backup-dir`; with more than 240, move
  the project. The error says which path it is.
- On Windows 10 before version 1903, the path of the folder for temporary files (`TMP`) must not have characters that the code
  page of the PC lacks. Otherwise the call ends with exit code 1 and says so, and nothing is changed. Newer versions take all
  characters. The path of the project has no such limit.
- A project that another program than Bambu Studio holds open: on Windows an update can end with exit code 1 then, and the
  project stays as it was. Exit code 5 only means "open in Bambu Studio".
- When a cut was made before there was a record of cuts, its connectors are read off the pieces. A connector that does not
  stand on the cut face any more, because somebody moved it, is not found there and stays. The finding
  `connectors-unchecked` says so.
- A move of a part inside its file by less than about half a millimeter can be taken for a change of its shape. Nobody is asked
  then: a whole part moves on the plate as it did in the file, and the plane of a cut stays where it is in the file.
- Data that no real project has is refused, as a project can come from anybody. The call ends with exit code 1, a message that
  names the entry, and nothing is written. This holds for `update`, `strip` and `create` (the template); `inspect` does it for
  the number of entries, the models and what else it cannot work without (`model_settings.config`, `cut_information.xml`, the
  `.rels`). It shows the project otherwise: without `presets` when `project_settings.config` is too long or nested too deeply, but it
  does not say why, and with a message in `link_data` when link.json is too long, or has too many links or a name that is too long.
  - XML and JSON can have 64 levels. This counts for the entries below `Metadata/`, the models with their meshes, and the `.rels`.
  - An entry below `Metadata/` and a `.rels` can have 16 MB, all of them together 64 MB, and there can be 1000 of them. Pictures
    and G-code do not count. The archive can have 10000 entries of any kind. What is below `Auxiliaries/` does not count
    either, but link.json can have 16 MB, too, and 10000 links; `strip` does not read it, and neither does
    `create` in the template. The 16 MB also count for link.json as the tool
    writes it, with a line for each value.
  - A mesh file that the project keeps below `Auxiliaries/Onshape/src/` can have 2 GB, and all of them together 4 GB. This counts
    for `inspect` and `update` when they have to read one of them.
  - A model can have 2 GB, and all models together 4 GB. In each model that is used, 16 MB and 1000000 elements can be
    outside of the meshes. The `<metadata>` of the main model can have 16 MB together, and there a `<mesh>` counts, too. The path
    of a component has to end in `.model`.
  - XML has to start with `<`, after spaces or one UTF-8 mark. In front of the first element and behind it there can only be
    comments, spaces and `<?...?>`, and in an entry that the tool reads itself this element has to be the right one, such as
    `<config>` in `model_settings.config`.
    This counts for a call that has to read the entry: `strip` hands on `layer_config_ranges.xml` with a second element as it
    is, and `update` refuses it when the height of an object changes.
  - XML and JSON have to be valid UTF-8 without a zero byte. One wrong byte is enough to refuse a project, also with `strip`. An
    XML declaration has to be at the start and cannot name another encoding, and XML cannot have a DOCTYPE. The other text files
    below `Metadata/`, such as `layer_heights_profile.txt`, only have the limit for their length. In `brim_ear_points.txt` each
    ear needs all of its values, too: 5 in version 1, and 4 in version 0 or without a version, with one space between two of
    them. Another version is refused, and so is a line with a second `|`, or one that does not begin with `object_id=`, the
    number of an object from 1 without a 0 in front and with at most 9 digits, and `|`. Each line with a `|` is looked at, also
    one that is about no object of the project. Lines can end with CR LF.
  - Text in a `.config` or `.json` that starts with another ASCII character than `<`, `{` or `[` is not looked into. Only its
    length is limited. One that starts with `{` or `[` cannot close more of them than it opens. `model_settings.config` is
    always XML.
  - A project can have 10000 objects, 10000 copies of them on the plates, and 10000 components, each one counted where it is
    used. All copies together can have 100000 parts. `model_settings.config` can have 10000 parts and 100000 rows. A project made
    for it can still keep `inspect` and the other commands busy for a long time.
  - The name of an object can have 1024 bytes, because it is said again for each copy, and so can the name of a part, which is
    said again for each connector of its cut. An object or a part with a longer name can be renamed in the app. The same limit
    holds for the `uuid` of a part, which `new_parts[].next_to` has for each new part next to it, and for the `id`, the
    `mesh_file` and the `src_entry` of a link. In the record of the cuts it holds for the names of mesh files and objects and
    for the uuids of parts, and all cuts together can have 10000 connectors there. (7) A record above these limits is one that cannot
    be read: `update` is refused with `cut-record-unreadable`, and `inspect` says `readable` false. Only for the name of an object it is an
    error as for the others. For a link or the record the message names the link data or the record, not the entry. `strip` and `create` do not read these two. When a call is about a part of a cut
    or a split, `update` loads the project and looks at the names again. For one that is too long only there, the message names no
    entry. `inspect` shows a project with a longer name in a link, but with an empty `links[]` and the message in `link_data`. A
    call that would write a longer name with `--one-object` is refused in the same way, and nothing is written. (7) A new part from a
    split gets the beginning of a long name.
  - Paint can split a triangle into 64 levels. This is looked at when paint is kept on a part or on a piece of a cut that
    changes; with `--set paint=drop` it gets its new mesh without it. Paint on parts that an update does not change is not looked
    at, and neither is the new paint.
  - `inspect` and `update` look whether a part has the shape of one of its mesh files. A project whose meshes are too
    many, too large or too dense for that is refused with an error (exit code 1), and nothing is written. The search for a part
    among the bodies of a file with several counts, too, and so does finding the place in the new mesh file for each part that an
    update has a new mesh for.
- When somebody has said in the app that a part is not the one of a link (`bind.not_this`), an update leaves it as it is and says so in
  `same-name-not-linked`. The tool cannot take this answer back yet.
- The tool has no "no" for a part with the name of a link. When one part has the mesh that the project keeps and another one lost its guid and has
  another shape, the question about the second one holds back the first one, too. "yes" writes both, "skip" writes none. Only an answer in the app
  ends it when the second one is another part.
- A part that is found only by its shape is not updated yet, and the tool says so (`cut-found-by-shape`). The app asks about it.
- `--add` looks at the boxes of the parts only. It does not leave room for a prime tower, or the larger distance that
  printing by object needs. There can be 36 plates at most.

## Findings to handle by code

| Code | Meaning |
|---|---|
| split-part | the part is one body that the app split off from its file, and nobody knows which one; the field `reason` says why, see "Without a record" |
| cut-inferred-split | (4) the split was not recorded, and the old mesh file has shown which body the part is; once |
| cut-body-added | a new body is a new part now, see `new_parts`; the text names it and its object |
| same-name-not-linked | (7) also: it was answered before that a part, a body or a piece is not the one from this mesh file (`bind.not_this`), whatever its name and shape are. (5) A part has the name of a link of this call, but another shape, or nothing is left to compare it with, and it stays as it is: `object_id`, `part`, `name`, `guid`, `link`; for a part that belongs or may belong to another link, and only then, also `linked_to`: the id of that link; `link` is null when the mesh file has none |
| same-name-other-shape | (6) nobody has said whether a part with the name of a link of this call is its part: the question (level ask), or it was left as it is (warn); the fields of `same_name[]` without `id`, and `link` |
| split-part-left | such a part is in the project, its body is not known, and it stays as it is; `reason` as in split-part, or (6) `not-named`: the call named other parts of the same link only. When the link gets the new mesh file, it keeps a note of the part: `bind.left` |
| cut-part | a piece of a cut that is not known; give the file that was cut with `--old-part` |
| different-part | the part changed a lot (`size_before`, `size_after`, `fit`); a warning for a part that is named by guid, else refused |
| center-unverified | cannot prove where the old mesh was in its file; give it with `--old-part` |
| paint-dropped | paint on the part is lost |
| moved-in-file, cut-part-moved | see `decision` |
| cut-reading-chosen | (3) somebody has said how the old cut is to be read, now or in an earlier update |
| cut-large-change, cut-inferred-ambiguous | (2) see `decision`, "unsure" |
| shared-mesh | several parts have one mesh, see "Which parts belong to a link". (7) A warning with `link` (or null) and `other`: `other` is a part of which it was answered before that it is not the one of the link, or of which only the shape says that it is a piece. It must not get the new mesh, so the link is left, with all of its parts |
| cut-found-by-shape | (7) a part has the shape of a piece of `file`, but the project does not know it as one, and it stays as it is; one for each part, `piece` is the name of its object and `part` its own when the object has several. A question (level ask), see `decision`, "unsure", when no part of the project is known to a link or to the record. Else a warning: the other parts of the call are updated, and the link is in `skipped[]` when it has no other part. No answer and no level of the policy updates such a part |
| cut-record-full | (7) the record of the cuts in this project has no room for the new states of the pieces; always refused, exit 3. The app can leave out older states then, this tool does not |
| cut-too-large | (7) to repeat the cuts and splits of the part takes too much work, or a mesh file has too many triangles at one edge; always refused |
| cut-older-place | (7) see `decision`, "unsure": the project does not say where the part was in its file, and the parts of its object are arranged as in an older version of the file. `from`: where the middle of the part was in the file then, in mm. `to`: where it is in the newest version loaded into this project; the new file of this update may move it again. "apply" moves the part, "skip" leaves it. Once for all copies of a part |
| cut-body-replaced | (5) the part got a new body that may be another part: `size_before`, `size_after`, `likely`, and `answered`: true when a person has said so with `--same-part` |
| split-by-number, split-by-place | (5) several bodies of the old file are equal; `matched_by` says what told which one the part is |
| cut-skipped | (2) see `skipped` |
| cut-record-shared | (7) parts of more than one link were cut from files that have the same name in the record of the cuts; always refused: `file` (the name in the record) and `links` (the ids). Also for a piece without a record that is from another file than the recorded pieces with the name of its mesh file, and then with `object_id`, `part` and `name` |
| converted-unit | (7) the part was converted from another unit, so its mesh cannot be replaced; always refused |
| cut-record-other-file | (7) the pieces are recorded as pieces of another mesh file (`file`), and nobody has said yet that they get this one (`mesh_file`); `--when-unsure` answers it, and so does a call that names the pieces or the cut |
| cut-another-part | like different-part, for a cut whose part is not named by guid |
| cut-piece-empty | the cut does not meet the new part any more |
| cut-body-not-found | (2) the new file has several bodies, and it cannot be told which one is the part |
| plates-moved | (2) a new plate changed the grid of plates, and everything moved along with its plate |
| loose-object | (2) an object that was on no plate is on a new one now, because the new plate is where it was |
| settings-incomplete | (2) the project, or the template, lacks print settings that a complete project has (`missing[]`) |
| too-large | a new part does not fit on any plate |
| cut-connector-sticks-out | see `dropped_connectors` |
| cut-surface-changed | share of the surface that is in another place (`value`); info for a part that was only stretched, else a warning |
| connectors-unchecked | the cut was worked out from its pieces, and nobody checked whether all connectors still fit; they stay |

Codes that begin with `cut-` and are not in this table are reasons of the re-cut engine (`Recut::to_string`). A dry run
lists all codes with their levels in `policy.levels`.
