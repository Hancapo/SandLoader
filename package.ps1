# Stages the SandLoader release package from build outputs, writes manifest.json (SHA-256 + size of every file) and
# zips the end-user subset of it (see the zip step). Normally invoked by ./build.ps1 -Package; tests call it directly with -SkipZip to stage into a temp dir.
# Windows PowerShell 5.1 compatible.
param(
    [string]$BuildDirectory = (Join-Path $PSScriptRoot 'build/Release'),
    [string]$Destination = (Join-Path $PSScriptRoot 'dist/SandLoader-GTAV'),
    [string]$ZipPath = '',
    [switch]$SkipZip
)
$ErrorActionPreference = 'Stop'

# Enhanced 1.0.1158.16; the only build whose exact-build features are enabled (see docs/building.md).
$supportedExecutable = [ordered]@{
    name = 'GTA5_Enhanced.exe'
    build = '1.0.1158.16'
    sha256 = '69da07ff67d05e9ded11289e597e8b8dc5855b0a429c085f37d148dc267cb2c5'
    note = 'The loader runs on any Legacy or Enhanced build; exact-build Enhanced features stay off on other executables.'
}

function Get-ProjectVersion {
    $cmakeLists = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'CMakeLists.txt') -Raw
    $match = [regex]::Match($cmakeLists, 'project\(\s*SandLoader\s+VERSION\s+([0-9]+(\.[0-9]+)*)')
    if (-not $match.Success) { throw 'CMakeLists.txt does not declare project(SandLoader VERSION ...).' }
    return $match.Groups[1].Value
}

