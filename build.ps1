param([ValidateSet('Debug', 'Release')][string]$Configuration = 'Release', [switch]$Package,
    # Skip the optional Legacy asset-conversion bridge (converter/, SandLoaderConvert.dll). SandLoader never requires it.
    [switch]$NoConverter,
    # FiveFury.NET checkout for the bridge; default: $env:SANDLOADER_FIVEFURY_DIR, then %USERPROFILE%\Documents\FiveFury.NET.
    [string]$FiveFuryDir = '')
$ErrorActionPreference = 'Stop'
$cmakeCommand = Get-Command cmake -ErrorAction SilentlyContinue
$vswherePath = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
if ($cmakeCommand) {
    $cmakePath = $cmakeCommand.Source
} else {
    if (-not (Test-Path -LiteralPath $vswherePath)) { throw 'Install Visual Studio 2022 C++ Build Tools with CMake.' }
    $vsPath = & $vswherePath -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vsPath) { throw 'Visual Studio C++ tools were not found.' }
    $cmakePath = Join-Path $vsPath 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
}
$ctestPath = Join-Path (Split-Path $cmakePath) 'ctest.exe'

# Publishes converter/SandLoaderConvert.csproj (NativeAOT) and stages SandLoaderConvert.dll, the FiveFury.NET/CommonFury
# license texts and the FiveFury-generated test fixtures in the build directory. Returns $false (with a warning) when the
# .NET SDK or FiveFury.NET is missing; a failing publish with both present is an error.
function Build-Converter([string]$outputDirectory) {
    $dotnet = Get-Command dotnet -ErrorAction SilentlyContinue
    $fiveFury = if ($FiveFuryDir) { $FiveFuryDir } elseif ($env:SANDLOADER_FIVEFURY_DIR) { $env:SANDLOADER_FIVEFURY_DIR } else { Join-Path $env:USERPROFILE 'Documents/FiveFury.NET' }
    if (-not $dotnet) { Write-Warning 'Conversion bridge skipped: the .NET SDK (dotnet) was not found.'; return $false }
    if (-not (Test-Path -LiteralPath (Join-Path $fiveFury 'FiveFury/FiveFury.csproj') -PathType Leaf)) {
        Write-Warning "Conversion bridge skipped: FiveFury.NET was not found at $fiveFury (pass -FiveFuryDir or set SANDLOADER_FIVEFURY_DIR)."
        return $false
    }
    $fiveFury = (Get-Item -LiteralPath $fiveFury).FullName
    $artifacts = Join-Path $PSScriptRoot 'build/converter'
    # The NativeAOT linker setup (vcvarsall) expects vswhere.exe on PATH.
    $savedPath = $env:PATH
    $env:PATH = (Split-Path $vswherePath) + ';' + $env:PATH
    try {
        & $dotnet.Source publish (Join-Path $PSScriptRoot 'converter/SandLoaderConvert.csproj') -c Release "-p:ArtifactsPath=$artifacts" "-p:FiveFuryDir=$fiveFury" -nologo | Out-Host
        if ($LASTEXITCODE -ne 0) { throw 'SandLoaderConvert.dll (NativeAOT) publish failed.' }
        # Synthetic Legacy fixtures for sandloader_convert_real, written through FiveFury.NET's managed API.
        & $dotnet.Source run --project (Join-Path $PSScriptRoot 'tests/convert-fixtures/MakeConvertFixtures.csproj') -c Release `
            "-p:ArtifactsPath=$(Join-Path $PSScriptRoot 'build/convert-fixtures-tool')" "-p:FiveFuryDir=$fiveFury" '--' (Join-Path $PSScriptRoot 'build/convert-fixtures') | Out-Host
        if ($LASTEXITCODE -ne 0) { throw 'Conversion test fixtures could not be generated.' }
    } finally { $env:PATH = $savedPath }
    $dll = Join-Path $artifacts 'publish/SandLoaderConvert/release_win-x64/SandLoaderConvert.dll'
    Copy-Item -LiteralPath $dll -Destination (Join-Path $outputDirectory 'SandLoaderConvert.dll') -Force
    $licenses = Join-Path $outputDirectory 'licenses'
    New-Item -ItemType Directory -Path $licenses -Force | Out-Null
    # FiveFury.NET: Unlicense. CommonFury: MIT OR Unlicense; SandLoader redistributes it under MIT.
    Copy-Item -LiteralPath (Join-Path $fiveFury 'LICENSE') -Destination (Join-Path $licenses 'fivefury.txt') -Force
    Copy-Item -LiteralPath (Join-Path $fiveFury 'external/CommonFury/LICENSE-MIT') -Destination (Join-Path $licenses 'commonfury.txt') -Force
    Write-Host ("Built SandLoaderConvert.dll ({0:N0} bytes) from FiveFury.NET at {1}" -f (Get-Item -LiteralPath $dll).Length, $fiveFury)
    return $true
}

Push-Location $PSScriptRoot
try {
    & $cmakePath --preset windows
    if ($LASTEXITCODE -ne 0) { throw 'CMake configuration failed.' }
    & $cmakePath --build build --config $Configuration
    if ($LASTEXITCODE -ne 0) { throw 'C++ build failed.' }
    $outputDirectory = Join-Path $PSScriptRoot "build/$Configuration"
    $converterBuilt = $false
    if (-not $NoConverter) { $converterBuilt = Build-Converter $outputDirectory }
    if (-not $converterBuilt) {
        # The build directory (and so a -Package release) reflects this run: no bridge, no stale copy of an older one.
        foreach ($stale in @('SandLoaderConvert.dll', 'licenses/fivefury.txt', 'licenses/commonfury.txt')) {
            $path = Join-Path $outputDirectory $stale
            if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Force }
        }
        Write-Host 'SandLoaderConvert.dll not built: Legacy asset conversion is unavailable in this build (SandLoader works without it).'
    }
    & $ctestPath --test-dir build -C $Configuration --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw 'Tests failed.' }
    Write-Host "Built and tested SandLoader: $PSScriptRoot/build/$Configuration/SandLoader.asi"
    if ($Package) {
        # dist/SandLoader-GTAV/ plus manifest.json, zipped to dist/SandLoader-GTAV-<version>.zip.
        & (Join-Path $PSScriptRoot 'package.ps1') -BuildDirectory (Join-Path $PSScriptRoot "build/$Configuration")
    }
} finally { Pop-Location }
