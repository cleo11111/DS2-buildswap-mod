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
# First disconnect the mod from the game, then remove its files.
$proxy = Join-Path $game 'dinput8.dll'
$ini = Join-Path $game 'modengine.ini'
$chained = (Test-Path -LiteralPath $proxy) -and -not (Test-OurLoader $proxy)
if ($chained) {
    if ((Test-Path -LiteralPath $ini) -and (Get-Chain $ini) -eq $LoaderChain) {
        $saved = Join-Path $game 'BuildSwap\previous-chain.txt'
        Set-Chain $ini $(if (Test-Path -LiteralPath $saved) { [IO.File]::ReadAllText($saved) } else { $MemfixChain })   # early test versions: always memfix
    }
} elseif (Test-Path -LiteralPath $proxy) { Remove-Item -LiteralPath $proxy -Force }
foreach ($path in 'BuildSwapLoader.dll', 'BuildSwap\BuildSwap.dll', 'BuildSwap\BuildSwap.ini', 'BuildSwap\previous-chain.txt') {
    $file = Join-Path $game $path
    if (Test-Path -LiteralPath $file) { Remove-Item -LiteralPath $file -Force }
}
$modFolder = Join-Path $game 'BuildSwap'
if ((Test-Path -LiteralPath $modFolder) -and @(Get-ChildItem -LiteralPath $modFolder -Force).Count -eq 0) { Remove-Item -LiteralPath $modFolder }
Write-Output 'Мод удалён. Сохранения и файлы других модов не тронуты.'
Write-Output 'The mod was removed. Saves and files of other mods were not touched.'
if (-not $chained) {
    Write-Output 'ВНИМАНИЕ: игра снова может выходить в сеть. Не играйте онлайн персонажами, которыми играли с модом: за это могут забанить.'
    Write-Output 'WARNING: the game can go online again. Do not play online with characters used with the mod: you can be banned.'
}
Write-Output "Наборы оставлены / builds were kept: $data"
