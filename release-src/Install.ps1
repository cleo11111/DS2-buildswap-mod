param(
    [string]$GameFolder = '',
    [string]$DataFolder = '',
    # Folder of an older manual copy of the mod whose builds should be kept.
    [string]$ImportProfilesFrom = ''
)
. (Join-Path $PSScriptRoot 'Common.ps1')
Assert-GameClosed
$game = Find-GameFolder $GameFolder
$files = Join-Path $PSScriptRoot 'files'
foreach ($name in 'dinput8.dll', 'BuildSwap.dll', 'BuildSwap.ini') {
    if (-not (Test-Path -LiteralPath (Join-Path $files $name))) { Stop-WithMessage "В архиве нет файла $name. Распакуйте архив целиком." "$name is missing. Extract the whole archive." }
}
if ((Get-FileHash -LiteralPath (Join-Path $game 'DarkSoulsII.exe') -Algorithm SHA256).Hash -ne $SupportedHash) {
    Stop-WithMessage 'Эта версия игры не поддерживается (нужна Steam-сборка 9527516). Ничего не изменено.' 'This game version is not supported (Steam build 9527516 is required). Nothing was changed.'
}
# The mod brings its own dinput8.dll. A dinput8.dll of another mod is never replaced:
# Mod Engine can start ours through its chain setting, anything else is refused.
$proxy = Join-Path $game 'dinput8.dll'
$ini = Join-Path $game 'modengine.ini'
$chained = (Test-Path -LiteralPath $proxy) -and -not (Test-OurLoader $proxy)
if ($chained) {
    if (-not (Test-Path -LiteralPath $ini)) {
        Stop-WithMessage 'В папке игры уже есть dinput8.dll другого мода, вместе с ним BuildSwap не запустится. Ничего не изменено.' 'The game folder already has a dinput8.dll of another mod, BuildSwap cannot start next to it. Nothing was changed.'
    }
    if (-not ([regex]::IsMatch($IniEncoding.GetString([IO.File]::ReadAllBytes($ini)), '(?m)^[ \t]*blockNetworkAccess[ \t]*=[ \t]*1[ \t]*\r?$'))) {
        Stop-WithMessage 'Мод работает только офлайн: поставьте blockNetworkAccess=1 в modengine.ini и повторите.' 'The mod works offline only: set blockNetworkAccess=1 in modengine.ini and try again.'
    }
    $chain = Get-Chain $ini
    if ($chain -notin '', '""', $MemfixChain, $LoaderChain) {
        Stop-WithMessage "В chainDInput8DLLPath уже указан другой мод: $chain. Ничего не изменено." "chainDInput8DLLPath already points to another mod: $chain. Nothing was changed."
    }
}
$data = Get-DataFolder $DataFolder $game
if ($DataFolder -and (Test-Path -LiteralPath (Join-Path $game 'BuildSwap\BuildSwap.ini')) -and (Get-DataFolder '' $game) -ne $DataFolder) {
    Stop-WithMessage 'Мод уже установлен с другой папкой наборов. Измените DataFolder в Game\BuildSwap\BuildSwap.ini вручную.' 'The mod is already installed with another builds folder. Change DataFolder in Game\BuildSwap\BuildSwap.ini instead.'
}
if ($DataFolder -and -not [IO.Path]::IsPathRooted($DataFolder)) { Stop-WithMessage 'DataFolder должен быть полным путём.' 'DataFolder must be an absolute path.' }

Assert-RealFolder $data

# Builds first: the mod must never start with an empty set for a known character.
if ($ImportProfilesFrom) {
    foreach ($name in 'shared-level-profiles', 'equipment-profiles', 'profiles') {
        $source = Join-Path $ImportProfilesFrom $name; $target = Join-Path $data $name
        if (-not (Test-Path -LiteralPath $source)) { continue }
        if (Test-Path -LiteralPath $target) { Stop-WithMessage "В папке данных уже есть наборы: $target. Ничего не перенесено." "The data folder already has builds: $target. Nothing was imported." }
        $staging = $target + '.migrating'
        if (Test-Path -LiteralPath $staging) { Remove-Item -LiteralPath $staging -Recurse -Force }
        New-Item -ItemType Directory -Path $staging -Force | Out-Null
        foreach ($file in @(Get-ChildItem -LiteralPath $source -File)) {
            $copy = Join-Path $staging $file.Name
            Copy-Item -LiteralPath $file.FullName -Destination $copy
            if ((Get-FileHash -LiteralPath $copy).Hash -ne (Get-FileHash -LiteralPath $file.FullName).Hash) { throw "Copy differs: $($file.Name)" }
        }
        Rename-Item -LiteralPath $staging -NewName $name
        Write-Output ("Наборы перенесены / builds imported: $name, " + @(Get-ChildItem -LiteralPath $target -File).Count + ' file(s)')
    }
}

$modFolder = Join-Path $game 'BuildSwap'
New-Item -ItemType Directory -Path $modFolder -Force | Out-Null
function Copy-Checked([string]$Name, [string]$Target) {
    Copy-Item -LiteralPath (Join-Path $files $Name) -Destination $Target -Force
    if ((Get-FileHash -LiteralPath $Target).Hash -ne (Get-FileHash -LiteralPath (Join-Path $files $Name)).Hash) { throw "Copy differs: $Name" }
}
Copy-Checked 'BuildSwap.dll' (Join-Path $modFolder 'BuildSwap.dll')
$modIni = Join-Path $modFolder 'BuildSwap.ini'   # an update keeps the player's settings
if (-not (Test-Path -LiteralPath $modIni)) {
    $settings = [IO.File]::ReadAllText((Join-Path $files 'BuildSwap.ini'))
    if ($DataFolder) { $settings = [regex]::Replace($settings, '(?m)^DataFolder=[^\r\n]*', { 'DataFolder=' + $DataFolder }) }
    # UTF-16 with BOM: GetPrivateProfileString then reads non-Latin folder names.
    [IO.File]::WriteAllText($modIni, $settings, [Text.Encoding]::Unicode)
}
# Last: from here on the game starts the mod, and everything it needs is in place.
$loader = Join-Path $game 'BuildSwapLoader.dll'
if ($chained) {
    Copy-Checked 'dinput8.dll' $loader
    if ($chain -ne $LoaderChain) {
        New-Item -ItemType Directory -Path (Join-Path $data 'install-backup') -Force | Out-Null
        Copy-Item -LiteralPath $ini -Destination (Join-Path $data ('install-backup\modengine-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '.ini'))
        [IO.File]::WriteAllText((Join-Path $modFolder 'previous-chain.txt'), $chain)   # Uninstall puts it back
        Set-Chain $ini $LoaderChain
    }
    Write-Output 'Найден Mod Engine: мод подключён через него / Mod Engine found: the mod starts through it'
} else {
    Copy-Checked 'dinput8.dll' $proxy
    # Early test versions left it next to Mod Engine, which is gone now.
    if (Test-Path -LiteralPath $loader) { Remove-Item -LiteralPath $loader -Force }
}
Write-Output "Готово. Мод включается сам вместе с игрой: $game"
Write-Output "Done. The mod starts with the game: $game"
Write-Output "Наборы и лог / builds and log: $data"
