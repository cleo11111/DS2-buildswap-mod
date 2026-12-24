# Exercise Install/Uninstall on a disposable copy of the game folder only.
# -GameExe: DarkSoulsII.exe to copy, the installer checks its hash. Every other file is made up here.
param([Parameter(Mandatory)][string]$Fake, [Parameter(Mandatory)][string]$GameExe, [string]$Release = '')
$ErrorActionPreference = 'Stop'
if (-not $Release) { $Release = Join-Path (Split-Path $PSScriptRoot -Parent) 'dist\release\BuildSwap-1.0.0' }
if ($Fake -notmatch 'scratchpad|\\Temp\\') { throw 'Only a temporary folder may be used' }
if (Test-Path -LiteralPath $Fake) { throw "The folder must not exist yet: $Fake" }
$game = Join-Path $Fake 'Game'; $old = Join-Path $Fake 'old'; $data = Join-Path $Fake 'data'
New-Item -ItemType Directory -Path $game, "$old\shared-level-profiles", "$old\equipment-profiles" | Out-Null
$exe = Join-Path $game 'DarkSoulsII.exe'; Copy-Item -LiteralPath $GameExe -Destination $exe
$ini = Join-Path $game 'modengine.ini'; $proxy = Join-Path $game 'dinput8.dll'; $chain = Join-Path $game 'BuildSwapLoader.dll'
$ours = (Get-FileHash -LiteralPath (Join-Path $Release 'files\dinput8.dll')).Hash
$latin = [Text.Encoding]::GetEncoding(28591)
# 0xA9 is not valid UTF-8: the installer must keep every byte it does not own.
$original = $latin.GetBytes("; Mod Engine " + [char]0xA9 + " settings`r`n[online]`r`nblockNetworkAccess=1`r`n[misc]`r`n; memory fix`r`nchainDInput8DLLPath=`"\ds2s_memfix.dll`"`r`n[debug]`r`nshowDebugLog=0`r`n")
$profile = New-Object byte[] 200; [Text.Encoding]::ASCII.GetBytes('DS2BLD').CopyTo($profile, 0)
[BitConverter]::GetBytes(5).CopyTo($profile, 12); [BitConverter]::GetBytes(4).CopyTo($profile, 24); [BitConverter]::GetBytes(4).CopyTo($profile, 28 + 4 + 36 + 8)   # wears build 5
[IO.File]::WriteAllBytes("$old\shared-level-profiles\slot-0.builds", $profile); [IO.File]::WriteAllText("$old\equipment-profiles\slot-1.builds", 'old format')
$failures = 0
function Check([bool]$Good, [string]$Name) { if ($Good) { Write-Output "PASS $Name" } else { $script:failures++; Write-Output "FAIL $Name"; Write-Output $script:output } }
function Run([string]$Script, [string[]]$Arguments) {
    $ErrorActionPreference = 'Continue'   # 5.1 wraps native stderr in error records
    # The real game may be open: this test only touches the disposable copy.
    $call = "function Get-CimInstance { }; & '" + (Join-Path $Release $Script) + "' " + (($Arguments | ForEach-Object { if ($_ -like '-*') { $_ } else { "'" + $_ + "'" } }) -join ' ')
    $script:output = (& powershell.exe -NoProfile -ExecutionPolicy Bypass -Command $call 2>&1 | Out-String)
    return $LASTEXITCODE
}
function Same([byte[]]$A, [byte[]]$B) { return [Convert]::ToBase64String($A) -eq [Convert]::ToBase64String($B) }
function SetIni([string]$From = '', [string]$To = '') {
    $text = $latin.GetString($original); if ($From) { $text = $text.Replace($From, $To) }
    [IO.File]::WriteAllBytes($ini, $latin.GetBytes($text))
}
function IniIs([string]$Chain) { return Same ([IO.File]::ReadAllBytes($ini)) ($latin.GetBytes($latin.GetString($original).Replace('"\ds2s_memfix.dll"', $Chain))) }
function Files([string]$Folder) { return (@(Get-ChildItem -LiteralPath $Folder -Recurse -File | ForEach-Object { $_.FullName.Substring($Folder.Length + 1) } | Sort-Object) -join ' ') }
$arguments = @('-GameFolder', $game, '-DataFolder', $data)
$installed = 'BuildSwap\BuildSwap.dll BuildSwap\BuildSwap.ini DarkSoulsII.exe dinput8.dll'

# 1. A game without other mods.
$stream = [IO.File]::Open($exe, 'Open', 'ReadWrite'); $stream.Seek(-1, 'End') | Out-Null; $last = $stream.ReadByte(); $stream.Seek(-1, 'End') | Out-Null; $stream.WriteByte(($last -bxor 1)); $stream.Close()
Check ((Run 'Install.ps1' $arguments) -ne 0 -and (Files $game) -eq 'DarkSoulsII.exe') 'other game version refused, nothing added'
$stream = [IO.File]::Open($exe, 'Open', 'ReadWrite'); $stream.Seek(-1, 'End') | Out-Null; $stream.WriteByte($last); $stream.Close()
[IO.File]::WriteAllText($proxy, 'another mod')
Check ((Run 'Install.ps1' $arguments) -ne 0 -and [IO.File]::ReadAllText($proxy) -eq 'another mod' -and (Files $game) -eq 'DarkSoulsII.exe dinput8.dll') 'foreign dinput8.dll refused, nothing changed'
Remove-Item -LiteralPath $proxy
Check ((Run 'Install.ps1' ($arguments + @('-ImportProfilesFrom', $old))) -eq 0 -and (Files $game) -eq $installed) 'clean game: only our three files added'
Check ((Get-FileHash -LiteralPath $proxy).Hash -eq $ours) 'our dinput8.dll in place'
$same = $true; $oldFiles = @(Get-ChildItem -LiteralPath $old -Recurse -File)
foreach ($file in $oldFiles) {
    $copy = $data + $file.FullName.Substring($old.Length)
    if (-not (Test-Path -LiteralPath $copy) -or (Get-FileHash -LiteralPath $copy).Hash -ne (Get-FileHash -LiteralPath $file.FullName).Hash) { $same = $false }
}
Check ($same -and $oldFiles.Count -eq 2) 'all profiles imported exactly'
Check ([IO.File]::ReadAllText((Join-Path $game 'BuildSwap\BuildSwap.ini')).Contains("DataFolder=$data")) 'data folder written to the settings'
Check ((Run 'Install.ps1' ($arguments + @('-ImportProfilesFrom', $old))) -ne 0) 'a second import over existing builds refused'
Check ((Run 'Install.ps1' @('-GameFolder', $game)) -eq 0 -and (Files $game) -eq $installed -and [IO.File]::ReadAllText((Join-Path $game 'BuildSwap\BuildSwap.ini')).Contains("DataFolder=$data")) 'update without parameters keeps the configured data folder'
Check ((Run 'Install.ps1' @('-GameFolder', $game, '-DataFolder', (Join-Path $Fake 'elsewhere'))) -ne 0) 'another data folder for an installed mod refused'
Check (@(Get-ChildItem -LiteralPath $data -Filter 'probe-*').Count -eq 0) 'no probe files left'
Check ((Run 'Uninstall.ps1' @('-GameFolder', $game)) -ne 0 -and $script:output.Contains(': 5') -and (Files $game) -eq $installed) 'uninstall refuses while build 5 is worn'
Check ((Run 'Uninstall.ps1' @('-GameFolder', $game, '-Force')) -eq 0 -and (Files $game) -eq 'DarkSoulsII.exe' -and $script:output.Contains('WARNING')) 'uninstall leaves the clean game and warns about online play'
Check (Test-Path -LiteralPath (Join-Path $data 'shared-level-profiles\slot-0.builds')) 'builds kept'

# 2. A game with Mod Engine and the memory fix, for example from a randomizer.
[IO.File]::WriteAllText($proxy, 'Mod Engine'); [IO.File]::WriteAllText((Join-Path $game 'ds2s_memfix.dll'), 'memory fix')
$foreign = 'DarkSoulsII.exe dinput8.dll ds2s_memfix.dll modengine.ini'
SetIni 'blockNetworkAccess=1' 'blockNetworkAccess=0'
Check ((Run 'Install.ps1' $arguments) -ne 0 -and (Files $game) -eq $foreign) 'Mod Engine: online mode refused'
SetIni '"\ds2s_memfix.dll"' '"\other.dll"'
Check ((Run 'Install.ps1' $arguments) -ne 0 -and (Files $game) -eq $foreign -and (IniIs '"\other.dll"')) 'Mod Engine: foreign chain DLL refused'
foreach ($value in '"\ds2s_memfix.dll"', '""', '') {
    SetIni '"\ds2s_memfix.dll"' $value
    Check ((Run 'Install.ps1' $arguments) -eq 0 -and (Get-FileHash -LiteralPath $chain).Hash -eq $ours -and [IO.File]::ReadAllText($proxy) -eq 'Mod Engine') "Mod Engine with chain [$value]: kept, ours is its chain DLL"
    Check (IniIs '"\BuildSwapLoader.dll"') 'only the chain value of modengine.ini changed'
    Check ((Run 'Install.ps1' $arguments) -eq 0 -and (IniIs '"\BuildSwapLoader.dll"')) 'update keeps working'
    Check ((Run 'Uninstall.ps1' @('-GameFolder', $game, '-DataFolder', $data, '-Force')) -eq 0 -and (IniIs $value) -and (Files $game) -eq $foreign) 'uninstall restores modengine.ini byte for byte'
}
Check (@(Get-ChildItem -LiteralPath (Join-Path $data 'install-backup') -Filter *.ini).Count -ge 1) 'old modengine.ini backed up'

# 3. Coming from an early test version, which always ran through Mod Engine.
New-Item -ItemType Directory -Path (Join-Path $game 'BuildSwap') | Out-Null
[IO.File]::WriteAllText($chain, 'old loader'); [IO.File]::WriteAllText((Join-Path $game 'BuildSwap\BuildSwap.dll'), 'old mod')
SetIni '"\ds2s_memfix.dll"' '"\BuildSwapLoader.dll"'
Check ((Run 'Install.ps1' $arguments) -eq 0 -and (Get-FileHash -LiteralPath $chain).Hash -eq $ours) 'early test version with Mod Engine updated in place'
Check ((Run 'Uninstall.ps1' @('-GameFolder', $game, '-DataFolder', $data, '-Force')) -eq 0 -and (IniIs '"\ds2s_memfix.dll"') -and (Files $game) -eq $foreign) 'its uninstall gives the chain back to the memory fix'
[IO.File]::WriteAllText($chain, 'old loader'); Remove-Item -LiteralPath $proxy, $ini, (Join-Path $game 'ds2s_memfix.dll')
Check ((Run 'Install.ps1' $arguments) -eq 0 -and (Files $game) -eq $installed -and (Get-FileHash -LiteralPath $proxy).Hash -eq $ours) 'Mod Engine removed by hand: our dinput8.dll takes over, the old loader is gone'
Write-Output "failures=$script:failures"
exit $script:failures
