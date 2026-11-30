# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# Watches Eden's log and saves screenshots whenever a DQX diagnostic line appears
# (rejected DMA copies, stale alias refreshes), so the screen can be matched to the log.
# Needs "Flush log output on each line" (Emulation > Configure > Debug) turned on.
#
# Usage: start it in PowerShell before or after launching Eden, stop it with Ctrl+C.
#   powershell -ExecutionPolicy Bypass -File dqx-watch.ps1

param(
    [string]$Log = "$env:APPDATA\eden\log\eden_log.txt",
    [string]$OutDir = "$env:APPDATA\eden\log\shots",
    [string]$Pattern = "DmaImageId|Stale alias",
    [int[]]$DelaysSeconds = @(0, 3, 10)
)

Add-Type -AssemblyName System.Windows.Forms, System.Drawing
New-Item -ItemType Directory -Force $OutDir | Out-Null

function Save-Screen([string]$name) {
    $b = [System.Windows.Forms.SystemInformation]::VirtualScreen
    $bmp = New-Object System.Drawing.Bitmap $b.Width, $b.Height
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($b.Left, $b.Top, 0, 0, $bmp.Size)
    $path = Join-Path $OutDir $name
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    $g.Dispose(); $bmp.Dispose()
    Write-Host "  saved $path"
}

Write-Host "Watching $Log for '$Pattern'. Screenshots go to $OutDir. Ctrl+C to stop."
while (-not (Test-Path $Log)) { Start-Sleep 1 }

$pos = 0
$lastShot = [datetime]::MinValue
while ($true) {
    $fs = [System.IO.File]::Open($Log, 'Open', 'Read', 'ReadWrite,Delete')
    if ($fs.Length -lt $pos) { $pos = 0 }  # Eden restarted and began a new log
    $fs.Seek($pos, 'Begin') | Out-Null
    $reader = New-Object System.IO.StreamReader $fs
    $text = $reader.ReadToEnd()
    $pos = $fs.Position
    $reader.Dispose()

    foreach ($line in ($text -split "`n")) {
        if ($line -notmatch $Pattern) { continue }
        Write-Host $line.Trim()
        # One burst of lines gets one set of screenshots
        if (((Get-Date) - $lastShot).TotalSeconds -lt 15) { continue }
        $lastShot = Get-Date
        $stamp = if ($line -match '^\[\s*([\d.]+)\]') { $Matches[1] } else { 'unknown' }
        $prev = 0
        foreach ($d in $DelaysSeconds) {
            Start-Sleep -Seconds ($d - $prev); $prev = $d
            Save-Screen ("log_{0}s_plus{1}s.png" -f $stamp, $d)
        }
    }
    Start-Sleep -Milliseconds 500
}
