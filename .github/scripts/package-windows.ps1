param(
    [Parameter(Mandatory = $true)][string]$Source,
    [Parameter(Mandatory = $true)][string]$Build,
    [Parameter(Mandatory = $true)][ValidateSet("x86", "x64")][string]$Architecture,
    [Parameter(Mandatory = $true)][string]$Destination
)
$ErrorActionPreference = 'Stop'
$root = Resolve-Path $Source
$versionText = Get-Content (Join-Path $root 'CMakeLists.txt') -Raw
$versionMatch = [regex]::Match($versionText, 'project\(GoodBoy VERSION ([0-9]+\.[0-9]+\.[0-9]+)')
if (-not $versionMatch.Success) {
    throw 'Cannot determine GoodBoy version'
}
$version = $versionMatch.Groups[1].Value
if ($env:GOODBOY_RELEASE_TAG) {
    $tagMatch = [regex]::Match($env:GOODBOY_RELEASE_TAG, '^v?([0-9]+\.[0-9]+\.[0-9]+)$')
    if (-not $tagMatch.Success) { throw 'Invalid release tag' }
    if ($tagMatch.Groups[1].Value -ne $version) { throw "Release tag does not match CMake version $version" }
}
$expectedMachine = if ($Architecture -eq 'x86') { 0x014c } else { 0x8664 }
$releaseDir = Join-Path $Build 'Release'
function Assert-PEArchitecture([string]$Path) {
    $stream = [System.IO.File]::OpenRead((Resolve-Path $Path).Path)
    $reader = [System.IO.BinaryReader]::new($stream)
    try {
        if ($reader.ReadUInt16() -ne 0x5a4d) { throw "Not an MZ executable: $Path" }
        $stream.Position = 0x3c
        $stream.Position = $reader.ReadUInt32()
        if ($reader.ReadUInt32() -ne 0x00004550) { throw "Not a PE executable: $Path" }
        $machine = $reader.ReadUInt16()
        if ($machine -ne $expectedMachine) {
            throw ('{0}: unexpected machine 0x{1:x4}, expected 0x{2:x4}' -f $Path,$machine,$expectedMachine)
        }
        Write-Host ('{0}: machine 0x{1:x4}' -f $Path,$machine)
    }
    finally { $reader.Dispose() }
}
Assert-PEArchitecture (Join-Path $releaseDir 'GoodBoy.exe')
Assert-PEArchitecture (Join-Path $releaseDir 'SDL3.dll')
$files = @('GoodBoy.exe', 'SDL3.dll', 'SDL3-LICENSE.txt', 'Dear-ImGui-LICENSE.txt') |
    ForEach-Object { (Resolve-Path (Join-Path $releaseDir $_)).Path }
$files += (Resolve-Path (Join-Path $root 'README.md')).Path
$files += (Resolve-Path (Join-Path $root 'goodboy.conf.example')).Path
New-Item -ItemType Directory -Force $Destination | Out-Null
$zip = Join-Path $Destination "GoodBoy-$version-windows-$Architecture.zip"
Compress-Archive -Path $files -DestinationPath $zip -Force
$hash = (Get-FileHash -Algorithm SHA256 $zip).Hash.ToLowerInvariant()
"$hash  $([IO.Path]::GetFileName($zip))" | Set-Content -Encoding ascii "$zip.sha256"