function Get-Sha256([string]$path) {
    return (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Test-ReparsePoint([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return $false }
    return [bool]((Get-Item -LiteralPath $path -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)
}

if (-not (Test-Path -LiteralPath $BuildDirectory -PathType Container)) { throw "Build directory not found: $BuildDirectory (run ./build.ps1 first)" }
$buildRoot = (Get-Item -LiteralPath $BuildDirectory).FullName.TrimEnd('\', '/')
$configuration = Split-Path $buildRoot -Leaf
$version = Get-ProjectVersion

# Package contents. Path = staged path, laid out like the game folder (docs/layout.md): everything but the ASI, its
# INI and its log in SandLoader/); Install = game-relative target written by install.ps1; $null = package-only file.
$sourceRoot = $PSScriptRoot
$entries = @(
    @{ Source = Join-Path $buildRoot 'SandLoader.asi'; Path = 'SandLoader.asi'; Kind = 'plugin'; Install = 'SandLoader.asi' },
    @{ Source = Join-Path $sourceRoot 'config/SandLoader.ini'; Path = 'SandLoader.ini'; Kind = 'config'; Install = 'SandLoader.ini'; PreserveExisting = $true },
    @{ Source = Join-Path $buildRoot 'SandLoaderCheck.exe'; Path = 'SandLoader/SandLoaderCheck.exe'; Kind = 'tool'; Install = 'SandLoader/SandLoaderCheck.exe' },
    @{ Source = Join-Path $sourceRoot 'config/mod.example.json'; Path = 'examples/My Graphics Mod/mod.json'; Kind = 'example'; Install = $null },
    # End-user guide; the repository README.md and docs/ are the developer reference.
    @{ Source = Join-Path $sourceRoot 'config/README.txt'; Path = 'README.txt'; Kind = 'doc'; Install = $null },
    @{ Source = Join-Path $sourceRoot 'install.ps1'; Path = 'install.ps1'; Kind = 'installer'; Install = $null }
)
# Third-party license texts for every bundled dependency, staged by the SandLoader post-build step.
$licenseRoot = Join-Path $buildRoot 'licenses'
$expectedLicenses = @('miniz.txt', 'minhook.txt', 'nlohmann-json.txt', 'zlib.txt', 'zopfli.txt')
# Optional Legacy asset-conversion bridge, present when ./build.ps1 built it (not with -NoConverter). Its FiveFury.NET
# (Unlicense) and CommonFury (MIT) license texts are staged beside it by build.ps1. install.ps1 installs and uninstalls it
# like every other manifest file; SandLoader works without it. The loader looks for it in SandLoader/ beside the ASI.
$converter = Join-Path $buildRoot 'SandLoaderConvert.dll'
if (Test-Path -LiteralPath $converter -PathType Leaf) {
    $entries += @{ Source = $converter; Path = 'SandLoader/SandLoaderConvert.dll'; Kind = 'converter'; Install = 'SandLoader/SandLoaderConvert.dll'; Optional = $true }
    $expectedLicenses += @('fivefury.txt', 'commonfury.txt')
}
foreach ($name in $expectedLicenses) {
    if (-not (Test-Path -LiteralPath (Join-Path $licenseRoot $name) -PathType Leaf)) { throw "Missing license text $licenseRoot\$name; the CMake post-build step did not run." }
}
foreach ($license in (Get-ChildItem -LiteralPath $licenseRoot -File | Sort-Object Name)) {
    $entries += @{ Source = $license.FullName; Path = "SandLoader/licenses/$($license.Name)"; Kind = 'license'; Install = "SandLoader/licenses/$($license.Name)" }
}

# Clean staging directory (idempotent). Refuse to remove a link.
$stageParent = Split-Path $Destination
if (-not (Test-Path -LiteralPath $stageParent)) { New-Item -ItemType Directory -Path $stageParent -Force | Out-Null }
$stageParent = (Get-Item -LiteralPath $stageParent).FullName.TrimEnd('\', '/')
$stage = Join-Path $stageParent (Split-Path $Destination -Leaf)
if (Test-Path -LiteralPath $stage) {
    if (Test-ReparsePoint $stage) { throw "Staging directory is a link; refusing to clean it: $stage" }
    Remove-Item -LiteralPath $stage -Recurse -Force
}
New-Item -ItemType Directory -Path $stage -Force | Out-Null

$files = @()
foreach ($entry in $entries) {
    if (-not (Test-Path -LiteralPath $entry.Source -PathType Leaf)) { throw "Required package file is missing: $($entry.Source)" }
    $target = Join-Path $stage ($entry.Path -replace '/', '\')
    $targetDirectory = Split-Path $target
    if (-not (Test-Path -LiteralPath $targetDirectory)) { New-Item -ItemType Directory -Path $targetDirectory -Force | Out-Null }
    Copy-Item -LiteralPath $entry.Source -Destination $target -Force
    $record = [ordered]@{
        path = $entry.Path
        kind = $entry.Kind
        size = (Get-Item -LiteralPath $target).Length
        sha256 = Get-Sha256 $target
        install = $entry.Install
    }
    if ($entry.PreserveExisting) { $record.preserveExisting = $true }
    if ($entry.Optional) { $record.optional = $true }
    $files += $record
}
$files = @($files | Sort-Object { $_.path })
# Empty mods folder so the package mirrors the game-folder layout (install.ps1 creates it in the game folder).
New-Item -ItemType Directory -Path (Join-Path $stage 'SandLoader\mods') -Force | Out-Null

$manifest = [ordered]@{
    schemaVersion = 1
    product = 'SandLoader'
    edition = 'GTAV'
    version = $version
    configuration = $configuration
    buildDate = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')
    supportedExecutable = $supportedExecutable
    files = $files
    # Game-relative paths from earlier releases that install.ps1 removes, after backing them up, only when the
    # file's SHA-256 equals the listed value. Each entry: { "path": "...", "sha256": "...", "reason": "..." }. Empty for now.
    retiredFiles = @()
}
$json = ($manifest | ConvertTo-Json -Depth 6) -replace "`r`n", "`n"
[IO.File]::WriteAllText((Join-Path $stage 'manifest.json'), $json + "`n")

$zipResult = ''
if (-not $SkipZip) {
    if (-not $ZipPath) { $ZipPath = Join-Path $stageParent "$(Split-Path $stage -Leaf)-$version.zip" }
    $ZipPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($ZipPath)
    if (Test-Path -LiteralPath $ZipPath) { Remove-Item -LiteralPath $ZipPath -Force }
    # The zip is the end-user download: what goes into the game folder (SandLoader.asi, SandLoader.ini and the SandLoader
    # folder with the bridge and an empty mods folder), plus README.txt and the example. The installer, manifest.json,
    # SandLoaderCheck.exe and the license texts (SandLoader/licenses/) stay in the staged folder only.
    $zipFiles = @('SandLoader.asi', 'SandLoader.ini', 'SandLoader/SandLoaderConvert.dll', 'README.txt', 'examples/My Graphics Mod/mod.json')
    $root = Split-Path $stage -Leaf
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::Open($ZipPath, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($path in $zipFiles) {
            $source = Join-Path $stage ($path -replace '/', '\')
            if (Test-Path -LiteralPath $source -PathType Leaf) {
                [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $source, "$root/$path", [IO.Compression.CompressionLevel]::Optimal) | Out-Null
            }
        }
        $zip.CreateEntry("$root/SandLoader/mods/") | Out-Null
    } finally { $zip.Dispose() }
    $zipResult = $ZipPath
}

Write-Host "Staged SandLoader $version ($configuration) package: $stage"
Write-Host "  files: $($files.Count) + manifest.json"
if ($zipResult) { Write-Host "  archive: $zipResult" }
