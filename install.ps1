<#
.SYNOPSIS
Installs or removes SandLoader for GTA V from this release package.

.DESCRIPTION
Run from the extracted SandLoader-GTAV package (manifest.json must sit beside this script).
Refuses while the game is running. Installs SandLoader.asi and SandLoader.ini (only when missing)
beside GTA5_Enhanced.exe / GTA5.exe, and SandLoaderCheck.exe, the optional Legacy
asset-conversion bridge SandLoaderConvert.dll (when the package has it) and the license texts in
the SandLoader\ folder there; creates SandLoader\mods\. Backs up every file it replaces into
SandLoader\backup\<timestamp>\, verifies every copied file against the SHA-256 in manifest.json
and records what it installed (and which backups belong to it) in SandLoader\install.json.
Files an earlier version installed elsewhere (SandLoaderCheck.exe, SandLoaderConvert.dll and
SandLoader.licenses\ beside the game) are removed when unchanged. -Uninstall removes exactly the
recorded files whose hash still matches and restores the backed-up originals. -WhatIf shows the
plan without changing anything. Windows PowerShell 5.1 and PowerShell 7 are supported.

.PARAMETER GameDir
Folder that contains GTA5_Enhanced.exe or GTA5.exe. When omitted: the current folder, the folder
above the extracted package, then the Rockstar/Steam install locations from the registry.

.PARAMETER Uninstall
Remove the files recorded in SandLoader\install.json and restore the files they replaced. Keeps
SandLoader.ini, SandLoader\mods\, SandLoader.keys, logs and caches unless -Purge is given.

.PARAMETER Purge
With -Uninstall: also remove SandLoader-created data: SandLoader.ini (when this installer put it
there), SandLoader.log and SandLoader.1.log, SandLoader\cache\ (patched archive cache, build and loose DLC
caches, live sessions) and its %LOCALAPPDATA%\SandLoader\cache fallback, the locations earlier versions used
(.tmp\ and SandLoader.live\ beside the game, %LOCALAPPDATA%\looseloader\.tmp), and the backups once every
backup was restored. Never touches SandLoader\mods\, mods\ or SandLoader.keys.

.EXAMPLE
.\install.ps1 -GameDir "C:\Program Files\Rockstar Games\Grand Theft Auto V Enhanced"

.EXAMPLE
.\install.ps1 -GameDir "D:\Games\GTAV" -WhatIf

.EXAMPLE
.\install.ps1 -GameDir "D:\Games\GTAV" -Uninstall

.EXAMPLE
.\install.ps1 -GameDir "D:\Games\GTAV" -Uninstall -Purge
#>
[CmdletBinding(SupportsShouldProcess = $true)]
param(
    [Parameter(Position = 0)][string]$GameDir,
    [switch]$Uninstall,
    [switch]$Purge
)
$ErrorActionPreference = 'Stop'
$dryRun = [bool]$WhatIfPreference

$gameExecutables = @('GTA5_Enhanced.exe', 'GTA5.exe')
$gameProcessNames = @('GTA5_Enhanced', 'GTA5', 'PlayGTAV', 'GTAVLauncher')
# Proxy DLL names an ASI loader (e.g. Ultimate ASI Loader) can be installed as. Never written or removed.
$asiLoaderNames = @('dinput8.dll', 'dsound.dll', 'version.dll', 'winmm.dll', 'winhttp.dll', 'xinput1_3.dll', 'xinput1_4.dll',
    'xinput9_1_0.dll', 'd3d11.dll', 'd3d9.dll', 'd3d8.dll', 'dxgi.dll', 'ddraw.dll', 'dinput.dll', 'msacm32.dll', 'msvfw32.dll',
    'wininet.dll', 'winmmbase.dll', 'vorbisfile.dll', 'binkw32.dll', 'bink2w64.dll', 'xlive.dll')
# Game-relative layout (docs/layout.md): everything but SandLoader.asi, SandLoader.ini and the logs is in SandLoader\.
$folderName = 'SandLoader'
$recordName = 'SandLoader/install.json'
$backupRootName = 'SandLoader/backup'
# Where versions before the SandLoader folder kept the record and backups; still read and cleaned up.
$oldRecordName = 'SandLoader.install.json'
$oldBackupRootName = 'SandLoader.backup'
$keepOnUninstall = @('SandLoader.ini')
# Runtime data SandLoader creates: the logs beside the ASI and its patch directory SandLoader\cache\ (patched rpf.cache,
# generated DLC XML, the persistent build cache, packed loose DLC archives, live\ sessions), with the
# %LOCALAPPDATA%\SandLoader\cache fallback. Removed only by -Uninstall -Purge. Wildcards cover rotated logs.
$purgePaths = @('SandLoader.log', 'SandLoader.*.log', 'SandLoader.log.*', 'SandLoader/cache')
# Locations of earlier versions, no longer used: SandLoader.live\ beside the ASI and the .tmp patch directories (only
# SandLoader's names are purged from those).
$oldPurgePaths = @('SandLoader.live')
$patchDirectoryNames = @('rpf.cache', 'rpf.cache.new', 'dlclist.xml', 'gameconfig.xml', 'buildcache', 'loosedlc', '.w')
# User data: mods (SandLoader\mods, and the old mods\ that is also OpenIV's) and explicit crypto material.
$neverTouch = @('mods', 'SandLoader.keys', 'SandLoader/mods')
$script:warningCount = 0

