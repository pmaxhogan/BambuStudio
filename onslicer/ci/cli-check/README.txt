onslicer-cli on a real Windows PC: what to copy, what to run, what the lines mean
==================================================================================

COPY
The whole artifact onslicer-cli-windows-x64 to %TEMP%\onslicer-cli-check on the PC. It contains this folder and, in its subfolder cli, the program
with its DLLs. Do not add the Visual C++ runtime: whether the PC has it is one of the questions.

RUN (no window, no questions; a minute or so, at most 3 minutes for each call of the program)
  A. only synthetic files
       "%TEMP%\onslicer-cli-check\check.cmd"
  B. the same, and real projects are read
       "%TEMP%\onslicer-cli-check\check.cmd" -Projects "C:\folder with projects" -Max 20
From PowerShell:  & "$env:TEMP\onslicer-cli-check\check.cmd" -Projects "C:\folder with projects" -Max 20
No backslash at the end of the folder. Exit code 0: no line says FAIL. Exit code 1: at least one does.
The first run of A may only find mistakes of the script, see the end. A first. B only if A has no FAIL in lines 1 to 8.
Afterwards delete %TEMP%\onslicer-cli-check. The script deletes only its own test folder.

WHAT IT TOUCHES
It writes only into a new folder %TEMP%\onslicer-check-<8 characters> and deletes it at the end. The temporary files of the program go there too.
Real projects: only "inspect", which has no way to write a project, and "strip" with --dry-run, which writes nothing. The script compares sha256 and
the time of the last change of each file before and after. Files that are only in the cloud (OneDrive) are left out, because to read them would
download them. Linked folders are left out.
The folder of running apps in %TEMP% is read, to see whether a project is open there. No settings are changed, nothing is installed.

PRIVACY
About real projects it prints counts, exit codes, reasons from a fixed list and the slowest time. No names, no paths, no text from a project.
Folders of the PC are shown as <dir> in messages about the synthetic files. All output can be pasted back as it is.

LINES           EXPECTED                                        A FAILURE IS
INFO at the top Windows build, six runtime DLLs with versions   a runtime DLL "missing", or older than 14.52 (what our build tools have): not
                                                                counted as FAIL, but then the app may not start or may crash on this PC
1               exit 0, contract 6                              anything else. -1073741515 = a DLL is missing, -1073741511 = a DLL
                                                                is too old, -1073741795 = the processor lacks
                                                                an instruction, -1073741819 = crash. The rest is left out then
2 to 4          exit 0; right counts, size, id of the new part  anything else
5               exit 0, "planned"; project unchanged,           any change on the disk
                nothing new beside it
6 to 8          exit 0; backup = old project, sha256_after      anything else
                right; the second time "unchanged"
9               exit 4, project unchanged                       another code or a changed project
10              exit 6, "written"                               anything else. This is the line that runs the geometry code
11 to 14        exit 0, 0, 0, 6 with a space, an accent and     anything else; if only these fail, it is about the encoding of paths
                a Chinese character in all paths
15              exit 1, project unchanged, an error in JSON     exit 0 or 6 would be good news and is still shown as FAIL: worth a report. A crash, or
                (paths over 260 characters: NOT supported)      no JSON, is a real failure. "left out" is fine: PowerShell could not make the path
16              exit 1, project unchanged. The project has      a changed project or files left beside it
                about 227 characters, its backup over 260
17              exit 6: with a short --backup-dir it works      anything else
18              exit 1, old project byte for byte               a changed project. NOT exit 5: that code only means "open in Bambu Studio"
19              exit 6 with the complete new project, or        any mix of both. Which of the two is a property of Windows and not known yet
                exit 1 with the old one
20              exit 1 (it cannot even be read)                 a changed project
21              exit 6 after the file was closed                anything else
22              exit 5, project unchanged (made-up open app)    anything else: then an open project would be overwritten
23              exit 6: the app has crashed or ended            exit 5: then a crash of the app would block updates for good
24              inspect: exit 0 or 1, strip: 0, 1, 5 or 6;      any other code (a crash), a changed file, no project with 0, or a project
                                                                that is refused for its data: any exit 1 but those for files that are not
                                                                Bambu Studio projects or are damaged; see the reasons
24, 0 read      -                                               "0 found" with "N linked folders left out": OneDrive folders look like links to
                                                                this script. Then pass a folder that is not in OneDrive
"not checked"   -                                               a real project could not be read by the script itself (in use, no rights). Not
                                                                the program; the type of the error is shown, not the file
25              nothing left in %TEMP%                          leftovers
"exit timeout"  -                                               always a failure (over 180 s)

After 18 and 20 a backup stays in .onslicer\backups beside the project if the program got that far. That is by design: it is made before the replacing.

WHAT TO REPORT, word for word
- all INFO lines (runtime versions, Windows build, what 15, 18, 19 and 20 say, the counts under 24)
- all FAIL lines with the two lines below each
- the RESULT line and the exit code of check.cmd
PASS lines are not needed, except 6, 10 and 14, for the times.

ONE MORE, if Bambu Studio happens to be running there with a saved project of that folder open: "seen as open in the app" should be 1 or more in
run B. Finding open projects was never tried with a running app on Windows. Do not start the app for this.

TESTED
The CI job for Windows runs A on every build, before it packs the artifact. A runner is not a PC: it has the Visual C++ runtime, and long paths may be
switched on there, which changes 15 to 17. The INFO line LongPathsEnabled tells.
If the script itself stops, it says in which line, and that is a mistake of the script and not one of the program.
