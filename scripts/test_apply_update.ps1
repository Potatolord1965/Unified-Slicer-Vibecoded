<#
.SYNOPSIS
    Tests resources/updater/apply_update.ps1 on a small made-up install folder.

.DESCRIPTION
    Each case gets a fresh install of the old version and a package of the new one, adjusts them with
    its Before block if it has one, then runs the installer in its own powershell -File process, as
    the app's install helper does. A failed install must leave every installed file as it was.

.EXAMPLE
    powershell -File scripts/test_apply_update.ps1
#>
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem

$apply = [IO.Path]::Combine((Split-Path $PSScriptRoot), 'resources', 'updater', 'apply_update.ps1')
$work = Join-Path ([IO.Path]::GetTempPath()) 'apply update tests'
$install = Join-Path $work 'install'
$package = Join-Path $work 'package.zip'
$onWindows = [IO.Path]::DirectorySeparatorChar -eq '\'

$old = [ordered]@{ 'unified-slicer.exe' = 'old exe'; 'lib.dll' = 'same lib'; 'resources/a.json' = 'old a'
                   'resources/same.json' = 'same'; 'resources/gone.json' = 'no longer shipped' }
$new = [ordered]@{ 'unified-slicer.exe' = 'new exe'; 'lib.dll' = 'same lib'; 'resources/a.json' = 'new a'
                   'resources/same.json' = 'same'; 'resources/empty.txt' = ''; 'resources/web/new page.html' = 'added' }
$changed = 'unified-slicer.exe', 'resources/a.json', 'resources/empty.txt', 'resources/web/new page.html'

function Get-Hash([byte[]] $bytes) {
    [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($bytes)).Replace('-', '').ToLowerInvariant()
}

function Write-Tree($root, $files) {
    foreach ($path in $files.Keys) {
        $target = [IO.Path]::Combine($root, $path)
        New-Item -ItemType Directory -Force -Path (Split-Path $target) | Out-Null
        [IO.File]::WriteAllText($target, $files[$path])
    }
}

