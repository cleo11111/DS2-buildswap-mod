# Assemble dist\release\BuildSwap-<version> and its zip from already built files.
# Public build: no Mod Engine, ds2s_memfix, game files, profiles or logs. -WithRequired
# makes a separate archive for friends with the third-party files and their credits.
# -RequiredFrom: a folder with exactly the tested dinput8.dll, ds2s_memfix.dll and
# modengine.ini (chain "\ds2s_memfix.dll"); their hash prefixes are checked below.
param([string]$Version = '0.4.1', [switch]$WithRequired, [string]$RequiredFrom = '')
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$source = Join-Path $root 'release-src'
if ($WithRequired -and -not (Test-Path -LiteralPath "$source\third-party")) { throw 'The friends variant needs release-src\third-party, which is not part of the public sources.' }
$target = Join-Path $root ("dist\release\BuildSwap-$Version" + $(if ($WithRequired) { '-for-friends' } else { '' }))
if (Test-Path -LiteralPath $target) { Remove-Item -LiteralPath $target -Recurse -Force }
New-Item -ItemType Directory -Path "$target\files", "$target\LICENSES" -Force | Out-Null
$bom = New-Object Text.UTF8Encoding($true)
foreach ($file in Get-ChildItem -LiteralPath $source -File) {
    $text = [IO.File]::ReadAllText($file.FullName) -replace "`r`n", "`n"
    if ($file.Name -like 'README_*') {
        $block = [regex]::Match($text, '(?s)\[\[FILES\]\]\n(.*?)\[\[/FILES\]\]\n')
        if (-not $block.Success) { throw "README block missing: $($file.Name)" }
        $inner = $block.Groups[1].Value
        if ($WithRequired) { $inner = [IO.File]::ReadAllText((Join-Path $source ('third-party\' + $file.BaseName + '.part'))) -replace "`r`n", "`n" }
        $text = $text.Remove($block.Index, $block.Length).Insert($block.Index, $inner)
    }
    $text = $text -replace "`n", "`r`n"
    if ($file.Extension -eq '.cmd') { [IO.File]::WriteAllText((Join-Path $target $file.Name), $text, [Text.Encoding]::ASCII) }
    elseif ($file.Name -eq 'BuildSwap.ini') { [IO.File]::WriteAllText((Join-Path "$target\files" $file.Name), $text, [Text.Encoding]::ASCII) }
    else { [IO.File]::WriteAllText((Join-Path $target $file.Name), $text, $bom) }   # PowerShell 5.1 needs the BOM for Russian
}
Copy-Item -LiteralPath "$root\dist\BuildSwap.dll", "$root\dist\BuildSwapLoader.dll" -Destination "$target\files"
Copy-Item -LiteralPath "$root\third_party\minhook\LICENSE.txt" -Destination "$target\LICENSES\MinHook-BSD-2-Clause.txt"
Copy-Item -LiteralPath "$root\third_party\META-LICENSE.txt" -Destination "$target\LICENSES\DS2S-META-MIT.txt"
$allowed = 'Common.ps1', 'Install.cmd', 'Install.ps1', 'README_EN.txt', 'README_RU.txt', 'Uninstall.cmd', 'Uninstall.ps1',
    'files\BuildSwap.dll', 'files\BuildSwap.ini', 'files\BuildSwapLoader.dll', 'LICENSES\DS2S-META-MIT.txt', 'LICENSES\MinHook-BSD-2-Clause.txt'
if ($WithRequired) {
    if (-not $RequiredFrom) { throw 'Pass -RequiredFrom: the folder with dinput8.dll, ds2s_memfix.dll and modengine.ini' }
    New-Item -ItemType Directory -Path "$target\required" | Out-Null
    $third = @(@("$RequiredFrom\dinput8.dll", 'dinput8.dll', '54D63471B97061809666'),
        @("$RequiredFrom\ds2s_memfix.dll", 'ds2s_memfix.dll', '52777B934135713D03CA'),
        @("$RequiredFrom\modengine.ini", 'modengine.ini', '97806F750D0370943086'))
    foreach ($item in $third) {
        if (-not (Get-FileHash -LiteralPath $item[0] -Algorithm SHA256).Hash.StartsWith($item[2])) { throw "Unexpected third-party file: $($item[1])" }
        Copy-Item -LiteralPath $item[0] -Destination "$target\required\$($item[1])"
        $allowed += "required\$($item[1])"
    }
}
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
