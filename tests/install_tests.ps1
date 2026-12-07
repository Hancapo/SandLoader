# Installer round trip against a temporary fake game folder: stage (package.ps1 -SkipZip) in the SandLoader folder layout,
# the end-user zip, -WhatIf, running-game refusal, install with backup, idempotent reinstall, preserved settings,
# corrupt/escaping manifests, uninstall with restore, -Purge of runtime data (current and old locations), the upgrade
# from an install before the SandLoader folder, game-folder auto-detection and the optional SandLoaderConvert.dll entry
# (with and without it).
# Windows PowerShell 5.1 and PowerShell 7.
param([Parameter(Mandatory = $true)][string]$BuildDirectory)
$ErrorActionPreference = 'Stop'
$project = Split-Path $PSScriptRoot
$root = Join-Path ([IO.Path]::GetTempPath()) ('SandLoader-install-test-' + [guid]::NewGuid().ToString('N'))
$package = Join-Path $root 'SandLoader-GTAV'
$game = Join-Path $root 'game'
$log = Join-Path $root 'installer.log'
$installer = Join-Path $package 'install.ps1'
$savedLocalAppData = $env:LOCALAPPDATA
$process = $null

function Assert-True($condition, [string]$message) { if (-not $condition) { throw "FAIL: $message (log: $log)" } }
function Get-Hash([string]$path) { return (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant() }
function Get-Snapshot([string]$directory) {
    $prefix = $directory.TrimEnd('\') + '\'
    return (@(Get-ChildItem -LiteralPath $directory -Recurse -File -Force | Sort-Object FullName | ForEach-Object { $_.FullName.Substring($prefix.Length) + '=' + (Get-Hash $_.FullName) }) -join "`n")
}
function Invoke-Installer([hashtable]$arguments, [string]$script = $installer) {
    Add-Content -LiteralPath $log -Value "---- install.ps1 $(($arguments.Keys | ForEach-Object { "-$_" }) -join ' ')"
    & $script @arguments *>> $log
}
function Assert-Throws([scriptblock]$block, [string]$pattern, [string]$message) {
    $failure = $null
    try { & $block } catch { $failure = $_.Exception.Message }
    Assert-True ($failure -and $failure -match $pattern) "$message (got: $failure)"
}
function Write-Text([string]$path, [string]$text) {
    $directory = Split-Path $path -Parent
    if (-not (Test-Path -LiteralPath $directory)) { New-Item -ItemType Directory -Path $directory -Force | Out-Null }
    [IO.File]::WriteAllText($path, $text)
}
# Installer output so far, with the line breaks Windows PowerShell 5.1 inserts at the console width removed.
function Get-LogText { return (Get-Content -LiteralPath $log -Raw) -replace "`r?`n", '' }

try {
    New-Item -ItemType Directory -Path $root, $game -Force | Out-Null
    $env:LOCALAPPDATA = Join-Path $root 'local'
    New-Item -ItemType Directory -Path $env:LOCALAPPDATA -Force | Out-Null

    # ---- Package staging and manifest
    & (Join-Path $project 'package.ps1') -BuildDirectory $BuildDirectory -Destination $package -SkipZip *>> $log
    $manifest = Get-Content -LiteralPath (Join-Path $package 'manifest.json') -Raw | ConvertFrom-Json
    Assert-True ($manifest.version -match '^\d+\.\d+\.\d+$') 'manifest version'
    Assert-True ($manifest.supportedExecutable.sha256 -eq '69da07ff67d05e9ded11289e597e8b8dc5855b0a429c085f37d148dc267cb2c5') 'supported executable hash'
    $paths = @($manifest.files | ForEach-Object { $_.path })
    foreach ($required in @('SandLoader.asi', 'SandLoader.ini', 'README.txt', 'install.ps1', 'SandLoader/SandLoaderCheck.exe', 'SandLoader/licenses/zlib.txt', 'SandLoader/licenses/zopfli.txt', 'SandLoader/licenses/miniz.txt', 'SandLoader/licenses/minhook.txt', 'SandLoader/licenses/nlohmann-json.txt', 'examples/My Graphics Mod/mod.json')) {
        Assert-True ($paths -contains $required) "manifest lists $required"
    }
    # Staged like the game folder: only the ASI and its INI beside the executable, the rest in SandLoader\.
    foreach ($file in $manifest.files) {
        if ($file.install) { Assert-True ($file.install -eq $file.path -and ($file.install -in @('SandLoader.asi', 'SandLoader.ini') -or $file.install -like 'SandLoader/*')) "install target of $($file.path)" }
    }
    Assert-True (Test-Path -LiteralPath (Join-Path $package 'SandLoader\mods') -PathType Container) 'package has an empty SandLoader\mods folder'
    Assert-True (-not (Test-Path -LiteralPath (Join-Path $package 'mods'))) 'package has no old mods folder'
    foreach ($file in $manifest.files) {
        $staged = Join-Path $package ($file.path -replace '/', '\')
        Assert-True ((Get-Hash $staged) -eq $file.sha256 -and (Get-Item -LiteralPath $staged).Length -eq $file.size) "manifest hash/size of $($file.path)"
    }
    Assert-True ((Get-Hash (Join-Path $package 'SandLoader.ini')) -eq (Get-Hash (Join-Path $project 'config/SandLoader.ini'))) 'packaged INI is config/SandLoader.ini'
    $asiHash = ($manifest.files | Where-Object { $_.path -eq 'SandLoader.asi' }).sha256

    # ---- End-user zip: SandLoader.asi, SandLoader.ini, README.txt, SandLoader\ (bridge when built, empty mods\), example
    $zipPath = Join-Path $root 'zip\SandLoader-GTAV.zip'
    & (Join-Path $project 'package.ps1') -BuildDirectory $BuildDirectory -Destination (Join-Path $root 'zip\SandLoader-GTAV') -ZipPath $zipPath *>> $log
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [IO.Compression.ZipFile]::OpenRead($zipPath)
    try { $zipEntries = @($archive.Entries | ForEach-Object { $_.FullName } | Sort-Object) } finally { $archive.Dispose() }
    $expectedZip = @('SandLoader-GTAV/README.txt', 'SandLoader-GTAV/SandLoader.asi', 'SandLoader-GTAV/SandLoader.ini', 'SandLoader-GTAV/SandLoader/mods/', 'SandLoader-GTAV/examples/My Graphics Mod/mod.json')
    if ($paths -contains 'SandLoader/SandLoaderConvert.dll') { $expectedZip += 'SandLoader-GTAV/SandLoader/SandLoaderConvert.dll' }
    Assert-True (($zipEntries -join '|') -eq ((@($expectedZip | Sort-Object)) -join '|')) "zip entries ($($zipEntries -join ', '))"

    # ---- Fake game folder. GTA5_Enhanced.exe is a renamed ping.exe so the running-game check sees a real process.
    Copy-Item -LiteralPath (Join-Path $env:SystemRoot 'System32\PING.EXE') -Destination (Join-Path $game 'GTA5_Enhanced.exe')
    Write-Text (Join-Path $game 'dinput8.dll') 'ASI loader presence fixture; never loaded'
    Write-Text (Join-Path $game 'SandLoader.asi') 'Prior plugin fixture'
    $priorAsi = Get-Hash (Join-Path $game 'SandLoader.asi')
    Write-Text (Join-Path $game 'SandLoader\mods\MyMod\mod.json') '{"schemaVersion":1,"name":"Mine"}'
    Write-Text (Join-Path $game 'SandLoader\mods\MyMod\notes.txt') 'user mod content'
    # The game folder's own mods\ (OpenIV) is not SandLoader's and is never touched.
    Write-Text (Join-Path $game 'mods\update\update.rpf') 'OpenIV mods folder content'
    Write-Text (Join-Path $game 'SandLoader.keys\aes.bin') ('S' * 32)
    function Get-UserData { return (Get-Snapshot (Join-Path $game 'SandLoader\mods')) + (Get-Snapshot (Join-Path $game 'mods')) + (Get-Snapshot (Join-Path $game 'SandLoader.keys')) }
    $userData = Get-UserData
    Assert-Throws { Invoke-Installer @{ GameDir = $game; Purge = $true } } '-Purge only applies' '-Purge needs -Uninstall'

    # ---- -WhatIf changes nothing
    $before = Get-Snapshot $game
    Invoke-Installer @{ GameDir = $game; WhatIf = $true }
    Assert-True ((Get-Snapshot $game) -eq $before) '-WhatIf left the game folder unchanged'

    # ---- Refuses while GTA5_Enhanced.exe runs from this folder
    $process = Start-Process -FilePath (Join-Path $game 'GTA5_Enhanced.exe') -ArgumentList '-n', '60', '127.0.0.1' -WindowStyle Hidden -PassThru
    Start-Sleep -Milliseconds 300
    Assert-Throws { Invoke-Installer @{ GameDir = $game } } 'appears to be running' 'running game refused'
    Stop-Process -Id $process.Id -Force; $process.WaitForExit(); $process = $null
    Assert-True ((Get-Snapshot $game) -eq $before) 'refused install left the game folder unchanged'

    # ---- Install: backup of the replaced plugin, verified copies, install record
    Invoke-Installer @{ GameDir = $game }
    Assert-True ((Get-Hash (Join-Path $game 'SandLoader.asi')) -eq $asiHash) 'installed ASI matches manifest'
    foreach ($name in @('SandLoader.ini', 'SandLoader\SandLoaderCheck.exe', 'SandLoader\licenses\zlib.txt', 'SandLoader\install.json', 'SandLoader\mods')) { Assert-True (Test-Path -LiteralPath (Join-Path $game $name)) "installed $name" }
    foreach ($name in @('SandLoaderCheck.exe', 'SandLoader.licenses', 'SandLoader.install.json', 'SandLoader.backup')) { Assert-True (-not (Test-Path -LiteralPath (Join-Path $game $name))) "nothing installed as $name beside the game" }
    $backups = @(Get-ChildItem -LiteralPath (Join-Path $game 'SandLoader\backup') -Recurse -File -Filter 'SandLoader.asi')
    Assert-True ($backups.Count -eq 1 -and (Get-Hash $backups[0].FullName) -eq $priorAsi) 'prior plugin backed up'
    $record = Get-Content -LiteralPath (Join-Path $game 'SandLoader\install.json') -Raw | ConvertFrom-Json
    $asiRecord = $record.files | Where-Object { $_.path -eq 'SandLoader.asi' }
    Assert-True ($asiRecord.sha256 -eq $asiHash -and $asiRecord.backup -like 'SandLoader/backup/*' -and $asiRecord.backupSha256 -eq $priorAsi) 'record lists ASI and its backup'
    Assert-True (-not ($record.files | Where-Object { $_.path -match '^(mods|SandLoader\.keys|SandLoader/mods)(/|$)' })) 'record never lists user data'
    Assert-True ((Get-UserData) -eq $userData) 'install left mods and keys untouched'
    Assert-True ((Get-LogText) -notmatch 'Mods found in the old location') 'no old-mods warning while SandLoader\mods has content'

    # ---- Reinstall is idempotent; edited settings survive
    Write-Text (Join-Path $game 'SandLoader.ini') "[Cache]`nPersistent=0`n; my setting`n"
    $iniHash = Get-Hash (Join-Path $game 'SandLoader.ini')
    Start-Sleep -Seconds 1 # Distinct backup timestamp if a second backup were (wrongly) made.
    Invoke-Installer @{ GameDir = $game }
    Assert-True ((Get-Hash (Join-Path $game 'SandLoader.ini')) -eq $iniHash) 'reinstall kept edited SandLoader.ini'
    Assert-True (@(Get-ChildItem -LiteralPath (Join-Path $game 'SandLoader\backup') -Directory).Count -eq 1) 'reinstall made no new backup'
    $record = Get-Content -LiteralPath (Join-Path $game 'SandLoader\install.json') -Raw | ConvertFrom-Json
    Assert-True (($record.files | Where-Object { $_.path -eq 'SandLoader.asi' }).backupSha256 -eq $priorAsi) 'reinstall kept the original backup reference'

    # ---- Corrupt package and escaping manifest paths are rejected before anything changes
    $installed = Get-Snapshot $game
    $corrupt = Join-Path $root 'corrupt\SandLoader-GTAV'
    New-Item -ItemType Directory -Path $corrupt -Force | Out-Null
    Copy-Item -Path (Join-Path $package '*') -Destination $corrupt -Recurse
    Add-Content -LiteralPath (Join-Path $corrupt 'README.txt') -Value 'tampered'
    Assert-Throws { Invoke-Installer @{ GameDir = $game } (Join-Path $corrupt 'install.ps1') } 'does not match manifest' 'corrupt package rejected'
    $escaping = Join-Path $root 'escaping\SandLoader-GTAV'
    New-Item -ItemType Directory -Path $escaping -Force | Out-Null
    Copy-Item -Path (Join-Path $package '*') -Destination $escaping -Recurse
    $bad = Get-Content -LiteralPath (Join-Path $escaping 'manifest.json') -Raw | ConvertFrom-Json
    ($bad.files | Where-Object { $_.path -eq 'SandLoader.asi' }).install = '..\outside.asi'
    [IO.File]::WriteAllText((Join-Path $escaping 'manifest.json'), ($bad | ConvertTo-Json -Depth 6))
    Assert-Throws { Invoke-Installer @{ GameDir = $game } (Join-Path $escaping 'install.ps1') } 'Unsafe relative path' 'escaping install path rejected'
    Assert-True (-not (Test-Path -LiteralPath (Join-Path $root 'outside.asi'))) 'nothing written outside the game folder'
    Assert-True ((Get-Snapshot $game) -eq $installed) 'rejected packages left the game folder unchanged'

    # ---- Game-folder auto-detection from the current directory (WhatIf only)
    Push-Location $game
    try { Invoke-Installer @{ WhatIf = $true } } finally { Pop-Location }
    Assert-True ((Get-LogText) -match [regex]::Escape("Game folder: $game")) 'game folder detected from current directory'

    # ---- SandLoader runtime data, as the loader would create it (SandLoader\cache), and as earlier versions left it
    Write-Text (Join-Path $game 'SandLoader.log') 'log'
    Write-Text (Join-Path $game 'SandLoader.1.log') 'rotated log'
    Write-Text (Join-Path $game 'SandLoader.log.1') 'older rotated log name'
    Write-Text (Join-Path $game 'SandLoader\cache\rpf.cache') 'patched cache'
    Write-Text (Join-Path $game 'SandLoader\cache\dlclist.xml') '<xml/>'
    Write-Text (Join-Path $game 'SandLoader\cache\buildcache\entries\ab\abcd.bin') 'entry'
    Write-Text (Join-Path $game 'SandLoader\cache\buildcache\digests.v1') 'digests'
    Write-Text (Join-Path $game 'SandLoader\cache\loosedlc\0123456789abcdef0123456789abcdef\dlc.rpf') 'packed loose DLC'
    Write-Text (Join-Path $game 'SandLoader\cache\live\123-456\data.bin') 'session'
    Write-Text (Join-Path $env:LOCALAPPDATA 'SandLoader\cache\rpf.cache') 'fallback cache'
    Write-Text (Join-Path $game 'SandLoader.live\123-456\data.bin') 'old session'
    Write-Text (Join-Path $game '.tmp\rpf.cache') 'old patched cache'
    Write-Text (Join-Path $game '.tmp\buildcache\digests.v1') 'old digests'
    Write-Text (Join-Path $env:LOCALAPPDATA 'looseloader\.tmp\rpf.cache') 'old fallback cache'
    Write-Text (Join-Path $env:LOCALAPPDATA 'looseloader\.tmp\unrelated.txt') 'not ours'

    # ---- Uninstall restores the replaced plugin; settings, logs and caches stay
    Invoke-Installer @{ GameDir = $game; Uninstall = $true }
    Assert-True ((Get-Hash (Join-Path $game 'SandLoader.asi')) -eq $priorAsi) 'uninstall restored the prior plugin'
    Assert-True (-not (Test-Path -LiteralPath (Join-Path $game 'SandLoader\SandLoaderCheck.exe')) -and -not (Test-Path -LiteralPath (Join-Path $game 'SandLoader\licenses'))) 'uninstall removed installed files'
    Assert-True ((Get-Hash (Join-Path $game 'SandLoader.ini')) -eq $iniHash) 'uninstall kept settings'
    foreach ($name in @('SandLoader.log', 'SandLoader.1.log', 'SandLoader\cache\rpf.cache', 'SandLoader\cache\buildcache', 'SandLoader\cache\loosedlc', 'SandLoader\cache\live', 'SandLoader.live', '.tmp\rpf.cache', 'SandLoader\install.json', 'dinput8.dll', 'GTA5_Enhanced.exe')) { Assert-True (Test-Path -LiteralPath (Join-Path $game $name)) "uninstall kept $name" }

    # ---- -Uninstall -Purge removes SandLoader-created data (current and old locations), never user mods or keys
    Invoke-Installer @{ GameDir = $game; Uninstall = $true; Purge = $true }
    foreach ($name in @('SandLoader.ini', 'SandLoader.log', 'SandLoader.1.log', 'SandLoader.log.1', 'SandLoader\cache', 'SandLoader.live', '.tmp', 'SandLoader\backup', 'SandLoader\install.json')) { Assert-True (-not (Test-Path -LiteralPath (Join-Path $game $name))) "purge removed $name" }
    Assert-True (-not (Test-Path -LiteralPath (Join-Path $env:LOCALAPPDATA 'SandLoader'))) 'purge removed the LOCALAPPDATA fallback cache'
    Assert-True (-not (Test-Path -LiteralPath (Join-Path $env:LOCALAPPDATA 'looseloader\.tmp\rpf.cache'))) 'purge removed the old LOCALAPPDATA fallback cache'
    Assert-True (Test-Path -LiteralPath (Join-Path $env:LOCALAPPDATA 'looseloader\.tmp\unrelated.txt')) 'purge kept unrelated LOCALAPPDATA files'
    Assert-True ((Get-UserData) -eq $userData) 'SandLoader\mods, mods and SandLoader.keys untouched'
    Assert-True ((@(Get-ChildItem -LiteralPath (Join-Path $game 'SandLoader') -Force | ForEach-Object { $_.Name }) -join ',') -eq 'mods') 'only SandLoader\mods is left in SandLoader\'
    Assert-True ((Get-Hash (Join-Path $game 'SandLoader.asi')) -eq $priorAsi -and (Test-Path -LiteralPath (Join-Path $game 'dinput8.dll'))) 'user plugin and ASI loader untouched'
    Assert-Throws { Invoke-Installer @{ GameDir = $game; Uninstall = $true } } 'was not found' 'uninstall without a record refuses'

    # ---- Upgrade from an install before the SandLoader folder: its record, backups and files beside the game
    $upgrade = Join-Path $root 'upgrade-game'
    New-Item -ItemType Directory -Path $upgrade -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $env:SystemRoot 'System32\PING.EXE') -Destination (Join-Path $upgrade 'GTA5_Enhanced.exe')
    Write-Text (Join-Path $upgrade 'SandLoader.backup\20250101-000000\SandLoader.asi') 'Plugin before the first install'
    Write-Text (Join-Path $upgrade 'SandLoader.asi') 'Old SandLoader plugin'
    Write-Text (Join-Path $upgrade 'SandLoaderCheck.exe') 'Old checker'
    Write-Text (Join-Path $upgrade 'SandLoader.licenses\zlib.txt') 'Old license text'
    Write-Text (Join-Path $upgrade 'SandLoaderConvert.dll') 'Old bridge, edited since'
    Write-Text (Join-Path $upgrade 'mods\Old\file.bin') 'mod left in the old folder'
    $oldFiles = @(
        [ordered]@{ path = 'SandLoader.asi'; sha256 = (Get-Hash (Join-Path $upgrade 'SandLoader.asi')); backup = 'SandLoader.backup/20250101-000000/SandLoader.asi'; backupSha256 = (Get-Hash (Join-Path $upgrade 'SandLoader.backup\20250101-000000\SandLoader.asi')) },
        [ordered]@{ path = 'SandLoaderCheck.exe'; sha256 = (Get-Hash (Join-Path $upgrade 'SandLoaderCheck.exe')); backup = $null; backupSha256 = $null },
        [ordered]@{ path = 'SandLoader.licenses/zlib.txt'; sha256 = (Get-Hash (Join-Path $upgrade 'SandLoader.licenses\zlib.txt')); backup = $null; backupSha256 = $null },
        [ordered]@{ path = 'SandLoaderConvert.dll'; sha256 = ('0' * 64); backup = $null; backupSha256 = $null })
    $oldRecord = [ordered]@{ schemaVersion = 1; product = 'SandLoader'; version = '0.0.1'; packageBuildDate = '2025-01-01T00:00:00Z'; installedAt = '2025-01-01T00:00:00Z'; files = $oldFiles }
    [IO.File]::WriteAllText((Join-Path $upgrade 'SandLoader.install.json'), ($oldRecord | ConvertTo-Json -Depth 6))
    Invoke-Installer @{ GameDir = $upgrade }
    foreach ($name in @('SandLoaderCheck.exe', 'SandLoader.licenses', 'SandLoader.install.json')) { Assert-True (-not (Test-Path -LiteralPath (Join-Path $upgrade $name))) "upgrade removed the old $name" }
    Assert-True ((Get-Content -LiteralPath (Join-Path $upgrade 'SandLoaderConvert.dll') -Raw) -eq 'Old bridge, edited since') 'upgrade kept a changed old file'
    foreach ($name in @('SandLoader\SandLoaderCheck.exe', 'SandLoader\licenses\zlib.txt', 'SandLoader\install.json', 'SandLoader\mods', 'mods\Old\file.bin')) { Assert-True (Test-Path -LiteralPath (Join-Path $upgrade $name)) "upgrade has $name" }
    $upgradeLog = Get-LogText
    Assert-True ($upgradeLog -match 'Mods found in the old location .+ SandLoader now reads' -and $upgradeLog -match 'move them to SandLoader\\mods \(the old folder is no longer read') 'installer and SandLoaderCheck report mods left in the old folder'
    Assert-True ($upgradeLog -match 'SandLoaderConvert\.dll beside the game executable is no longer used') 'installer reports the old bridge location'
    $upgradeRecord = Get-Content -LiteralPath (Join-Path $upgrade 'SandLoader\install.json') -Raw | ConvertFrom-Json
    $upgradeAsi = $upgradeRecord.files | Where-Object { $_.path -eq 'SandLoader.asi' }
    Assert-True ($upgradeAsi.backup -eq 'SandLoader.backup/20250101-000000/SandLoader.asi') 'upgrade kept the original backup reference'
    Assert-True ($upgradeRecord.files | Where-Object { $_.path -eq 'SandLoaderConvert.dll' }) 'upgrade still records the changed old file'
    Remove-Item -LiteralPath (Join-Path $upgrade 'SandLoaderConvert.dll') # As the installer advises.
    Invoke-Installer @{ GameDir = $upgrade; Uninstall = $true; Purge = $true }
    Assert-True ((Get-Content -LiteralPath (Join-Path $upgrade 'SandLoader.asi') -Raw) -eq 'Plugin before the first install') 'uninstall after upgrade restored the original plugin'
    Assert-True (-not (Test-Path -LiteralPath (Join-Path $upgrade 'SandLoader.backup')) -and (Test-Path -LiteralPath (Join-Path $upgrade 'mods\Old\file.bin'))) 'purge after upgrade removed the old backups, kept mods'

    # ---- Optional conversion bridge: packaged (with its license texts), installed and uninstalled only when built
    $builtBridge = Test-Path -LiteralPath (Join-Path $BuildDirectory 'SandLoaderConvert.dll') -PathType Leaf
    Assert-True ($builtBridge -eq ($paths -contains 'SandLoader/SandLoaderConvert.dll')) 'main package lists SandLoader\SandLoaderConvert.dll exactly when it was built'
    Assert-True ($builtBridge -eq ($paths -contains 'SandLoader/licenses/fivefury.txt') -and $builtBridge -eq ($paths -contains 'SandLoader/licenses/commonfury.txt')) 'FiveFury/CommonFury licenses ship with the bridge'
    foreach ($variant in @('with', 'without')) {
        $variantBuild = Join-Path $root "$variant-bridge\Release"
        New-Item -ItemType Directory -Path (Join-Path $variantBuild 'licenses') -Force | Out-Null
        foreach ($name in @('SandLoader.asi', 'SandLoaderCheck.exe')) { Copy-Item -LiteralPath (Join-Path $BuildDirectory $name) -Destination $variantBuild }
        Get-ChildItem -LiteralPath (Join-Path $BuildDirectory 'licenses') -File | Where-Object { $_.Name -notin @('fivefury.txt', 'commonfury.txt') } |
            ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $variantBuild 'licenses') }
        if ($variant -eq 'with') {
            # The real bridge when it was built, otherwise a stand-in: install.ps1 only copies and verifies it.
            if ($builtBridge) {
                Copy-Item -LiteralPath (Join-Path $BuildDirectory 'SandLoaderConvert.dll') -Destination $variantBuild
                foreach ($name in @('fivefury.txt', 'commonfury.txt')) { Copy-Item -LiteralPath (Join-Path $BuildDirectory "licenses\$name") -Destination (Join-Path $variantBuild 'licenses') }
            } else {
                Write-Text (Join-Path $variantBuild 'SandLoaderConvert.dll') 'conversion bridge stand-in'
                Assert-Throws { & (Join-Path $project 'package.ps1') -BuildDirectory $variantBuild -Destination (Join-Path $root 'bridge-no-license\SandLoader-GTAV') -SkipZip *>> $log } 'fivefury.txt' 'bridge without its license texts is not packaged'
                Write-Text (Join-Path $variantBuild 'licenses\fivefury.txt') 'Unlicense stand-in'
                Write-Text (Join-Path $variantBuild 'licenses\commonfury.txt') 'MIT stand-in'
            }
        }
        $variantPackage = Join-Path $root "$variant-bridge-package\SandLoader-GTAV"
        & (Join-Path $project 'package.ps1') -BuildDirectory $variantBuild -Destination $variantPackage -SkipZip *>> $log
        $variantManifest = Get-Content -LiteralPath (Join-Path $variantPackage 'manifest.json') -Raw | ConvertFrom-Json
        $bridgeEntry = $variantManifest.files | Where-Object { $_.path -eq 'SandLoader/SandLoaderConvert.dll' }
        $variantGame = Join-Path $root "$variant-bridge-game"
        New-Item -ItemType Directory -Path $variantGame -Force | Out-Null
        Copy-Item -LiteralPath (Join-Path $env:SystemRoot 'System32\PING.EXE') -Destination (Join-Path $variantGame 'GTA5_Enhanced.exe')
        Invoke-Installer @{ GameDir = $variantGame } (Join-Path $variantPackage 'install.ps1')
        $installedBridge = Join-Path $variantGame 'SandLoader\SandLoaderConvert.dll'
        if ($variant -eq 'with') {
            Assert-True ($bridgeEntry -and $bridgeEntry.optional -eq $true -and $bridgeEntry.kind -eq 'converter' -and $bridgeEntry.install -eq 'SandLoader/SandLoaderConvert.dll') 'bridge is an optional manifest entry'
            Assert-True (@($variantManifest.files | Where-Object { $_.path -in @('SandLoader/licenses/fivefury.txt', 'SandLoader/licenses/commonfury.txt') }).Count -eq 2) 'bridge license texts are listed'
            Assert-True ((Test-Path -LiteralPath $installedBridge) -and (Get-Hash $installedBridge) -eq $bridgeEntry.sha256) 'bridge installed and verified'
            Assert-True (-not (Test-Path -LiteralPath (Join-Path $variantGame 'SandLoaderConvert.dll'))) 'bridge not installed beside the game executable'
            Assert-True ((Test-Path -LiteralPath (Join-Path $variantGame 'SandLoader\licenses\fivefury.txt')) -and (Test-Path -LiteralPath (Join-Path $variantGame 'SandLoader\licenses\commonfury.txt'))) 'bridge licenses installed'
            Assert-True ((Get-LogText) -match 'SandLoader\\SandLoaderConvert\.dll is included') 'installer reports the bridge'
        } else {
            Assert-True (-not $bridgeEntry -and -not ($variantManifest.files | Where-Object { $_.path -like 'SandLoader/licenses/*fury.txt' })) 'no bridge entry or licenses without a built bridge'
            Assert-True (-not (Test-Path -LiteralPath $installedBridge)) 'nothing installed for the missing bridge'
        }
        Invoke-Installer @{ GameDir = $variantGame; Uninstall = $true } (Join-Path $variantPackage 'install.ps1')
        Assert-True (-not (Test-Path -LiteralPath $installedBridge) -and -not (Test-Path -LiteralPath (Join-Path $variantGame 'SandLoader.asi'))) "uninstall removed everything ($variant bridge)"
    }

    Write-Output 'PASS: SandLoader-folder staging/manifest and zip, WhatIf, running-game refusal, install+backup, idempotent reinstall, kept settings, corrupt and escaping manifests, auto-detection, uninstall restore, purge (current and old locations), upgrade from the old layout, optional conversion bridge'
    Remove-Item -LiteralPath $root -Recurse -Force
} finally {
    if ($process) { try { Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue } catch { } }
    $env:LOCALAPPDATA = $savedLocalAppData
}