# Every file under the install folder with its text, without the updater's own files.
function Read-Install {
    $root = (Get-Item -LiteralPath $install).FullName.Length + 1
    $found = Get-ChildItem -LiteralPath $install -Recurse -File -Force | ForEach-Object {
        $rel = $_.FullName.Substring($root).Replace('\', '/')
        if ($rel -notin 'apply_update.log', '.update-manifest.txt') { $rel + '=' + [IO.File]::ReadAllText($_.FullName) }
    }
    return (@($found) | Sort-Object) -join "`n"
}

# The list scripts/make_update_file_list.py writes. Only the hash, size and path matter here.
function New-List($files) {
    $text = "unified-slicer-files-1 $('0' * 64) package.zip`n"
    foreach ($path in $files.Keys) {
        $bytes = [Text.Encoding]::UTF8.GetBytes($files[$path])
        $text += "$(Get-Hash $bytes) 00000000 deflate 0 0 $($bytes.Length) $path`n"
    }
    return $text
}

function Write-Zip($entries) {
    Remove-Item -LiteralPath $package -Force -ErrorAction SilentlyContinue
    $zip = [IO.Compression.ZipFile]::Open($package, 'Create')
    try {
        foreach ($name in $entries.Keys) {
            $writer = New-Object IO.StreamWriter $zip.CreateEntry($name).Open()
            try { $writer.Write($entries[$name]) } finally { $writer.Dispose() }
        }
    } finally { $zip.Dispose() }
}

$cases = @(
    @{ Name = 'only the changed files are replaced, and what is no longer shipped is removed'; Installs = $true }
    @{ Name = 'an installed file that already matches needs no copy in the package'; Installs = $true
       Before = { [IO.File]::WriteAllText([IO.Path]::Combine($install, 'resources', 'a.json'), 'new a'); $s.Entries.Remove('resources/a.json') } }
    @{ Name = 'a changed list is refused'; Error = 'the file list does not match'
       Before = { $s.Entries['.update-files.txt'] += "$('0' * 64) 00000000 store 0 0 0 extra`n" } }
    @{ Name = 'a changed file in the package is refused'; Error = 'does not match the file list'
       Before = { $s.Entries['resources/a.json'] = 'bad a' } }
    @{ Name = 'a file of the wrong size is refused'; Error = 'the package does not have it'
       Before = { $s.Entries['resources/a.json'] = 'much longer than the list says' } }
    @{ Name = 'an installed file changed after the download is noticed'; Error = 'the package does not have it'
       Before = { [IO.File]::WriteAllText((Join-Path $install 'lib.dll'), 'edited!!') } }
    @{ Name = 'a path outside the install folder is refused'; Error = 'the file list has the path'
       Before = { $files = [ordered]@{ '../outside.txt' = 'x' }; foreach ($k in $new.Keys) { $files[$k] = $new[$k] }
                  $s.Entries['.update-files.txt'] = New-List $files; $s.Entries['../outside.txt'] = 'x'
                  $s.Hash = Get-Hash ([Text.Encoding]::UTF8.GetBytes($s.Entries['.update-files.txt'])) } }
    # A folder in the way of the last file, so the ones before it have been replaced by then.
    @{ Name = 'files already replaced are put back when a later one fails'; Error = 'replacing the changed files failed'
       Before = { New-Item -ItemType Directory -Force -Path ([IO.Path]::Combine($install, 'resources', 'web', 'new page.html')) | Out-Null } }
    @{ Name = 'a file that is not a package is refused'; Error = 'failed: '
       After = { [IO.File]::WriteAllText($package, 'not a zip') } }
)
if ($onWindows) {
    # A full package goes through robocopy.
    $cases += @{ Name = 'a full package is installed'; Installs = $true; Full = $true }
    $cases += @{ Name = 'a full package with another checksum is refused'; Full = $true; Error = 'does not match its verified checksum'
                 After = { $s.Hash = '0' * 64 } }
}

$failed = 0
foreach ($case in $cases) {
    Remove-Item -Recurse -Force -LiteralPath $work -ErrorAction SilentlyContinue
    Write-Tree $install $old
    [IO.File]::WriteAllText((Join-Path $install 'Uninstall.exe'), 'not ours')
    $list = New-List $new
    $s = @{ Hash = Get-Hash ([Text.Encoding]::UTF8.GetBytes($list)); Entries = [ordered]@{} }
    if ($case.Full) { foreach ($path in $new.Keys) { $s.Entries["Unified Slicer/$path"] = $new[$path] } }
    else { $s.Entries['.update-files.txt'] = $list; foreach ($path in $changed) { $s.Entries[$path] = $new[$path] } }
    if ($case.Before) { & $case.Before }
    Write-Zip $s.Entries
    if ($case.Full) { $s.Hash = Get-Hash ([IO.File]::ReadAllBytes($package)) }
    if ($case.After) { & $case.After }
    $before = Read-Install

    $arguments = @('-NoProfile', '-File', $apply, '-Zip', $package, '-Hash', $s.Hash, '-Dest', $install, '-Exe', 'unified-slicer.exe')
    if ($onWindows) { $arguments = @('-ExecutionPolicy', 'Bypass') + $arguments }
    if (-not $case.Full) { $arguments += '-Partial' }
    & (Get-Process -Id $PID).Path @arguments | Out-Null
    $code = $LASTEXITCODE
    $last = Get-Content -LiteralPath (Join-Path $install 'apply_update.log') -Tail 1

    $problems = @()
    if ($case.Installs) {
        $want = (@(@($new.Keys | ForEach-Object { "$_=" + $new[$_] }) + 'Uninstall.exe=not ours') | Sort-Object) -join "`n"
        if ($code -ne 0) { $problems += "exit code $code" }
        $manifest = (@(Get-Content -LiteralPath (Join-Path $install '.update-manifest.txt')) | ForEach-Object { $_.Replace('\', '/') } | Sort-Object) -join ' '
        if ($manifest -ne ((@($new.Keys) | Sort-Object) -join ' ')) { $problems += "manifest: $manifest" }
    } else {
        $want = $before
        if ($code -eq 0) { $problems += 'it reported success' }
        if (-not $last.Contains($case.Error)) { $problems += "it should fail with '$($case.Error)'" }
    }
    if ((Read-Install) -cne $want) { $problems += "the install folder has:`n$(Read-Install)" }
    if (@(Get-ChildItem -LiteralPath $install -Directory -Force -Filter '.update-*').Count) { $problems += 'its work folder is left behind' }
    if (Test-Path -LiteralPath (Join-Path $work 'outside.txt')) { $problems += 'it wrote outside the install folder' }
    if ($problems) { $failed++; Write-Host "FAIL $($case.Name): $($problems -join '; ') [$last]" } else { Write-Host "ok   $($case.Name)" }
}
Remove-Item -Recurse -Force -LiteralPath $work -ErrorAction SilentlyContinue
if ($failed) { Write-Host "$failed of $($cases.Count) failed"; exit 1 }
Write-Host "All $($cases.Count) passed"
# The last case's installer failed on purpose, and CI would take its exit code for this script's.
exit 0
