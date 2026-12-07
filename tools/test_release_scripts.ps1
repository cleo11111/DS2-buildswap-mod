# Exercise Install/Uninstall on a disposable copy of the game folder only.
param([Parameter(Mandatory)][string]$Fake, [string]$Release = '')
$ErrorActionPreference = 'Stop'
if (-not $Release) { $Release = Join-Path (Split-Path $PSScriptRoot -Parent) 'dist\release\BuildSwap-0.4.1' }
$game = Join-Path $Fake 'Game'; $old = Join-Path $Fake 'old'; $data = Join-Path $Fake 'data'
if ($Fake -notmatch 'scratchpad|\\Temp\\') { throw 'Only a temporary folder may be used' }
$ini = Join-Path $game 'modengine.ini'
$original = [IO.File]::ReadAllBytes($ini)
$failures = 0
function Check([bool]$Good, [string]$Name) { if ($Good) { Write-Output "PASS $Name" } else { $script:failures++; Write-Output "FAIL $Name" } }
function Run([string]$Script, [string[]]$Arguments) {
    $ErrorActionPreference = 'Continue'   # 5.1 wraps native stderr in error records
    # The real game may be open: this test only touches the disposable copy.
    $call = "function Get-CimInstance { }; & '" + (Join-Path $Release $Script) + "' " + (($Arguments | ForEach-Object { if ($_ -like '-*') { $_ } else { "'" + $_ + "'" } }) -join ' ')
    $script:output = (& powershell.exe -NoProfile -ExecutionPolicy Bypass -Command $call 2>&1 | Out-String)
    return $LASTEXITCODE
}
function Same([byte[]]$A, [byte[]]$B) { return [Convert]::ToBase64String($A) -eq [Convert]::ToBase64String($B) }
function SetIni([string]$From, [string]$To) {
    $latin = [Text.Encoding]::GetEncoding(28591)
    [IO.File]::WriteAllBytes($ini, $latin.GetBytes($latin.GetString($original).Replace($From, $To)))
}
$arguments = @('-GameFolder', $game, '-DataFolder', $data)

# Refusals must leave the folder untouched.
SetIni 'blockNetworkAccess=1' 'blockNetworkAccess=0'
Check ((Run 'Install.ps1' $arguments) -ne 0 -and -not (Test-Path (Join-Path $game 'BuildSwap'))) 'online mode refused'
SetIni '"\ds2s_memfix.dll"' '"\other.dll"'
Check ((Run 'Install.ps1' $arguments) -ne 0 -and -not (Test-Path (Join-Path $game 'BuildSwapLoader.dll'))) 'foreign chain DLL refused'
[IO.File]::WriteAllBytes($ini, $original)
Rename-Item (Join-Path $game 'ds2s_memfix.dll') 'hidden.dll'
if (Test-Path (Join-Path $Release 'required')) {
    # The friends' archive supplies the missing file instead of refusing.
    Check ((Run 'Install.ps1' $arguments) -eq 0 -and (Get-FileHash (Join-Path $game 'ds2s_memfix.dll')).Hash -eq (Get-FileHash (Join-Path $game 'hidden.dll')).Hash) 'missing memfix supplied'
    Remove-Item (Join-Path $game 'ds2s_memfix.dll'), (Join-Path $game 'BuildSwapLoader.dll')
    Remove-Item (Join-Path $game 'BuildSwap'), $data -Recurse -Force
    [IO.File]::WriteAllBytes($ini, $original)
} else {
    Check ((Run 'Install.ps1' $arguments) -ne 0 -and (Same $original ([IO.File]::ReadAllBytes($ini)))) 'missing memfix refused'
}
Rename-Item (Join-Path $game 'hidden.dll') 'ds2s_memfix.dll'
$exe = Join-Path $game 'DarkSoulsII.exe'
$stream = [IO.File]::Open($exe, 'Open', 'ReadWrite'); $stream.Seek(-1, 'End') | Out-Null; $last = $stream.ReadByte(); $stream.Seek(-1, 'End') | Out-Null; $stream.WriteByte(($last -bxor 1)); $stream.Close()
Check ((Run 'Install.ps1' $arguments) -ne 0 -and (Same $original ([IO.File]::ReadAllBytes($ini)))) 'other game version refused'
$stream = [IO.File]::Open($exe, 'Open', 'ReadWrite'); $stream.Seek(-1, 'End') | Out-Null; $stream.WriteByte($last); $stream.Close()

