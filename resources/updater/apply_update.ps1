# Installs a downloaded Unified Slicer package over the install folder (see docs/HLSD/updater.md).
# The app's install helper starts it once the app has exited, with administrator rights when the
# install folder needs them. It ships inside the install folder, so under Program Files nobody
# without administrator rights can change it. Exit code 0 means installed; the reason for a failure
# is the last line of apply_update.log in the install folder.
param(
    [Parameter(Mandatory)][string]$Zip,    # the package, in the user's data folder
    [Parameter(Mandatory)][string]$Hash,   # its SHA-256, from the checksum file the app verified
    [Parameter(Mandatory)][string]$Dest,   # the install folder
    [Parameter(Mandatory)][string]$Exe,    # file name of the app's executable
    # The package holds only the files that changed, and the signed list of all files of the new
    # version. $Hash is then the SHA-256 of that list, which has the hash of every file.
    [switch]$Partial
)
$ErrorActionPreference = 'Stop'
$log = Join-Path $Dest 'apply_update.log'
# One line per message: Windows' own error texts can end in a line break, and the last line is read back.
function Log($m) { Add-Content -LiteralPath $log -Value ((Get-Date -Format s) + ' ' + ($m -replace '\s*[\r\n]+\s*', ' ')) }
Set-Content -LiteralPath $log -Value ((Get-Date -Format s) + ' starting')

# Everything is unpacked and checked inside the install folder, which a process without the same
# rights as this one cannot change between the check and the copy. Nothing in the user's data
# folder is written or deleted from here: the helper that started this script does that.
$work = Join-Path $Dest ('.update-' + [guid]::NewGuid().ToString('N'))
$code = 1
$keepWork = $false

function Get-Sha256([System.IO.Stream]$stream) {
    try { [System.BitConverter]::ToString($sha256.ComputeHash($stream)).Replace('-', '').ToLowerInvariant() } finally { $stream.Dispose() }
}

# Moving a file fails for a moment while a virus scanner has it open.
function Move-File($from, $to) {
    for ($try = 1; ; $try++) {
        try { [System.IO.File]::Move($from, $to); return } catch { if ($try -ge 15) { throw }; Start-Sleep -Seconds 1 }
    }
}

# Installs a partial package and returns the paths of all files of the new version. Every file is
# checked against the list before the install folder is touched: either the installed file already
# matches, or the package has the right one. When a file can't be replaced, the ones already
# replaced are put back.
function Install-ChangedFiles {
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $files = New-Object 'System.Collections.Generic.List[string]'
    $changes = New-Object 'System.Collections.Generic.List[object]'
    $archive = [System.IO.Compression.ZipFile]::OpenRead($Zip)
    try {
        $entry = $archive.GetEntry('.update-files.txt')
        if (-not $entry) { throw 'the package has no file list' }
        $buffer = New-Object System.IO.MemoryStream
        $stream = $entry.Open()
        try { $stream.CopyTo($buffer) } finally { $stream.Dispose() }
        $list = $buffer.ToArray()
        if ((Get-Sha256 (New-Object System.IO.MemoryStream(, $list))) -ne $Hash) { throw 'the file list does not match its verified checksum' }

        $lines = [System.Text.Encoding]::UTF8.GetString($list).Split([char[]]"`n", [System.StringSplitOptions]::RemoveEmptyEntries)
        if (-not $lines[0].StartsWith('unified-slicer-files-1 ')) { throw 'the file list has an unknown format' }
        for ($i = 1; $i -lt $lines.Count; $i++) {
            # <sha256> <crc32> <method> <offset> <packed size> <size> <path>
            $fields = $lines[$i].Split([char[]]' ', 7)
            if ($fields.Count -ne 7) { throw 'the file list is not valid' }
            $path = $fields[6]
            if ($path -match '(^|/)\.{0,2}(/|$)|[\\:]') { throw "the file list has the path $path" }
            $rel = $path.Replace('/', [string][System.IO.Path]::DirectorySeparatorChar)
            $files.Add($rel)
            $target = [System.IO.Path]::Combine($destRoot, $rel)
            $installed = New-Object System.IO.FileInfo $target
            if ($installed.Exists -and $installed.Length -eq [long]$fields[5] -and (Get-Sha256 $installed.OpenRead()) -eq $fields[0]) { continue }

            $entry = $archive.GetEntry($path)
            if (-not $entry -or $entry.Length -ne [long]$fields[5]) { throw "$rel differs from the new version and the package does not have it" }
            # Numbered rather than under its own path, which could get too long for Windows.
            $new = Join-Path $work "new-$i"
            $stream = $entry.Open()
            try {
                $out = [System.IO.File]::Create($new)
                try { $stream.CopyTo($out) } finally { $out.Dispose() }
            } finally { $stream.Dispose() }
            if ((Get-Sha256 ([System.IO.File]::OpenRead($new))) -ne $fields[0]) { throw "$rel in the package does not match the file list" }
            $changes.Add([pscustomobject]@{ New = $new; Old = (Join-Path $work "old-$i"); Target = $target; Replaces = $installed.Exists })
        }
    } finally { $archive.Dispose() }
    if (-not $files.Contains($Exe)) { throw "the file list has no $Exe" }

    # Files are moved, not copied: a move within the install folder either happens or doesn't, so an
    # interrupted update leaves no half-written file.
    $done = New-Object 'System.Collections.Generic.List[object]'
    try {
        foreach ($c in $changes) {
            [void][System.IO.Directory]::CreateDirectory([System.IO.Path]::GetDirectoryName($c.Target))
            if ($c.Replaces) { Move-File $c.Target $c.Old }
            $done.Add($c)
            Move-File $c.New $c.Target
        }
    } catch {
        $reason = $_
        for ($i = $done.Count - 1; $i -ge 0; $i--) {
            $c = $done[$i]
            try {
                if (Test-Path -LiteralPath $c.Target -PathType Leaf) { Move-File $c.Target $c.New }
                if ($c.Replaces) { Move-File $c.Old $c.Target }
            } catch {
                $script:keepWork = $true
                Log ('could not put back ' + $c.Target + ' from ' + $c.Old + ': ' + $_)
            }
        }
        throw "replacing the changed files failed ($reason)"
    }
    Log "replaced $($changes.Count) of $($files.Count) files"
    return $files
}