function Write-Info([string]$message) { Write-Host $message }
function Add-Warning([string]$message) { $script:warningCount++; Write-Warning $message }
function Get-Sha256([string]$path) { return (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant() }
function Get-RootPrefix([string]$root) { if ($root.EndsWith('\')) { return $root } else { return $root + '\' } }

function Test-SafeRelativePath([string]$relative) {
    if ([string]::IsNullOrWhiteSpace($relative)) { return $false }
    if ($relative.Contains(':') -or $relative.StartsWith('/') -or $relative.StartsWith('\')) { return $false }
    if ([IO.Path]::IsPathRooted($relative)) { return $false }
    if ($relative.IndexOfAny([IO.Path]::GetInvalidPathChars()) -ge 0) { return $false }
    foreach ($segment in $relative.Split([char[]]@('/', '\'))) {
        if ($segment -eq '' -or $segment -eq '.' -or $segment -eq '..') { return $false }
        if ($segment.EndsWith('.') -or $segment.EndsWith(' ')) { return $false }
    }
    return $true
}

function Resolve-Under([string]$root, [string]$relative) {
    if (-not (Test-SafeRelativePath $relative)) { throw "Unsafe relative path: '$relative'" }
    $full = [IO.Path]::GetFullPath((Join-Path $root ($relative -replace '/', '\')))
    if (-not $full.StartsWith((Get-RootPrefix $root), [StringComparison]::OrdinalIgnoreCase)) { throw "Path escapes $root : '$relative'" }
    return $full
}

function Test-ReparsePoint([string]$path) {
    try {
        if (-not (Test-Path -LiteralPath $path)) { return $false }
        return [bool]((Get-Item -LiteralPath $path -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)
    } catch { return $false }
}

# Rejects links/junctions on the target itself and on every directory between it and the root.
function Assert-NoLinks([string]$root, [string]$fullPath) {
    $current = $fullPath
    while ($current -and $current.Length -gt $root.Length) {
        if (Test-ReparsePoint $current) { throw "Refusing to write through a link or junction inside the game folder: $current. Replace it with a real folder or remove it, then retry." }
        $current = Split-Path $current -Parent
    }
}

function Test-ProtectedPath([string]$relative) {
    $leaf = Split-Path ($relative -replace '/', '\') -Leaf
    if ($asiLoaderNames -contains $leaf) { return $true }
    $normalized = ($relative -replace '\\', '/').Trim('/')
    foreach ($protected in $neverTouch) {
        if ($normalized -ieq $protected -or $normalized.StartsWith("$protected/", [StringComparison]::OrdinalIgnoreCase)) { return $true }
    }
    return $false
}

function Write-TextFile([string]$path, [string]$text) {
    [IO.File]::WriteAllText($path, (($text -replace "`r`n", "`n") + "`n"))
}

function Find-GameDirectory([string]$packageRoot) {
    $candidates = @((Get-Location).ProviderPath, (Split-Path $packageRoot -Parent))
    # Install locations recorded by the Rockstar Games Launcher and Steam (Enhanced app 3240220, Legacy app 271590).
    $registry = @(
        # Observed on a Steam install: "GTA V Enhanced" / "Grand Theft Auto V" with InstallFolderSteam.
        @('HKLM:\SOFTWARE\WOW6432Node\Rockstar Games\GTA V Enhanced', 'InstallFolderSteam'),
        @('HKLM:\SOFTWARE\WOW6432Node\Rockstar Games\GTA V Enhanced', 'InstallFolder'),
        @('HKLM:\SOFTWARE\WOW6432Node\Rockstar Games\GTAV Enhanced', 'InstallFolder'),
        @('HKLM:\SOFTWARE\WOW6432Node\Rockstar Games\Grand Theft Auto V Enhanced', 'InstallFolder'),
        @('HKLM:\SOFTWARE\WOW6432Node\Rockstar Games\Grand Theft Auto V', 'InstallFolder'),
        @('HKLM:\SOFTWARE\WOW6432Node\Rockstar Games\Grand Theft Auto V', 'InstallFolderSteam'),
        @('HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\Steam App 3240220', 'InstallLocation'),
        @('HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\Steam App 271590', 'InstallLocation'))
    foreach ($key in $registry) {
        try { $value = (Get-ItemProperty -LiteralPath $key[0] -Name $key[1] -ErrorAction Stop).($key[1]); if ($value) { $candidates += [string]$value } } catch { }
    }
    foreach ($candidate in $candidates) {
        if (-not $candidate -or -not (Test-Path -LiteralPath $candidate -PathType Container)) { continue }
        foreach ($name in $gameExecutables) {
            if (Test-Path -LiteralPath (Join-Path $candidate $name) -PathType Leaf) { return $candidate }
        }
    }
    throw 'The game folder was not found automatically. Pass it with -GameDir "<folder that contains GTA5_Enhanced.exe>" (the Rockstar Games Launcher shows it under Settings > the game > View installation folder).'
}

function Assert-GameNotRunning([string]$root) {
    $prefix = Get-RootPrefix $root
    foreach ($name in $gameProcessNames) {
        foreach ($process in @(Get-Process -Name $name -ErrorAction SilentlyContinue)) {
            if (-not $process) { continue }
            $path = $null
            try { $path = $process.MainModule.FileName } catch { $path = $null }
            if (-not $path) {
                try { $path = $process.Path } catch { $path = $null }
            }
            if ($path -and -not $path.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) {
                Add-Warning "$($process.ProcessName) (PID $($process.Id)) is running from another folder ($path); this installation is not affected."
                continue
            }
            $where = if ($path) { $path } else { 'process path unavailable; treating it as this installation' }
            throw "GTA V appears to be running: $($process.ProcessName).exe, PID $($process.Id) ($where). Close the game and the Rockstar Games Launcher, then run the installer again."
        }
    }
}

function Remove-EmptyDirectories([string]$root, [string[]]$candidates) {
    foreach ($directory in ($candidates | Sort-Object -Unique -Descending)) {
        if ($directory.Length -le $root.Length) { continue }
        if (-not (Test-Path -LiteralPath $directory -PathType Container)) { continue }
        if (Test-ReparsePoint $directory) { continue }
        if (@(Get-ChildItem -LiteralPath $directory -Force).Count -eq 0) {
            if ($PSCmdlet.ShouldProcess($directory, 'Remove empty folder')) { Remove-Item -LiteralPath $directory -Force }
        }
    }
}

function Remove-PurgeTarget([string]$root, [string]$target, [string]$label) {
    if (-not (Test-Path -LiteralPath $target)) { return }
    Assert-NoLinks $root $target
    if ($PSCmdlet.ShouldProcess($target, 'Purge SandLoader runtime data')) { Remove-Item -LiteralPath $target -Recurse -Force }
    Write-Info "  purged        $label"
}

# ---------------------------------------------------------------------------------------------
# Package and game folder
# ---------------------------------------------------------------------------------------------
if ($Purge -and -not $Uninstall) { throw '-Purge only applies together with -Uninstall.' }
$packageRoot = $PSScriptRoot
$manifestPath = Join-Path $packageRoot 'manifest.json'
if (-not (Test-Path -LiteralPath $manifestPath -PathType Leaf)) {
    throw "manifest.json was not found beside install.ps1 ($packageRoot). Extract the whole SandLoader-GTAV package and run install.ps1 from inside it."
}
$manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
if ($manifest.schemaVersion -ne 1 -or $manifest.product -ne 'SandLoader') { throw 'Unsupported manifest.json (expected SandLoader schemaVersion 1).' }
Write-Info "SandLoader $($manifest.version) for GTA V ($($manifest.edition), built $($manifest.buildDate))"
Write-Info "Package: $packageRoot"

if (-not $GameDir) { $GameDir = Find-GameDirectory $packageRoot }
if (-not (Test-Path -LiteralPath $GameDir -PathType Container)) { throw "Game folder not found: $GameDir" }
$gameRoot = (Get-Item -LiteralPath $GameDir).FullName.TrimEnd('\')
if ($gameRoot.Length -eq 2 -and $gameRoot[1] -eq ':') { $gameRoot += '\' }
Write-Info "Game folder: $gameRoot"
if ($packageRoot.TrimEnd('\') -ieq $gameRoot.TrimEnd('\')) { throw 'The package was extracted into the game folder itself. Extract it somewhere else (for example your Downloads folder) and run install.ps1 from there.' }

$executable = $null
foreach ($candidate in $gameExecutables) {
    if (Test-Path -LiteralPath (Join-Path $gameRoot $candidate) -PathType Leaf) { $executable = $candidate; break }
}
if (-not $executable) { throw "Neither GTA5_Enhanced.exe nor GTA5.exe exists in $gameRoot. Point -GameDir at the folder that contains the game executable (the Rockstar Games Launcher shows it under Settings > the game > View installation folder)." }
Assert-GameNotRunning $gameRoot

# ---------------------------------------------------------------------------------------------
# Uninstall
# ---------------------------------------------------------------------------------------------
$recordPath = Resolve-Under $gameRoot $recordName
$oldRecordPath = Resolve-Under $gameRoot $oldRecordName
if (-not (Test-Path -LiteralPath $recordPath -PathType Leaf) -and (Test-Path -LiteralPath $oldRecordPath -PathType Leaf)) { $recordPath = $oldRecordPath }

if ($Uninstall) {
    if (-not (Test-Path -LiteralPath $recordPath -PathType Leaf)) {
        throw "$($recordName -replace '/', '\') was not found in $gameRoot, so this installer does not know what it installed there. If SandLoader.asi was copied by hand, delete it by hand (see README.txt)."
    }
    $record = Get-Content -LiteralPath $recordPath -Raw | ConvertFrom-Json
    if ($record.schemaVersion -ne 1 -or $record.product -ne 'SandLoader') { throw "Unsupported $recordName." }
    Write-Info "Uninstalling SandLoader $($record.version) (installed $($record.installedAt))"
    $remaining = @()
    $touchedDirectories = @()
    $unrestored = 0
    foreach ($entry in @($record.files)) {
        if (-not $entry) { continue }
        $relative = [string]$entry.path
        if (Test-ProtectedPath $relative) { Add-Warning "Install record lists a protected path; leaving it alone: $relative"; continue }
        $destination = Resolve-Under $gameRoot $relative
        if (-not (Test-Path -LiteralPath $destination)) { Write-Info "  already gone  $relative"; continue }
        Assert-NoLinks $gameRoot $destination
        if (-not (Test-Path -LiteralPath $destination -PathType Leaf)) { Add-Warning "Recorded path is a folder now; leaving it alone: $relative"; $remaining += $entry; continue }
        if (-not $Purge -and ($keepOnUninstall -contains $relative)) {
            Write-Info "  kept          $relative (your settings; use -Uninstall -Purge to remove it)"
            $remaining += $entry
            continue
        }
        if ((Get-Sha256 $destination) -ne ([string]$entry.sha256).ToLowerInvariant() -and $keepOnUninstall -notcontains $relative) {
            Add-Warning "Kept $relative because it differs from the installed version (hash mismatch). Remove it by hand if it is not yours."
            $remaining += $entry
            if ($entry.backup) { $unrestored++ }
            continue
        }
        if ($PSCmdlet.ShouldProcess($destination, 'Remove installed file')) { Remove-Item -LiteralPath $destination -Force }
        Write-Info "  removed       $relative"
        $touchedDirectories += (Split-Path $destination -Parent)
        # Put back the file this install replaced.
        $backupRelative = [string]$entry.backup
        if ($backupRelative) {
            $saved = Resolve-Under $gameRoot $backupRelative
            if (-not (Test-Path -LiteralPath $saved -PathType Leaf)) {
                Add-Warning "The backup of $relative is missing ($backupRelative); the original could not be restored."
                $unrestored++
                continue
            }
            if ($PSCmdlet.ShouldProcess($destination, "Restore original from $backupRelative")) {
                Copy-Item -LiteralPath $saved -Destination $destination -Force
                if ($entry.backupSha256 -and (Get-Sha256 $destination) -ne ([string]$entry.backupSha256).ToLowerInvariant()) {
                    Add-Warning "Restored $relative does not match its recorded backup hash; check $backupRelative."
                    $unrestored++
                }
            }
            Write-Info "  restored      $relative (from $backupRelative)"
        }
    }
    Remove-EmptyDirectories $gameRoot $touchedDirectories
    if ($Purge) {
        foreach ($pattern in ($purgePaths + $oldPurgePaths)) {
            if ($pattern.Contains('*')) {
                foreach ($match in @(Get-ChildItem -LiteralPath $gameRoot -Filter $pattern -Force -ErrorAction SilentlyContinue)) { Remove-PurgeTarget $gameRoot $match.FullName $match.Name }
            } else { Remove-PurgeTarget $gameRoot (Resolve-Under $gameRoot $pattern) ($pattern -replace '/', '\') }
        }
        # The %LOCALAPPDATA% fallback of SandLoader\cache is entirely SandLoader's; the old .tmp folders only partly.
        $patchDirectories = @(@{ Root = $gameRoot; Path = (Join-Path $gameRoot '.tmp'); Label = '.tmp' })
        if ($env:LOCALAPPDATA -and (Test-Path -LiteralPath $env:LOCALAPPDATA -PathType Container)) {
            $local = (Get-Item -LiteralPath $env:LOCALAPPDATA).FullName.TrimEnd('\')
            Remove-PurgeTarget $local (Join-Path $local 'SandLoader\cache') '%LOCALAPPDATA%\SandLoader\cache'
            Remove-EmptyDirectories $local @((Join-Path $local 'SandLoader'))
            $patchDirectories += @{ Root = $local; Path = (Join-Path $local 'looseloader\.tmp'); Label = '%LOCALAPPDATA%\looseloader\.tmp' }
        }
        foreach ($directory in $patchDirectories) {
            if (-not (Test-Path -LiteralPath $directory.Path -PathType Container)) { continue }
            foreach ($name in $patchDirectoryNames) { Remove-PurgeTarget $directory.Root (Join-Path $directory.Path $name) "$($directory.Label)\$name" }
            Remove-EmptyDirectories $directory.Root @($directory.Path, (Split-Path $directory.Path -Parent))
        }
        $remaining = @($remaining | Where-Object { $keepOnUninstall -notcontains ([string]$_.path) -and (Test-Path -LiteralPath (Resolve-Under $gameRoot ([string]$_.path))) })
        # Backups go only once nothing still depends on them.
        foreach ($backupName in @($backupRootName, $oldBackupRootName)) {
            $backupRoot = Resolve-Under $gameRoot $backupName
            if ($remaining.Count -eq 0 -and $unrestored -eq 0) { Remove-PurgeTarget $gameRoot $backupRoot ($backupName -replace '/', '\') }
            elseif (Test-Path -LiteralPath $backupRoot) { Add-Warning "$($backupName -replace '/', '\') was kept because some originals were not restored." }
        }
    }
    if ($remaining.Count -gt 0) {
        $record.files = @($remaining)
        if ($PSCmdlet.ShouldProcess($recordPath, 'Rewrite install record with the files that were kept')) { Write-TextFile $recordPath ($record | ConvertTo-Json -Depth 6) }
        Write-Info "$($remaining.Count) file(s) were kept; $(Split-Path $recordPath -Leaf) still lists them."
    } elseif ($PSCmdlet.ShouldProcess($recordPath, 'Remove install record')) {
        Remove-Item -LiteralPath $recordPath -Force
    }
    # SandLoader\ itself stays while it holds mods\ (or anything else).
    Remove-EmptyDirectories $gameRoot @((Resolve-Under $gameRoot $folderName))
    Write-Info ''
    if ($dryRun) { Write-Info 'WhatIf: nothing was changed.' } else { Write-Info "SandLoader was removed from $gameRoot." }
    if (-not $Purge) { Write-Info 'Logs and caches (SandLoader\cache) were kept; add -Purge to remove them.' }
    Write-Info 'SandLoader\mods\, mods\ and SandLoader.keys are never removed by this script.'
    if ($script:warningCount) { Write-Info "Finished with $($script:warningCount) warning(s); see above." }
    return
}

# ---------------------------------------------------------------------------------------------
# Environment report: executable build, ASI loader, dsound.dll
# ---------------------------------------------------------------------------------------------
$supported = $manifest.supportedExecutable
$executableHash = Get-Sha256 (Join-Path $gameRoot $executable)
if ($executableHash -eq ([string]$supported.sha256).ToLowerInvariant()) {
    Write-Info "$executable is the supported exact build ($($supported.build)); exact-build Enhanced features are available."
} elseif ($executable -eq 'GTA5_Enhanced.exe') {
    Add-Warning "$executable is not the supported exact build ($($supported.name) $($supported.build), SHA-256 $($supported.sha256)). SandLoader still loads, but its exact-build Enhanced features stay off. Found SHA-256 $executableHash."
} else {
    Write-Info "$executable (Legacy) found. SandLoader loads on Legacy; exact-build Enhanced features stay off."
}

$loadersPresent = @($asiLoaderNames | Where-Object { Test-Path -LiteralPath (Join-Path $gameRoot $_) -PathType Leaf })
if ($loadersPresent.Count -eq 0) {
    Add-Warning ("No ASI loader DLL was found in the game folder (looked for " + ($asiLoaderNames[0..7] -join ', ') + ", ...). " +
        "SandLoader.asi only loads through an ASI loader such as Ultimate ASI Loader (https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases): " +
        "place its x64 dinput8.dll beside $executable. The SandLoader files are installed now and start working once a loader is present.")
} else {
    Write-Info "ASI loader candidate(s) present: $($loadersPresent -join ', ')"
}
$dsoundPath = Join-Path $gameRoot 'dsound.dll'
if (Test-Path -LiteralPath $dsoundPath -PathType Leaf) {
    $description = ''
    try {
        $versionInfo = (Get-Item -LiteralPath $dsoundPath).VersionInfo
        $description = (@($versionInfo.FileDescription, $versionInfo.ProductName, $versionInfo.CompanyName) | Where-Object { $_ } | Select-Object -First 1)
    } catch { $description = '' }
    $identity = if ($description) { " (file description: $description)" } else { ' (no version description)' }
    $others = @($loadersPresent | Where-Object { $_ -ne 'dsound.dll' })
    if ($others.Count -gt 0) {
        Write-Info ("Note: dsound.dll exists$identity alongside $($others -join ', '). If it belongs to another mod loader, remove it by hand: two mod loaders must not run together. " +
            'If it is your ASI loader, keep it. This installer never deletes or replaces dsound.dll.')
    } else {
        Write-Info ("Note: dsound.dll exists$identity and is the only ASI loader candidate. Keep it if it is your ASI loader. " +
            'Only if it belongs to another mod loader, remove it by hand and install an ASI loader instead. This installer never deletes or replaces dsound.dll.')
    }
}

# ---------------------------------------------------------------------------------------------
# Verify the package against its manifest
# ---------------------------------------------------------------------------------------------
Write-Info 'Verifying package files against manifest.json...'
$packageFiles = @($manifest.files | Where-Object { $_ })
if ($packageFiles.Count -eq 0) { throw 'manifest.json lists no files.' }
foreach ($entry in $packageFiles) {
    $relative = [string]$entry.path
    $source = Resolve-Under $packageRoot $relative
    if (-not (Test-Path -LiteralPath $source -PathType Leaf)) { throw "Package file is missing: $relative. Extract the whole package again." }
    $item = Get-Item -LiteralPath $source
    if ([long]$item.Length -ne [long]$entry.size -or (Get-Sha256 $source) -ne ([string]$entry.sha256).ToLowerInvariant()) {
        throw "Package file does not match manifest.json: $relative. The package is corrupt or was modified; download and extract it again."
    }
}
Write-Info "  $($packageFiles.Count) package file(s) verified."

# ---------------------------------------------------------------------------------------------
# Plan
# ---------------------------------------------------------------------------------------------
# Install record: what this installer put into the game folder, so -Uninstall removes exactly that and restores backups.
# $recordPath is the existing record (SandLoader\install.json, or the old SandLoader.install.json); the new one is
# always written to SandLoader\install.json.
$previousFiles = @()
if (Test-Path -LiteralPath $recordPath -PathType Leaf) {
    try { $previousFiles = @((Get-Content -LiteralPath $recordPath -Raw | ConvertFrom-Json).files | Where-Object { $_ }) }
    catch { Add-Warning "Existing $recordName could not be read and will be replaced." }
}
function Get-PreviousEntry([string]$relative) { return ($previousFiles | Where-Object { [string]$_.path -eq $relative } | Select-Object -First 1) }

$plan = @()
$installTargets = @()
foreach ($entry in $packageFiles) {
    if (-not $entry.install) { continue }
    $relative = [string]$entry.install
    if (Test-ProtectedPath $relative) { throw "manifest.json tries to install a protected path ($relative); refusing." }
    $destination = Resolve-Under $gameRoot $relative
    Assert-NoLinks $gameRoot $destination
    if ((Test-Path -LiteralPath $destination) -and -not (Test-Path -LiteralPath $destination -PathType Leaf)) { throw "Install target is a folder, not a file: $destination. Move it away and retry." }
    $installTargets += $relative
    $hash = ([string]$entry.sha256).ToLowerInvariant()
    $previous = Get-PreviousEntry $relative
    $previousHash = if ($previous) { ([string]$previous.sha256).ToLowerInvariant() } else { $null }
    # A file an earlier run of this installer put there keeps that run's backup; it is not backed up again.
    $backup = if ($previous -and $previous.backup) { [string]$previous.backup } else { $null }
    $backupHash = if ($backup) { [string]$previous.backupSha256 } else { $null }
    $action = 'install'
    if (Test-Path -LiteralPath $destination -PathType Leaf) {
        $current = Get-Sha256 $destination
        if ($entry.preserveExisting) { $action = if ($previous) { 'keep-recorded' } else { 'preserve' } }
        elseif ($current -eq $hash) { $action = 'uptodate' }
        elseif ($previous -and $current -eq $previousHash) { $action = 'upgrade' }
        else { $action = 'replace' }
    }
    $plan += @{ Relative = $relative; Source = (Resolve-Under $packageRoot ([string]$entry.path)); Destination = $destination; Sha256 = $hash; Action = $action
        Backup = $backup; BackupSha256 = $backupHash; PreviousSha256 = $previousHash; Kept = $false }
}

# Files an earlier run installed that this package installs elsewhere or not at all (SandLoaderCheck.exe,
# SandLoaderConvert.dll and SandLoader.licenses\ beside the game before the SandLoader folder): removed when unchanged
# and not covering a backup; anything else stays recorded for -Uninstall.
$relocated = @()
foreach ($previous in $previousFiles) {
    $relative = [string]$previous.path
    if ($installTargets -contains $relative -or $keepOnUninstall -contains $relative -or $previous.backup) { continue }
    if (-not (Test-SafeRelativePath $relative) -or (Test-ProtectedPath $relative)) { continue }
    $destination = Resolve-Under $gameRoot $relative
    if (-not (Test-Path -LiteralPath $destination -PathType Leaf)) { continue }
    Assert-NoLinks $gameRoot $destination
    if ((Get-Sha256 $destination) -ne ([string]$previous.sha256).ToLowerInvariant()) { continue }
    $relocated += @{ Relative = $relative; Destination = $destination }
}

$retire = @()
foreach ($entry in @($manifest.retiredFiles)) {
    if (-not $entry) { continue }
    $relative = [string]$entry.path
    if (Test-ProtectedPath $relative) { Add-Warning "Retired entry names a protected path; ignoring it: $relative"; continue }
    if ($installTargets -contains $relative) { throw "manifest.json both installs and retires $relative." }
    $destination = Resolve-Under $gameRoot $relative
    if (-not (Test-Path -LiteralPath $destination)) { continue }
    Assert-NoLinks $gameRoot $destination
    if (-not (Test-Path -LiteralPath $destination -PathType Leaf)) { Add-Warning "Retired path is a folder; leaving it alone: $relative"; continue }
    if ((Get-Sha256 $destination) -ne ([string]$entry.sha256).ToLowerInvariant()) {
        Add-Warning "Old file $relative differs from the known SandLoader version, so it was kept. Remove it by hand if you no longer need it."
        continue
    }
    $retire += @{ Relative = $relative; Destination = $destination }
}

# ---------------------------------------------------------------------------------------------
# Apply
# ---------------------------------------------------------------------------------------------
$timestamp = [DateTime]::Now.ToString('yyyyMMdd-HHmmss')
$backupCount = 0
function Backup-File([string]$destination, [string]$relative) {
    $savedRelative = "$backupRootName/$timestamp/$($relative -replace '\\', '/')"
    $saved = Resolve-Under $gameRoot $savedRelative
    $savedDirectory = Split-Path $saved -Parent
    if (-not (Test-Path -LiteralPath $savedDirectory)) { New-Item -ItemType Directory -Path $savedDirectory -Force | Out-Null }
    Copy-Item -LiteralPath $destination -Destination $saved -Force
    $savedHash = Get-Sha256 $saved
    if ($savedHash -ne (Get-Sha256 $destination)) { throw "The backup of $relative could not be verified; it was not replaced." }
    $script:backupCount++
    Write-Info "  backed up     $relative -> $savedRelative"
    return @{ Path = $savedRelative; Sha256 = $savedHash }
}

Write-Info 'Installing...'
$installedNow = @()
foreach ($step in $plan) {
    switch ($step.Action) {
        'preserve' { Write-Info "  kept existing $($step.Relative) (your settings are never overwritten)" }
        'keep-recorded' {
            # Installed by an earlier run (perhaps edited since): keep the file and its original record entry.
            Write-Info "  kept existing $($step.Relative) (your settings are never overwritten)"
            $step.Sha256 = $step.PreviousSha256; $step.Kept = $true; $installedNow += $step
        }
        'uptodate' { Write-Info "  up to date    $($step.Relative)"; $installedNow += $step }
        default {
            if ($PSCmdlet.ShouldProcess($step.Destination, "Install $($step.Relative)")) {
                if ($step.Action -eq 'replace') {
                    if ($step.Backup) { Add-Warning "$($step.Relative) was changed after the last install and is replaced; uninstall restores the file from before the first install." }
                    else { $saved = Backup-File $step.Destination $step.Relative; $step.Backup = $saved.Path; $step.BackupSha256 = $saved.Sha256 }
                }
                $directory = Split-Path $step.Destination -Parent
                if (-not (Test-Path -LiteralPath $directory)) { New-Item -ItemType Directory -Path $directory -Force | Out-Null }
                Copy-Item -LiteralPath $step.Source -Destination $step.Destination -Force
                if ((Get-Sha256 $step.Destination) -ne $step.Sha256) { throw "Installed file does not match the package: $($step.Relative). Check disk space and antivirus quarantine, then retry." }
            }
            Write-Info "  installed     $($step.Relative)"
            $installedNow += $step
        }
    }
}
$touchedDirectories = @()
foreach ($step in $relocated) {
    if ($PSCmdlet.ShouldProcess($step.Destination, "Remove $($step.Relative) from an earlier version")) { Remove-Item -LiteralPath $step.Destination -Force }
    $touchedDirectories += (Split-Path $step.Destination -Parent)
    Write-Info "  removed old   $($step.Relative) (this version keeps its files in $folderName\)"
}
Remove-EmptyDirectories $gameRoot $touchedDirectories
foreach ($step in $retire) {
    if ($PSCmdlet.ShouldProcess($step.Destination, "Remove retired file $($step.Relative)")) {
        Backup-File $step.Destination $step.Relative | Out-Null
        Remove-Item -LiteralPath $step.Destination -Force
    }
    Write-Info "  retired       $($step.Relative)"
}

$recordFiles = @()
foreach ($step in $installedNow) { $recordFiles += [ordered]@{ path = $step.Relative; sha256 = $step.Sha256; backup = $step.Backup; backupSha256 = $step.BackupSha256 } }
foreach ($previous in $previousFiles) {
    $relative = [string]$previous.path
    if ($installTargets -contains $relative) { continue }
    if ($relocated | Where-Object { $_.Relative -eq $relative }) { continue }
    if (-not (Test-SafeRelativePath $relative)) { continue }
    if (Test-Path -LiteralPath (Resolve-Under $gameRoot $relative) -PathType Leaf) {
        $recordFiles += [ordered]@{ path = $relative; sha256 = ([string]$previous.sha256).ToLowerInvariant(); backup = $previous.backup; backupSha256 = $previous.backupSha256 }
    }
}
$record = [ordered]@{
    schemaVersion = 1
    product = 'SandLoader'
    version = $manifest.version
    packageBuildDate = $manifest.buildDate
    installedAt = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')
    files = @($recordFiles | Sort-Object { $_.path })
}
$newRecordPath = Resolve-Under $gameRoot $recordName
Assert-NoLinks $gameRoot $newRecordPath
if ($PSCmdlet.ShouldProcess($newRecordPath, 'Write install record')) {
    $recordDirectory = Split-Path $newRecordPath -Parent
    if (-not (Test-Path -LiteralPath $recordDirectory)) { New-Item -ItemType Directory -Path $recordDirectory -Force | Out-Null }
    Write-TextFile $newRecordPath ($record | ConvertTo-Json -Depth 6)
    # The record of a version before the SandLoader folder is replaced by the new one.
    if ($recordPath -ne $newRecordPath -and (Test-Path -LiteralPath $recordPath -PathType Leaf)) { Remove-Item -LiteralPath $recordPath -Force }
}

$modsPath = Resolve-Under $gameRoot "$folderName/mods"
Assert-NoLinks $gameRoot $modsPath
if (-not (Test-Path -LiteralPath $modsPath)) {
    # Created for the user; like any mods content it is never removed by -Uninstall or -Purge.
    if ($PSCmdlet.ShouldProcess($modsPath, 'Create mods folder')) { New-Item -ItemType Directory -Path $modsPath -Force | Out-Null }
    Write-Info "  created       $folderName\mods\"
}
# SandLoader no longer reads the game folder's mods\ (it is also OpenIV's folder); SandLoaderCheck below reports mods
# left there. Nothing is moved.
$oldMods = Join-Path $gameRoot 'mods'
if ((Test-Path -LiteralPath $oldMods -PathType Container) -and @(Get-ChildItem -LiteralPath $oldMods -Recurse -File -Force -ErrorAction SilentlyContinue | Select-Object -First 1).Count -gt 0 -and
    @(Get-ChildItem -LiteralPath $modsPath -Recurse -File -Force -ErrorAction SilentlyContinue | Select-Object -First 1).Count -eq 0) {
    Add-Warning "Mods found in the old location $oldMods. SandLoader now reads $modsPath only: move your SandLoader mods there (leave the folder alone if it is OpenIV's mods folder)."
}

if (-not $dryRun) {
    Write-Info 'Verifying installed files against manifest.json...'
    foreach ($step in $installedNow) {
        if ($step.Kept) { continue }
        if ((Get-Sha256 $step.Destination) -ne $step.Sha256) { throw "Verification failed after install: $($step.Relative) does not match the package." }
    }
    Write-Info "  $($installedNow.Count) file(s) verified."
    $checkTool = Resolve-Under $gameRoot "$folderName/SandLoaderCheck.exe"
    if (($installTargets -contains "$folderName/SandLoaderCheck.exe") -and (Test-Path -LiteralPath $checkTool -PathType Leaf)) {
        Write-Info "Running $folderName\SandLoaderCheck.exe `"$gameRoot`"..."
        $previousPreference = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        try {
            & $checkTool $gameRoot 2>&1 | ForEach-Object { Write-Info "  | $_" }
            $checkExit = $LASTEXITCODE
        } finally { $ErrorActionPreference = $previousPreference }
        if ($checkExit -ne 0) { Add-Warning "SandLoaderCheck.exe exited with code $checkExit (1 = warnings, 2 = errors, 3 = could not run). Review its output above." }
        else { Write-Info '  SandLoaderCheck.exe reported no problems.' }
    }
}

# The bridge is an optional manifest entry; without it Legacy resources are skipped on Enhanced, as before.
if ($installTargets -contains "$folderName/SandLoaderConvert.dll") {
    Write-Info "Legacy asset conversion: $folderName\SandLoaderConvert.dll is included; on Enhanced, Legacy models, textures and animations are converted at the first launch."
} elseif (Test-Path -LiteralPath (Join-Path $gameRoot "$folderName\SandLoaderConvert.dll") -PathType Leaf) {
    Write-Info "Legacy asset conversion: this package has no SandLoaderConvert.dll; the one already in $folderName\ stays (SandLoader rejects it if its ABI does not match)."
} else {
    Write-Info 'Legacy asset conversion: this package has no SandLoaderConvert.dll, so Legacy models and textures are not converted.'
}
if (Test-Path -LiteralPath (Join-Path $gameRoot 'SandLoaderConvert.dll') -PathType Leaf) {
    Add-Warning "SandLoaderConvert.dll beside the game executable is no longer used (SandLoader loads it from $folderName\); delete it if it is not needed."
}

Write-Info ''
if ($dryRun) {
    Write-Info 'WhatIf: nothing was changed. Run again without -WhatIf to install.'
} else {
    Write-Info "SandLoader $($manifest.version) is installed in $gameRoot."
    if ($backupCount) { Write-Info "Replaced files were backed up to $($backupRootName -replace '/', '\')\$timestamp\." }
    Write-Info "Mods go into $gameRoot\$folderName\mods (see README.txt in the package). Settings: SandLoader.ini. Runtime log: SandLoader.log. Remove with: install.ps1 -GameDir `"$gameRoot`" -Uninstall"
}
if ($script:warningCount) { Write-Info "Finished with $($script:warningCount) warning(s); read them above before launching the game." }