# Install with imported builds.
Check ((Run 'Install.ps1' ($arguments + @('-ImportProfilesFrom', $old))) -eq 0) 'install'
if ($script:failures) { Write-Output $script:output }
$oldFiles = @(Get-ChildItem $old -Recurse -File)
$same = $true
foreach ($file in $oldFiles) {
    $copy = $data + $file.FullName.Substring($old.Length)
    if (-not (Test-Path -LiteralPath $copy) -or (Get-FileHash $copy).Hash -ne (Get-FileHash $file.FullName).Hash) { $same = $false }
}
Check ($same -and $oldFiles.Count -gt 0) "all $($oldFiles.Count) profiles imported exactly"
$latin = [Text.Encoding]::GetEncoding(28591)
$expected = $latin.GetBytes($latin.GetString($original).Replace('"\ds2s_memfix.dll"', '"\BuildSwapLoader.dll"'))
Check (Same $expected ([IO.File]::ReadAllBytes($ini))) 'only the chain value of modengine.ini changed'
Check (@(Get-ChildItem (Join-Path $data 'install-backup') -Filter *.ini).Count -eq 1) 'old modengine.ini backed up'
Check ([IO.File]::ReadAllText((Join-Path $game 'BuildSwap\BuildSwap.ini')).Contains("DataFolder=$data")) 'data folder written to the settings'
Check ((Run 'Install.ps1' ($arguments + @('-ImportProfilesFrom', $old))) -ne 0) 'a second import over existing builds refused'
Check ((Run 'Install.ps1' $arguments) -eq 0) 'update keeps working'
Check ((Run 'Install.ps1' @('-GameFolder', $game)) -eq 0 -and [IO.File]::ReadAllText((Join-Path $game 'BuildSwap\BuildSwap.ini')).Contains("DataFolder=$data")) 'update without parameters keeps the configured data folder'
Check ((Run 'Install.ps1' @('-GameFolder', $game, '-DataFolder', (Join-Path $Fake 'elsewhere'))) -ne 0) 'another data folder for an installed mod refused'
Check (@(Get-ChildItem $data -Filter 'probe-*').Count -eq 0) 'no probe files left'


# Uninstall: a character on another build blocks it; -Force and build 1 pass.
Check ((Run 'Uninstall.ps1' @('-GameFolder', $game)) -ne 0 -and $script:output.Contains(': 5') -and (Test-Path (Join-Path $game 'BuildSwapLoader.dll'))) 'uninstall refuses while build 5 is worn'
Check ((Run 'Uninstall.ps1' @('-GameFolder', $game, '-Force')) -eq 0) 'forced uninstall'
Check (Same $original ([IO.File]::ReadAllBytes($ini))) 'modengine.ini is byte for byte the original'
Check (-not (Test-Path (Join-Path $game 'BuildSwap')) -and -not (Test-Path (Join-Path $game 'BuildSwapLoader.dll')) -and (Test-Path (Join-Path $game 'ds2s_memfix.dll')) -and (Test-Path (Join-Path $game 'dinput8.dll'))) 'only mod files removed'
Check (Test-Path (Join-Path $data 'shared-level-profiles')) 'builds kept'
# Archive for friends: adds missing third-party files, never replaces a foreign dinput8.dll.
if (Test-Path (Join-Path $Release 'required')) {
    $names = 'dinput8.dll', 'modengine.ini', 'ds2s_memfix.dll'
    $clean = Join-Path $Fake 'CleanGame'; $cleanData = Join-Path $Fake 'cleandata'
    New-Item -ItemType Directory -Path $clean -Force | Out-Null
    Copy-Item (Join-Path $game 'DarkSoulsII.exe') $clean
    $cleanArguments = @('-GameFolder', $clean, '-DataFolder', $cleanData)
    [IO.File]::WriteAllText((Join-Path $clean 'dinput8.dll'), 'another mod')
    Check ((Run 'Install.ps1' $cleanArguments) -ne 0 -and [IO.File]::ReadAllText((Join-Path $clean 'dinput8.dll')) -eq 'another mod' -and @(Get-ChildItem $clean).Count -eq 2) 'foreign dinput8.dll refused, nothing added'
    Remove-Item (Join-Path $clean 'dinput8.dll')
    Check ((Run 'Install.ps1' $cleanArguments) -eq 0 -and -not ($names | Where-Object { -not (Test-Path (Join-Path $clean $_)) })) 'clean game: required files added and mod installed'
    Check ((Get-FileHash (Join-Path $clean 'dinput8.dll')).Hash -eq (Get-FileHash (Join-Path $Release 'required\dinput8.dll')).Hash -and [IO.File]::ReadAllText((Join-Path $clean 'modengine.ini')).Contains('BuildSwapLoader.dll')) 'exact third-party files, chain set'
    $edited = [IO.File]::ReadAllText((Join-Path $clean 'modengine.ini')).Replace('showDebugLog=0', 'showDebugLog=1'); [IO.File]::WriteAllText((Join-Path $clean 'modengine.ini'), $edited)
    Check ((Run 'Install.ps1' $cleanArguments) -eq 0 -and [IO.File]::ReadAllText((Join-Path $clean 'modengine.ini')) -eq $edited) 'existing files are never replaced'
}
Write-Output "failures=$script:failures"
exit $script:failures
