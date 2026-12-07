# Assemble dist\release\BuildSwap-<version>-source.zip from an allow-list.
# -Repo fills dist\github\BuildSwap instead: the same files plus .gitignore and
# .gitattributes, without SHA256.txt and the friends-only README parts. The folder
# is regenerated: everything in it except .git is replaced, so edit the project.
# Never includes game files, third-party binaries, saves, profiles, logs,
# backups, research notes or anything with a local user path.
param([string]$Version = '0.4.1', [switch]$Repo)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$target = if ($Repo) { Join-Path $root 'dist\github\BuildSwap' } else { Join-Path $root "dist\release\BuildSwap-$Version-source" }
if (Test-Path -LiteralPath $target) {
    Get-ChildItem -LiteralPath $target -Force | Where-Object { $_.Name -ne '.git' } | Remove-Item -Recurse -Force
}
$include = @('README.md', 'build.ps1', 'src', 'tests\core_tests.cpp', 'tests\fixtures', 'release-src',
    'tools\make_release.ps1', 'tools\make_source.ps1', 'tools\test_release_scripts.ps1', 'third_party')
if (Test-Path -LiteralPath (Join-Path $root 'LICENSE')) { $include += 'LICENSE' }
$sourceTypes = '.cpp', '.hpp', '.h', '.c', '.def', '.ps1', '.cmd', '.ini', '.txt', '.md', '.part', '.builds', '.pending', '.inl'
foreach ($item in $include) {
    $from = Join-Path $root $item
    if (-not (Test-Path -LiteralPath $from)) { throw "Missing $item" }
    $files = if ((Get-Item -LiteralPath $from).PSIsContainer) { @(Get-ChildItem -LiteralPath $from -Recurse -File) } else { @(Get-Item -LiteralPath $from) }
    foreach ($file in $files) {
        $relative = $file.FullName.Substring($root.Length + 1)
        if ($Repo -and $relative -like 'release-src\third-party\*') { continue }   # friends' archive only
        if ($file.Extension -notin $sourceTypes -and $file.Name -notin 'LICENSE', 'AUTHORS') { throw "Not a source file: $relative" }
        $destination = Join-Path $target $relative
        New-Item -ItemType Directory -Path (Split-Path $destination -Parent) -Force | Out-Null
        Copy-Item -LiteralPath $file.FullName -Destination $destination
    }
}
if ($Repo) {
    [IO.File]::WriteAllLines("$target\.gitignore", [string[]]@('/dist/', '/tools/zig-*/', '/tests/core-temp/', '*.zip'))
    # Test profiles are binary: line-ending conversion would break the tests.
    # No text rules: files uploaded through the website keep their CRLF bytes,
    # and an explicit eol rule would show them as modified in every clone.
    [IO.File]::WriteAllLines("$target\.gitattributes", [string[]]@('*.builds binary', '*.pending binary'))
}
$latin = [Text.Encoding]::GetEncoding(28591)
# Assembled from parts so that this script does not match its own patterns.
$personal = '(?i)[A-Za-z]:[\\/]+' + 'Users[\\/]|' + [regex]::Escape($env:USERNAME) + '[\\/]|' + 'Steam' + 'Library|' +
    '\\' + 'backups\\20|' + '@' + 'gmail|' + '[a-z0-9._-]+@[a-z0-9-]+\.(ru|com|net)\b'
$actual = @(Get-ChildItem -LiteralPath $target -Recurse -File -Force | Where-Object { $_.FullName -notlike "$target\.git\*" } |
    ForEach-Object { $_.FullName.Substring($target.Length + 1) })
foreach ($name in $actual) {
    $bytes = [IO.File]::ReadAllBytes((Join-Path $target $name))
    $text = $latin.GetString($bytes) + [Text.Encoding]::UTF8.GetString($bytes)
    if ($name -notlike 'third_party\*' -and $text -match $personal) { throw "Personal data or a local path inside $name : $($Matches[0])" }
}
if ($Repo) {
    Write-Output ("Repository folder: $target, " + $actual.Count + ' files')
    return
}
$lines = foreach ($name in ($actual | Sort-Object)) { (Get-FileHash -LiteralPath (Join-Path $target $name) -Algorithm SHA256).Hash + '  ' + $name }
[IO.File]::WriteAllLines("$target\SHA256.txt", $lines)
$zip = "$target.zip"
if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
Compress-Archive -Path $target -DestinationPath $zip
Write-Output ("Source: $zip, " + $actual.Count + ' files')
Write-Output ('zip SHA256 ' + (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash)
