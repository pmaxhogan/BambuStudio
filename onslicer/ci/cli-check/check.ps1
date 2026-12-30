# Checks onslicer-cli.exe on a real Windows PC. For Windows PowerShell 5.1, without a window or questions.
#   check.cmd                         only the synthetic files of this folder
#   check.cmd -Projects <folder>      also reads real projects below this folder, and prints only counts about them
# Writes only into a new folder below %TEMP%, which it deletes at the end. Exit code 0: no line says FAIL.
param([string]$Projects = "", [int]$Max = 20, [string]$Cli = "", [int]$Timeout = 180)

$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
$OnWindows = [IO.Path]::DirectorySeparatorChar -eq '\'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $Cli) { $Cli = Join-Path (Join-Path $here "cli") "onslicer-cli.exe" }
$realTemp = [IO.Path]::GetTempPath().TrimEnd('\', '/')
$root = Join-Path $realTemp ("onslicer-check-" + [Guid]::NewGuid().ToString("N").Substring(0, 8))
$childTemp = Join-Path $root "tmp"
$utf8 = New-Object Text.UTF8Encoding($false)
$script:pass = 0; $script:fail = 0; $script:private = $false; $script:table = New-Object Collections.ArrayList

# Only for paths that need it: it is not certain that .NET takes this form in Windows PowerShell 5.1.
function Long([string]$path) { if ($OnWindows -and $path.Length -ge 248) { "\\?\" + $path } else { $path } }
function Clean([string]$text) {   # no folders of this PC in the output
    foreach ($p in @($root, $here, $realTemp, $env:USERPROFILE)) {
        if ($p) { $text = $text.Replace($p.Replace('\', '\\'), "<dir>").Replace($p, "<dir>") }
    }
    $text = ($text -replace '\s+', ' ').Trim()
    if ($text.Length -gt 600) { $text = $text.Substring(0, 600) + " ..." }
    $text -replace '[^\x20-\x7e]', '?'
}
function Hash([string]$path) {
    $share = [IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete
    $stream = New-Object IO.FileStream((Long $path), [IO.FileMode]::Open, [IO.FileAccess]::Read, $share)
    $sha = [Security.Cryptography.SHA256]::Create()
    try { ([BitConverter]::ToString($sha.ComputeHash($stream)) -replace '-', '').ToLower() } finally { $stream.Dispose(); $sha.Dispose() }
}
function Run([string[]]$list) {
    $info = New-Object Diagnostics.ProcessStartInfo
    $info.FileName = $Cli
    $info.Arguments = ($list | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $info.WorkingDirectory = $root
    $info.UseShellExecute = $false; $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true; $info.RedirectStandardError = $true
    $info.StandardOutputEncoding = $utf8; $info.StandardErrorEncoding = $utf8
    foreach ($name in "TEMP", "TMP", "TMPDIR") { $info.EnvironmentVariables[$name] = $childTemp }
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $p = [Diagnostics.Process]::Start($info)
    $out = $p.StandardOutput.ReadToEndAsync(); $err = $p.StandardError.ReadToEndAsync()
    $done = $p.WaitForExit($Timeout * 1000)
    if (-not $done) { $p.Kill() }
    $p.WaitForExit()
    $json = $null
    try { $json = $out.Result | ConvertFrom-Json } catch { }
    $code = $p.ExitCode
    if (-not $done) { $code = "timeout" }
    New-Object PSObject -Property @{ code = $code; text = $out.Result; err = $err.Result; json = $json; sec = $clock.Elapsed.TotalSeconds }
}
# One line per check. $facts: name -> true or false, all of them must be true.
function Report([string]$name, $run, $codes, $facts) {
    $bad = @()
    if ($run -and (@($codes) -notcontains $run.code)) { $bad += "exit code" }
    foreach ($k in $facts.Keys) { if (-not $facts[$k]) { $bad += $k } }
    $line = $name
    if ($run) { $line += (": exit {0}, expected {1}, {2:0.0} s" -f $run.code, (@($codes) -join " or "), $run.sec) }
    if ($bad.Count) {
        $script:fail++; [void]$script:table.Add("FAIL " + $name + ": " + ($bad -join "; "))
        "FAIL " + $line
        "     wrong: " + ($bad -join "; ")
        if ($run) { "     output: " + (Clean ($run.text + " " + $run.err)) }
        if ([IO.Directory]::Exists($childTemp)) { EmptyTemp }   # each check tells about its own files only
    } else { $script:pass++; [void]$script:table.Add("PASS " + $name); "PASS " + $line }
}
# Checks that belong together. An error in the script itself ends only them. $numbers: the checks that must have a result.
function Section([int[]]$numbers, [scriptblock]$checks) {
    $temp = $script:childTemp
    try { . $checks } catch {
        $e = $_
        $why = $e.Exception.GetType().Name
        if (-not $script:private) { $why += ": " + (Clean ([string]$e.Exception.Message)) }   # a message can have the name of a file in it
        "     the script stopped in line " + $e.InvocationInfo.ScriptLineNumber + ": " + $why
    }
    $script:childTemp = $temp
    foreach ($n in $numbers) {
        if (-not @($script:table | Where-Object { $_ -match ("^[A-Z]+ " + $n + " ") }).Count) { $script:fail++; [void]$script:table.Add("FAIL $n was not reached"); "FAIL $n was not reached" }
    }
}
function Skip([string]$name) { [void]$script:table.Add("SKIP " + $name); Info ("$name (left out)") }
function Info([string]$text) { "INFO " + $text }
function EmptyTemp { foreach ($e in [IO.Directory]::GetDirectories($childTemp)) { [IO.Directory]::Delete($e, $true) }; foreach ($e in [IO.Directory]::GetFiles($childTemp)) { [IO.File]::Delete($e) } }
function NoLeftovers { @([IO.Directory]::GetFileSystemEntries($childTemp)).Count -eq 0 }
function TempFilesBeside([string]$path) { @([IO.Directory]::GetFiles((Long (Split-Path -Parent $path))) | Where-Object { $_ -like "*onslicer-tmp*" }).Count }
function NewFolder([string]$name) { $p = Join-Path $root $name; [void][IO.Directory]::CreateDirectory((Long $p)); $p }
function CopyTo([string]$from, [string]$to) { [IO.File]::Copy($from, (Long $to), $true); $to }

function Checks {
    $sample = Join-Path $here "sample"; $changed = Join-Path $here "changed"
    $sampleProject = Join-Path $sample "sample.3mf"; $cutProject = Join-Path $sample "cut.3mf"
    $bracket = Join-Path $sample "bracket.stl"; $newBracket = Join-Path $changed "bracket.stl"; $newPart = Join-Path $changed "part.stl"

    # ---- The PC
    if ($OnWindows) {
        $v = Get-ItemProperty "HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion"
        $long = (Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Control\FileSystem" -ErrorAction SilentlyContinue).LongPathsEnabled
        Info ("Windows build {0}.{1}, PowerShell {2}, ANSI code page {3}, LongPathsEnabled {4}" -f $v.CurrentBuild, $v.UBR, $PSVersionTable.PSVersion, [Text.Encoding]::Default.CodePage, $long)
        foreach ($dll in "msvcp140", "vcruntime140", "vcruntime140_1", "concrt140", "msvcp140_atomic_wait", "msvcp140_codecvt_ids") {
            $file = Join-Path ([Environment]::SystemDirectory) ($dll + ".dll")
            if (Test-Path -LiteralPath $file) { $i = (Get-Item -LiteralPath $file).VersionInfo; Info ("{0}.dll {1}.{2}.{3}" -f $dll, $i.FileMajorPart, $i.FileMinorPart, $i.FileBuildPart) } else { Info ($dll + ".dll missing") }
        }
        $own = @(Get-ChildItem -LiteralPath (Split-Path -Parent $Cli) -Filter *.dll)
        Info ("{0} DLLs beside the program, {1} of them from the Visual C++ runtime" -f $own.Count, @($own | Where-Object { $_.Name -match '^(msvcp|vcruntime|concrt)' }).Count)
    }
    Info ("sha256 of the program " + (Hash $Cli))

    # ---- 1 to 6: the basics
    $r = Run @("--version")
    Report "1 version" $r 0 @{ "contract 7" = ($r.json.contract -eq 7) }
    if ($r.code -ne 0) { Info "the program does not start, all other checks are left out"; return }

    Section (2..8) {
    $r = Run @("inspect", $sampleProject)
    Report "2 inspect the sample" $r 0 @{ "2 objects" = (@($r.json.objects).Count -eq 2); "2 links" = (@($r.json.links).Count -eq 2); "sha256" = ($r.json.sha256 -eq (Hash $sampleProject)) }

    $dir = NewFolder "basic"; $project = Join-Path $dir "new.3mf"
    $r = Run @("create", $project, "--template", $sampleProject, "--mesh", ($bracket + "*2"))
    Report "3 create with two copies" $r 0 @{ "written" = ($r.json.status -eq "written"); "file is there" = (Test-Path -LiteralPath $project); "no temporary files" = (NoLeftovers) }
    $r = Run @("inspect", $project)
    $o = @($r.json.objects)
    Report "4 inspect the new project" $r 0 @{ "1 object" = ($o.Count -eq 1); "2 copies" = (@($o[0].instances).Count -eq 2); "part has an id" = ($o[0].parts[0].guid -match '^[0-9a-f]{8}-'); "height 10" = ([Math]::Abs($o[0].parts[0].mesh.size[2] - 10) -lt 0.001) }

    $before = Hash $project
    $r = Run @("update", $project, "--mesh", $newBracket, "--dry-run")
    Report "5 update, dry run" $r 0 @{ "planned" = ($r.json.status -eq "planned"); "project unchanged" = ((Hash $project) -eq $before); "only the project in the folder" = (@([IO.Directory]::GetFileSystemEntries($dir)).Count -eq 1) }
    $r = Run @("update", $project, "--mesh", $newBracket)
    $facts = @{ "written" = ($r.json.status -eq "written"); "sha256_after is right" = ($r.json.sha256_after -eq (Hash $project)); "backup is the old project" = $false; "no temporary files" = ((NoLeftovers) -and (TempFilesBeside $project) -eq 0) }
    if ($r.json.backup) { $facts["backup is the old project"] = ((Hash $r.json.backup) -eq $before) }
    Report "6 update" $r 0 $facts
    $r = Run @("inspect", $project)
    $o = @($r.json.objects)
    Report "7 inspect after the update" $r 0 @{ "height 12" = ([Math]::Abs($o[0].parts[0].mesh.size[2] - 12) -lt 0.001); "still 2 copies" = (@($o[0].instances).Count -eq 2) }
    $before = Hash $project
    $r = Run @("update", $project, "--mesh", $newBracket)
    Report "8 same update again" $r 0 @{ "unchanged" = ($r.json.status -eq "unchanged"); "project unchanged" = ((Hash $project) -eq $before) }

    }

    # ---- 9, 10: a part that was cut. This runs the most code: it cuts the new mesh again.
    Section (9, 10) {
    $project = CopyTo $cutProject (Join-Path (NewFolder "cut") "cut.3mf"); $before = Hash $project
    $r = Run @("update", $project, "--mesh", $newPart)
    Report "9 cut part that moved: question" $r 4 @{ "needs-decision" = ($r.json.status -eq "needs-decision"); "project unchanged" = ((Hash $project) -eq $before) }
    $r = Run @("update", $project, "--mesh", $newPart, "--when-moved", "stay")
    Report "10 cut part, with the answer" $r 6 @{ "written" = ($r.json.status -eq "written"); "was cut again" = (@($r.json.parts)[0].action -eq "cut"); "sha256_after is right" = ($r.json.sha256_after -eq (Hash $project)); "no temporary files" = (NoLeftovers) }

    }

    # ---- 11 to 14: space, e with accent (in most code pages), a Chinese character (in few) and an emoji (in none) in every path
    Section (11..14) {
    $odd = "caf" + [char]0xe9 + " " + [char]0x4e2d + " " + [char]::ConvertFromUtf32(0x1f600) + " x"
    $dir = NewFolder $odd; $project = Join-Path $dir ($odd + ".3mf")
    $mesh = CopyTo $bracket (Join-Path $dir ($odd + ".stl"))
    $script:childTemp = Join-Path $dir "tmp"; [void][IO.Directory]::CreateDirectory($script:childTemp)
    $r = Run @("create", $project, "--template", $sampleProject, "--mesh", $mesh)
    Report "11 create, space and non-ASCII" $r 0 @{ "file is there" = (Test-Path -LiteralPath $project); "no temporary files" = (NoLeftovers) }
    $project = CopyTo $sampleProject (Join-Path $dir ("old " + $odd + ".3mf"))   # not the one of 11, that can be missing
    $r = Run @("update", $project, "--mesh", $newBracket)
    Report "12 update, space and non-ASCII" $r 0 @{ "written" = ($r.json.status -eq "written"); "path comes back right" = ($r.json.output -and (Test-Path -LiteralPath $r.json.output)); "backup is there" = ($r.json.backup -and (Test-Path -LiteralPath $r.json.backup)) }
    $r = Run @("inspect", $project)
    Report "13 inspect, space and non-ASCII" $r 0 @{ "2 objects" = (@($r.json.objects).Count -eq 2); "path comes back right" = ($r.json.path -ceq $project) }
    $project = CopyTo $cutProject (Join-Path $dir ("cut " + $odd + ".3mf"))
    $r = Run @("update", $project, "--mesh", $newPart, "--when-moved", "stay")
    Report "14 cut part, space and non-ASCII" $r 6 @{ "written" = ($r.json.status -eq "written"); "no temporary files" = (NoLeftovers) }
    }

    # ---- 15 to 17: long paths. Not supported: the program must say so and leave everything alone.
    Section (15..17) {
    $dir = Join-Path $root "long"
    while ($dir.Length -lt 270) { $dir = Join-Path $dir ("d" * 40) }
    $project = Join-Path $dir "cut.3mf"; $before = ""
    try { [void][IO.Directory]::CreateDirectory((Long $dir)); [void](CopyTo $cutProject $project); $before = Hash $project } catch { Skip ("15 path that is too long, this PowerShell cannot make one: " + (Clean ([string]$_.Exception.Message))) }
    if ($before) {
        $r = Run @("update", $project, "--mesh", $newPart, "--when-moved", "stay", "--dry-run")
        Report ("15 path of {0} characters" -f $project.Length) $r $(if ($OnWindows) { 1 } else { 6 }) @{ "project unchanged" = ((Hash $project) -eq $before); "says what is wrong" = ($r.json -ne $null) }
        if ($OnWindows) { Info ("   it says: " + (Clean ([string]$r.json.error))) }
    }
    # The project is within the limit, but the name of its backup, some 45 characters longer, is not.
    $dir = Join-Path $root "near"
    while ($dir.Length + 9 -lt 190) { $dir = Join-Path $dir ("n" * 20) }
    if ($dir.Length + 9 -lt 228) { $dir = Join-Path $dir ("n" * (228 - $dir.Length - 9)) }
    [void][IO.Directory]::CreateDirectory((Long $dir))
    $project = CopyTo $cutProject (Join-Path $dir "cut.3mf"); $before = Hash $project
    if ($OnWindows) {
        $r = Run @("update", $project, "--mesh", $newPart, "--when-moved", "stay")
        Report ("16 path of {0} characters" -f $project.Length) $r 1 @{ "project unchanged" = ((Hash $project) -eq $before); "no temporary files" = ((NoLeftovers) -and (TempFilesBeside $project) -eq 0) }
    } else { Skip "16 only on Windows" }
    $r = Run @("update", $project, "--mesh", $newPart, "--when-moved", "stay", "--backup-dir", (NewFolder "backups"))
    Report "17 the same with a short --backup-dir" $r 6 @{ "written" = ($r.json.status -eq "written") }

    }

    # ---- 18 to 23: somebody else has the project open
    Section (18..21) {
    $cases = @(
        @{ name = "18 held open, others may only read"; share = [IO.FileShare]::Read; codes = @(1) },
        @{ name = "19 held open, others may do anything"; share = ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete); codes = @(1, 6) },
        @{ name = "20 held open, others may do nothing"; share = [IO.FileShare]::None; codes = @(1) })
    if (-not $OnWindows) { foreach ($n in 18..21) { Skip "$n only on Windows" } } else {
        foreach ($c in $cases) {
            $dir = NewFolder ("held" + $c.name.Substring(0, 2)); $project = CopyTo $cutProject (Join-Path $dir "cut.3mf"); $before = Hash $project
            $stream = New-Object IO.FileStream($project, [IO.FileMode]::Open, [IO.FileAccess]::Read, $c.share)
            try { $r = Run @("update", $project, "--mesh", $newPart, "--when-moved", "stay") } finally { $stream.Dispose() }
            $now = Hash $project
            $whole = ($r.code -eq 1 -and $now -eq $before) -or ($r.code -eq 6 -and $now -eq $r.json.sha256_after -and $now -ne $before)
            Report $c.name $r $c.codes @{ "old project or complete new one" = $whole; "no temporary files" = ((NoLeftovers) -and (TempFilesBeside $project) -eq 0) }
            if ($r.code -eq 1) { Info ("   it says: " + (Clean ([string]$r.json.error))) }
        }
        $r = Run @("update", $project, "--mesh", $newPart, "--when-moved", "stay")
        Report "21 after it was closed" $r 6 @{ "written" = ($r.json.status -eq "written") }
    }
    }
    Section (22, 23) {
    # What the app writes down about an open project, with the process id of this script.
    $dir = NewFolder "open"; $project = CopyTo $cutProject (Join-Path $dir "cut.3mf"); $before = Hash $project
    $session = NewFolder ([IO.Path]::Combine("apptemp", "bamboo_model", "Fri_Dec_25", "1"))
    [IO.File]::WriteAllText((Join-Path $session "origin.txt"), $project, $utf8)
    [IO.File]::WriteAllText((Join-Path $session "lock.txt"), [string]$PID, $utf8)
    $r = Run @("update", $project, "--mesh", $newPart, "--when-moved", "stay", "--temp-dir", (Join-Path $root "apptemp"))
    Report "22 open in the app (made up)" $r 5 @{ "project-open" = ($r.json.status -eq "project-open"); "project unchanged" = ((Hash $project) -eq $before) }
    [IO.File]::WriteAllText((Join-Path $session "lock.txt"), "99999996", $utf8)
    $r = Run @("update", $project, "--mesh", $newPart, "--when-moved", "stay", "--dry-run", "--temp-dir", (Join-Path $root "apptemp"))
    Report "23 app is gone (made up)" $r 6 @{ "planned" = ($r.json.status -eq "planned") }

    }

    if ($Projects) { Section (, 24) { RealProjects } }
}

function HasOne($text, $words) { foreach ($w in $words) { if ($text.Contains($w)) { return $true } }; return $false }

# The project is refused for its data. A mesh file that it keeps is a part of it, also when "cannot read" is in $noProject.
function IsRefused($r, $noProject) { $r.code -eq 1 -and ($r.text.Contains("cannot read the mesh file") -or -not (HasOne $r.text $noProject)) }

# Reads only. Prints no name of a file, folder or part, and no text from a project.
function RealProjects {
    $script:private = $true
    $found = 0; $online = 0; $noAccess = 0; $links = 0
    $files = New-Object Collections.ArrayList
    $todo = New-Object Collections.Stack
    $todo.Push((New-Object IO.DirectoryInfo($Projects)))
    if (-not $todo.Peek().Exists) { Report "24 real projects are only read" $null $null @{ "the folder for -Projects exists" = $false }; return }
    while ($todo.Count) {
        $d = $todo.Pop()
        try { $entries = $d.GetFileSystemInfos() } catch { $noAccess++; continue }
        foreach ($e in $entries) {
            $a = [int]$e.Attributes
            if ($e -is [IO.DirectoryInfo]) { if ($a -band 0x400) { $links++ } else { $todo.Push($e) }; continue }
            if ($e.Name -notlike "*.3mf") { continue }
            $found++
            # Offline, recall on open, recall on data access: to read it would download it.
            if ($a -band (0x1000 -bor 0x40000 -bor 0x400000)) { $online++; continue }
            [void]$files.Add($e)
        }
    }
    $chosen = @($files | Sort-Object LastWriteTimeUtc -Descending | Select-Object -First $Max)
    Info ("24 real projects: {0} found, {1} only in the cloud (left out), {2} folders not readable, {3} linked folders left out, the newest {4} are read" -f $found, $online, $noAccess, $links, $chosen.Count)
    $codes = @{}; $stripCodes = @{}; $errors = @{}; $trouble = @{}; $changedFiles = 0; $wrongHash = 0; $refused = 0; $open = 0; $slowest = 0.0; $left = 0
    $tempDirs = @("--temp-dir", $realTemp)   # where running apps keep their open projects, see OpenProjects.cpp
    if ($env:APPDATA) { $tempDirs += @("--temp-dir", (Join-Path $env:APPDATA "BambuStudio\tmp")) }
    # These say that a file is no usable project. Every other error is a limit or a check of the data, and no real project should meet one.
    $noProject = "cannot open the archive", "the archive has no entry", "cannot read the entry", "cannot unpack the entry", "not a 3mf file", "not a Bambu Studio project", "not in millimeters", "invalid XML", "cannot read", "a part has no mesh", "names an object that does not exist"
    $known = $noProject + @("nested too deeply", "not well-formed", "not valid UTF-8", "the project data", "project data together", "models together", "is not a model", "too many", "too long", "mesh row is broken", "names a vertex")
    foreach ($f in $chosen) {
        # An error message of .NET has the name of the file in it, so only its type is counted.
        try {
            $before = Hash $f.FullName
            $time = [IO.File]::GetLastWriteTimeUtc((Long $f.FullName))
            $r = Run (@("inspect", $f.FullName) + $tempDirs)
            $isRefused = IsRefused $r $noProject
            $key = [string]$r.code
            $codes[$key] = 1 + $codes[$key]
            if ($r.sec -gt $slowest) { $slowest = $r.sec }
            if ($r.code -eq 0) {
                if ($r.text -notmatch ('"sha256": "' + $before + '"')) { $wrongHash++ }
                if ($r.text -match '"open": true') { $open++ }
            } else {
                $kind = "another reason"
                foreach ($k in $known) { if ($r.text.Contains($k)) { $kind = $k; break } }
                $errors[$kind] = 1 + $errors[$kind]
            }
            # Looks at all the data of a project and writes nothing. No real one should be refused for it.
            $r = Run (@("strip", $f.FullName, "--dry-run") + $tempDirs)
            if ($isRefused -or (IsRefused $r $noProject)) { $refused++ }
            $key = [string]$r.code
            if ("0", "1", "5", "6" -notcontains $key) { $stripCodes[$key] = 1 + $stripCodes[$key] }
            if (-not (NoLeftovers)) { $left++; EmptyTemp }
            if ((Hash $f.FullName) -ne $before -or [IO.File]::GetLastWriteTimeUtc((Long $f.FullName)) -ne $time) { $changedFiles++ }
        } catch {
            $e = $_.Exception; while ($e.InnerException) { $e = $e.InnerException }
            $kind = $e.GetType().Name
            $trouble[$kind] = 1 + $trouble[$kind]
        }
    }
    foreach ($k in ($trouble.Keys | Sort-Object)) { Info ("   not checked, the script got {0}: {1} projects" -f $k, $trouble[$k]) }
    foreach ($k in ($codes.Keys | Sort-Object)) { Info ("   exit {0}: {1} projects" -f $k, $codes[$k]) }
    foreach ($k in ($stripCodes.Keys | Sort-Object)) { Info ("   strip, exit {0}: {1} projects" -f $k, $stripCodes[$k]) }
    foreach ($k in ($errors.Keys | Sort-Object)) { Info ("   reason '{0}': {1} projects" -f $k, $errors[$k]) }
    $apps = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.ProcessName -match '^(bambu-?studio|onslicer)$' }).Count
    Info ("   slowest {0:0.0} s; seen as open in the app: {1}; running apps: {2}" -f $slowest, $open, $apps)
    $strange = @($codes.Keys | Where-Object { "0", "1" -notcontains $_ }).Count + $stripCodes.Count
    Report "24 real projects are only read" $null $null @{ "only the exit codes that can be" = ($strange -eq 0); "at least one with 0" = ($codes["0"] -gt 0); "no project refused for its data" = ($refused -eq 0); "no project changed" = ($changedFiles -eq 0); "sha256 is right" = ($wrongHash -eq 0); "no temporary files" = ($left -eq 0) }
}

$hadBefore = @([IO.Directory]::GetFileSystemEntries($realTemp, "onslicer-*")).Count
try {
    [void][IO.Directory]::CreateDirectory($childTemp)
    Checks
} catch {
    $script:fail++; [void]$script:table.Add("FAIL the script stopped")
    $why = $_.Exception.GetType().Name
    if (-not $script:private) { $why += ": " + (Clean ([string]$_.Exception.Message)) }   # a message can have the name of a file in it
    "FAIL the script stopped in line " + $_.InvocationInfo.ScriptLineNumber + ": " + $why
} finally {
    try { [IO.Directory]::Delete($root, $true) } catch { if ($OnWindows) { & cmd.exe /d /c ("rd /s /q ""\\?\" + $root + """ >nul 2>nul") } }   # rd takes long paths
    if ([IO.Directory]::Exists($root)) { "INFO the test folder could not be deleted: " + (Split-Path -Leaf $root) }
}
$after = @([IO.Directory]::GetFileSystemEntries($realTemp, "onslicer-*")).Count
Report "25 nothing is left in the temp folder" $null $null @{ ("{0} more entries onslicer-*" -f ($after - $hadBefore)) = ($after -eq $hadBefore) }
""
"---- All checks"
$script:table
"RESULT pass={0} fail={1}" -f $script:pass, $script:fail
if ($script:fail) { exit 1 }
exit 0
