# Assemble dist\release\BuildSwap-<version> and its zip from already built files.
# Only our own files and the licenses: no game files, other mods, profiles or logs.
param([string]$Version = '1.0.0')
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$source = Join-Path $root 'release-src'
$target = Join-Path $root "dist\release\BuildSwap-$Version"
if (Test-Path -LiteralPath $target) { Remove-Item -LiteralPath $target -Recurse -Force }
New-Item -ItemType Directory -Path "$target\files", "$target\LICENSES" -Force | Out-Null
$bom = New-Object Text.UTF8Encoding($true)
foreach ($file in Get-ChildItem -LiteralPath $source -File) {
    $text = [IO.File]::ReadAllText($file.FullName) -replace "`r`n", "`n"
    if ($file.Name -like 'README_*' -and -not $text.StartsWith("BuildSwap $Version ")) { throw "Another version in $($file.Name)" }
    $text = $text -replace "`n", "`r`n"
    if ($file.Extension -eq '.cmd') { [IO.File]::WriteAllText((Join-Path $target $file.Name), $text, [Text.Encoding]::ASCII) }
    elseif ($file.Name -eq 'BuildSwap.ini') { [IO.File]::WriteAllText((Join-Path "$target\files" $file.Name), $text, [Text.Encoding]::ASCII) }
    else { [IO.File]::WriteAllText((Join-Path $target $file.Name), $text, $bom) }   # PowerShell 5.1 needs the BOM for Russian
}
Copy-Item -LiteralPath "$root\dist\BuildSwap.dll", "$root\dist\dinput8.dll" -Destination "$target\files"
Copy-Item -LiteralPath "$root\third_party\minhook\LICENSE.txt" -Destination "$target\LICENSES\MinHook-BSD-2-Clause.txt"
Copy-Item -LiteralPath "$root\third_party\META-LICENSE.txt" -Destination "$target\LICENSES\DS2S-META-MIT.txt"
$allowed = 'Common.ps1', 'Install.cmd', 'Install.ps1', 'README_EN.txt', 'README_RU.txt', 'Uninstall.cmd', 'Uninstall.ps1',
    'files\BuildSwap.dll', 'files\BuildSwap.ini', 'files\dinput8.dll', 'LICENSES\DS2S-META-MIT.txt', 'LICENSES\MinHook-BSD-2-Clause.txt'
$actual = @(Get-ChildItem -LiteralPath $target -Recurse -File | ForEach-Object { $_.FullName.Substring($target.Length + 1) })
if (Compare-Object $allowed $actual) { throw ('Unexpected release contents: ' + ($actual -join ', ')) }
foreach ($name in $actual) {   # no local paths or user names in anything handed out
    $content = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes((Join-Path $target $name)))
    if ($content -match '[A-Za-z]:[\\/]Users[\\/]' -or $content -match ('(?i)[\\/]' + [regex]::Escape($env:USERNAME) + '[\\/]')) { throw "Local path inside $name" }
}
$lines = foreach ($name in ($actual | Sort-Object)) { (Get-FileHash -LiteralPath (Join-Path $target $name) -Algorithm SHA256).Hash + '  ' + $name }
[IO.File]::WriteAllLines("$target\SHA256.txt", $lines)
$zip = "$target.zip"
if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
Compress-Archive -Path $target -DestinationPath $zip
Write-Output "Release: $zip"
Write-Output ('zip SHA256 ' + (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash)
