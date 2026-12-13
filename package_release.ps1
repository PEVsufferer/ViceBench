# SPDX-License-Identifier: GPL-3.0-or-later
# Bundles the Release build into dist/ViceBench-v<version>-win64.zip
param(
    [string]$Version
)
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
if (-not $Version) {
    $header = Get-Content (Join-Path $root "build/gen/version.h") -Raw
    if ($header -notmatch 'VICEBENCH_VERSION_STRING "([^"]+)"') { throw "No version in build/gen/version.h (configure the build first)" }
    $Version = "v" + $Matches[1]
}
# The license files travel with the binary, as their terms require.
$files = @(
    (Join-Path $root "build/Release/ViceBench.exe"),
    (Join-Path $root "LICENSE"),
    (Join-Path $root "THIRD_PARTY_NOTICES.md"),
    (Join-Path $root "README.md"),
    (Join-Path $root "Run-ViceBench.bat")
)
foreach ($f in $files) {
    if (-not (Test-Path $f)) { throw "Missing required file: $f (run the Release build first)" }
}

$dist = Join-Path $root "dist"
New-Item -ItemType Directory -Force $dist | Out-Null
$zip = Join-Path $dist "ViceBench-$Version-win64.zip"
Compress-Archive -Path $files -DestinationPath $zip -Force

$sumsPath = Join-Path $dist "SHA256SUMS.txt"
# LICENSE is listed too, so the extracted copy can be checked against the release.
@($zip, $files[1]) | ForEach-Object { "{0}  {1}" -f (Get-FileHash $_ -Algorithm SHA256).Hash.ToLower(), (Split-Path $_ -Leaf) } |
    Set-Content -Encoding ascii $sumsPath
Write-Host "Created $zip"
Get-Content $sumsPath | ForEach-Object { Write-Host $_ }
