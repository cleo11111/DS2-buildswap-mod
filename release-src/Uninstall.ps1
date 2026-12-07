param(
    [string]$GameFolder = '',
    [string]$DataFolder = '',
    # Remove the mod although a character still wears another build than 1.
    [switch]$Force
)
. (Join-Path $PSScriptRoot 'Common.ps1')
Assert-GameClosed
$game = Find-GameFolder $GameFolder
$data = Get-DataFolder $DataFolder $game

$other = @(); $pending = @()
$profiles = Join-Path $data 'shared-level-profiles'
if (Test-Path -LiteralPath $profiles) {
    $pending = @(Get-ChildItem -LiteralPath $profiles -File -Filter '*.pending')
    foreach ($file in @(Get-ChildItem -LiteralPath $profiles -File | Where-Object { $_.Extension -eq '.builds' })) {
        $active = Get-ActiveBuild $file.FullName
        if ($active -ne 1) { $other += "$($file.BaseName): $active" }
    }
}
if ($pending.Count -gt 0) {
    Stop-WithMessage 'Есть незавершённая запись наборов. Запустите игру с модом, войдите персонажем, выйдите через меню и повторите.' 'An unfinished build transaction exists. Start the game with the mod, load the character, quit through the menu and try again.'
}
if ($other.Count -gt 0 -and -not $Force) {
    Stop-WithMessage ("Сначала наденьте набор 1 этими персонажами (профиль: активный набор) и выйдите через меню игры. Иначе персонаж останется со статами другого набора:`r`n  " + ($other -join "`r`n  ") + "`r`nЕсли персонаж больше не нужен, запустите Uninstall.cmd -Force.") ("Switch these characters to build 1 and quit through the game menu first, otherwise they keep another build's stats. If a character is no longer needed, run Uninstall.cmd -Force.")
}
$ini = Join-Path $game 'modengine.ini'
if ((Test-Path -LiteralPath $ini) -and (Get-Chain $ini) -eq $LoaderChain) { Set-Chain $ini $MemfixChain }   # first: Mod Engine stops using our DLL
foreach ($path in 'BuildSwapLoader.dll', 'BuildSwap\BuildSwap.dll', 'BuildSwap\BuildSwap.ini') {
    $file = Join-Path $game $path
    if (Test-Path -LiteralPath $file) { Remove-Item -LiteralPath $file -Force }
}
$modFolder = Join-Path $game 'BuildSwap'
if ((Test-Path -LiteralPath $modFolder) -and @(Get-ChildItem -LiteralPath $modFolder -Force).Count -eq 0) { Remove-Item -LiteralPath $modFolder }
Write-Output 'Мод удалён. Mod Engine, memfix и сохранения не тронуты.'
Write-Output 'The mod was removed. Mod Engine, memfix and saves were not touched.'
Write-Output "Наборы оставлены / builds were kept: $data"