# Unpacks a full package, copies it over the install folder and returns the paths of its files.
function Install-FullPackage {
    $package = Join-Path $work 'package.zip'
    Copy-Item -LiteralPath $Zip -Destination $package
    $actual = (Get-FileHash -LiteralPath $package -Algorithm SHA256).Hash
    if ($actual -ne $Hash) { throw 'the package does not match its verified checksum' }

    $stage = Join-Path $work 'files'
    Expand-Archive -LiteralPath $package -DestinationPath $stage
    $src = $stage
    if (-not (Test-Path -LiteralPath (Join-Path $src $Exe))) {
        $dirs = @(Get-ChildItem -LiteralPath $src -Directory)
        if ($dirs.Count -eq 1 -and (Test-Path -LiteralPath (Join-Path $dirs[0].FullName $Exe))) { $src = $dirs[0].FullName }
        else { throw "the package has no $Exe" }
    }

    # The new version's files, relative to the install folder.
    $srcRoot = (Get-Item -LiteralPath $src).FullName.TrimEnd('\') + '\'
    $files = @(Get-ChildItem -LiteralPath $src -Recurse -File | ForEach-Object { $_.FullName.Substring($srcRoot.Length) })

    robocopy $src $Dest /E /R:15 /W:2 /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "copying the files failed (robocopy $LASTEXITCODE)" }
    return $files
}

try {
    New-Item -ItemType Directory -Path $work | Out-Null
    $destRoot = (Get-Item -LiteralPath $Dest).FullName.TrimEnd('\', '/') + [System.IO.Path]::DirectorySeparatorChar
    $sha256 = New-Object System.Security.Cryptography.SHA256CryptoServiceProvider
    $files = @(if ($Partial) { Install-ChangedFiles } else { Install-FullPackage })

    # Remove what the previous version installed and this one no longer ships. The manifest lists
    # what the last update installed; before the first one, only the resources folder is known to
    # belong to the app (the folder may also hold the uninstaller or a portable data_dir).
    $manifest = Join-Path $Dest '.update-manifest.txt'
    if (Test-Path -LiteralPath $manifest) {
        $old = @(Get-Content -LiteralPath $manifest)
    } else {
        $resources = Join-Path $Dest 'resources'
        $old = @()
        if (Test-Path -LiteralPath $resources) {
            $old = @(Get-ChildItem -LiteralPath $resources -Recurse -File | ForEach-Object { $_.FullName.Substring($destRoot.Length) })
        }
    }
    $keep = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
    foreach ($f in $files) { [void]$keep.Add($f) }
    foreach ($rel in $old) {
        if ([string]::IsNullOrWhiteSpace($rel) -or $keep.Contains($rel) -or $rel.Contains('..') -or [System.IO.Path]::IsPathRooted($rel)) { continue }
        Remove-Item -LiteralPath (Join-Path $Dest $rel) -Force -ErrorAction SilentlyContinue
    }
    Set-Content -LiteralPath $manifest -Value $files

    Log 'installed'
    $code = 0
} catch {
    Log ('failed: ' + $_)
} finally {
    # Kept only when it holds an installed file that could not be put back.
    if (-not $keepWork) { Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue }
}
exit $code
