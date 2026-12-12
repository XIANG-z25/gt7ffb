# Builds gt7ffb and packs dist\GT7FFB-v<Version>.zip with
#   gt7ffb.exe, gt7ffb.dll, the files in package\, the source (source\build.bat, source\src\) and SHA256SUMS.txt.
# The version in package\gt7ffb.ini and in the manual's title must already say v<Version>.
#   powershell -ExecutionPolicy Bypass -File tools\make-release.ps1 -Version 1.3
param([Parameter(Mandatory = $true)][string]$Version)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$name = "GT7FFB-v$Version"
$dist = Join-Path $root 'dist'
$stage = Join-Path $dist $name
$zip = "$stage.zip"
if ((Test-Path $stage) -or (Test-Path $zip)) { throw "$stage(.zip) already exists" }

# the version must be the same everywhere
$ini = [IO.File]::ReadAllText((Join-Path $root 'package\gt7ffb.ini'))
if (-not $ini.Contains("(gt7ffb v$Version)")) { throw "package\gt7ffb.ini does not say gt7ffb v$Version" }
$manual = Get-ChildItem (Join-Path $root 'package') -Filter '*.txt' | Select-Object -First 1
$title = [IO.File]::ReadAllLines($manual.FullName)[0]
if (-not $title.Contains("gt7ffb v$Version")) { throw "$($manual.Name) does not say gt7ffb v$Version" }

New-Item -ItemType Directory -Force $stage | Out-Null
& (Join-Path $root 'build.bat') $stage
if ($LASTEXITCODE) { throw 'build failed' }
& (Join-Path $root 'build\selftest.exe') | Select-Object -Last 1
if ($LASTEXITCODE) { throw 'selftest failed' }

Copy-Item (Join-Path $root 'package\*') $stage
New-Item -ItemType Directory (Join-Path $stage 'source\src') | Out-Null
Copy-Item (Join-Path $root 'build.bat') (Join-Path $stage 'source')
Copy-Item (Join-Path $root 'src\*') (Join-Path $stage 'source\src')

$files = Get-ChildItem $stage -Recurse -File |
    ForEach-Object { $_.FullName.Substring($stage.Length + 1).Replace('\', '/') } |
    Sort-Object { $_ } -Culture ([Globalization.CultureInfo]::InvariantCulture)
$utf8 = New-Object Text.UTF8Encoding $false
$sums = foreach ($rel in $files) {
    "$((Get-FileHash -LiteralPath (Join-Path $stage $rel) -Algorithm SHA256).Hash)  $rel"
}
[IO.File]::WriteAllText((Join-Path $stage 'SHA256SUMS.txt'), ($sums -join "`r`n") + "`r`n", $utf8)

# zip: forward slashes, UTF-8 names, one top folder
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$fs = [IO.File]::Open($zip, 'CreateNew')
$za = New-Object IO.Compression.ZipArchive($fs, [IO.Compression.ZipArchiveMode]::Create, $false, [Text.Encoding]::UTF8)
foreach ($rel in @($files) + 'SHA256SUMS.txt') {
    [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($za, (Join-Path $stage $rel), "$name/$rel",
        [IO.Compression.CompressionLevel]::Optimal)
}
$za.Dispose()
$fs.Dispose()

# check: unpack and compare every file
$check = Join-Path $dist "$name-check"
if (Test-Path $check) { Remove-Item $check -Recurse -Force }
[IO.Compression.ZipFile]::ExtractToDirectory($zip, $check)
foreach ($rel in @($files) + 'SHA256SUMS.txt') {
    $a = (Get-FileHash -LiteralPath (Join-Path $stage $rel)).Hash
    $b = (Get-FileHash -LiteralPath (Join-Path (Join-Path $check $name) $rel)).Hash
    if ($a -ne $b) { throw "zip check failed: $rel" }
}
Remove-Item $check -Recurse -Force
"{0}  {1} bytes, {2} files" -f $zip, (Get-Item $zip).Length, ($files.Count + 1)
