# Installs the printer link on the home server and hands it this computer's printer accounts.
#   powershell -ExecutionPolicy Bypass -File set-up-printers.ps1 [-SkipInstall]
param(
    [string]$Server = "jarvis@192.168.1.236",
    [string]$HomeAssistant = "192.168.1.233",
    [string]$Key = "$env:USERPROFILE\.ssh\homeserver",
    [switch]$SkipInstall
)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$inbox = "/var/spool/unified-printer-link"

function Send-ToLink([string]$File, [string]$Name) {
    # Renamed into place, so the service never reads half a file.
    & ssh -i $Key $Server "rm -f $inbox/result.txt"
    & scp -q -i $Key $File "${Server}:$inbox/$Name.part"
    if ($LASTEXITCODE -ne 0) { throw "Couldn't copy to the server." }
    & ssh -i $Key $Server "chmod 660 $inbox/$Name.part && mv $inbox/$Name.part $inbox/$Name && for i in `$(seq 60); do [ -f $inbox/result.txt ] && sleep 1 && exec cat $inbox/result.txt; sleep 1; done; echo 'No answer after a minute.'"
}

if (-not $SkipInstall) {
    Write-Host "`n1. Installing on the server. Type the server's password if it asks." -ForegroundColor Cyan
    & scp -q -i $Key "$here\unified-printer-link.tar" "${Server}:unified-printer-link.tar"
    if ($LASTEXITCODE -ne 0) { throw "Couldn't copy to the server." }
    $user = $Server.Split("@")[0]
    & ssh -t -i $Key $Server "rm -rf unified-printer-link && tar xf unified-printer-link.tar && sudo bash unified-printer-link/install.sh $HomeAssistant $user"
    if ($LASTEXITCODE -ne 0) { throw "The install didn't finish." }
}

Write-Host "`n2. Printers on your network" -ForegroundColor Cyan
$kinds = @{ "1" = "ELEGOO_CC2"; "2" = "ELEGOO_SDCP"; "3" = "MOONRAKER"; "4" = "OCTOPRINT"; "5" = "PRUSALINK" }
while ($true) {
    Write-Host "1 Centauri Carbon 2   2 other Elegoo   3 Klipper   4 OctoPrint   5 PrusaLink"
    $pick = Read-Host "Number of a printer to add, or just Enter to go on"
    if (-not $pick) { break }
    if (-not $kinds[$pick]) { continue }
    $address = Read-Host "Its IP address (on the printer's network screen)"
    $name = Read-Host "What you call it"
    $secret = ""
    if ($pick -ne "2") {
        $typed = Read-Host "Access code or API key (Enter if none)" -AsSecureString
        $secret = (New-Object System.Net.NetworkCredential("", $typed)).Password
    }
    $json = @{ kind = $kinds[$pick]; host = $address.Trim(); name = $name.Trim(); secret = $secret } | ConvertTo-Json -Compress
    $file = [IO.Path]::GetTempFileName()
    try {
        [IO.File]::WriteAllText($file, $json) # UTF-8 without a byte order mark
        Send-ToLink $file "printer.json"
    } finally { Remove-Item $file -Force }
}

Write-Host "`n3. Your printer accounts" -ForegroundColor Cyan
Write-Host "In Unified Slicer open Accounts > Sync accounts (older versions: Sign in on phone)."
Write-Host "When the square code shows, press Windows+Shift+S and draw a box around it."
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
while ($true) {
    $answer = Read-Host "Press Enter when done, or type S to skip"
    if ($answer -eq "s") { break }
    $image = [System.Windows.Forms.Clipboard]::GetImage()
    if (-not $image) { Write-Host "There's no picture on the clipboard. Snip the code again."; continue }
    $file = [IO.Path]::GetTempFileName()
    try {
        $image.Save($file, [System.Drawing.Imaging.ImageFormat]::Png)
        $result = Send-ToLink $file "signin.png"
    } finally {
        $image.Dispose()
        Remove-Item $file -Force
        [System.Windows.Forms.Clipboard]::Clear() # the picture holds a one-time key
    }
    $result | Out-Host
    if ("$result" -notmatch "^Failed|No answer") { break }
}
Write-Host "`nDone. Run again with -SkipInstall to add more." -ForegroundColor Cyan
