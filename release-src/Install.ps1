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
foreach ($name in 'BuildSwapLoader.dll', 'BuildSwap.dll', 'BuildSwap.ini') {
    if (-not (Test-Path -LiteralPath (Join-Path $files $name))) { Stop-WithMessage "В архиве нет файла $name. Распакуйте архив целиком." "$name is missing. Extract the whole archive." }
}
if ((Get-FileHash -LiteralPath (Join-Path $game 'DarkSoulsII.exe') -Algorithm SHA256).Hash -ne $SupportedHash) {
    Stop-WithMessage 'Эта версия игры не поддерживается (нужна Steam-сборка 9527516). Ничего не изменено.' 'This game version is not supported (Steam build 9527516 is required). Nothing was changed.'
}
$ini = Join-Path $game 'modengine.ini'
# Some copies of this archive carry the third-party files in "required". Only
# missing files are added; a dinput8.dll of another mod is never replaced or mixed.
$required = Join-Path $PSScriptRoot 'required'
$names = 'dinput8.dll', 'modengine.ini', 'ds2s_memfix.dll'
$missing = @($names | Where-Object { -not (Test-Path -LiteralPath (Join-Path $game $_)) })
if ($missing.Count -gt 0 -and (Test-Path -LiteralPath $required)) {
    foreach ($name in $missing) {
        if (-not (Test-Path -LiteralPath (Join-Path $required $name))) { Stop-WithMessage "В папке required нет файла $name. Распакуйте архив целиком." "required\$name is missing. Extract the whole archive." }
    }
    if (($missing -notcontains 'dinput8.dll') -and (Get-FileHash -LiteralPath (Join-Path $game 'dinput8.dll')).Hash -ne (Get-FileHash -LiteralPath (Join-Path $required 'dinput8.dll')).Hash) {
        Stop-WithMessage 'В папке игры уже есть другой dinput8.dll, от другого мода. Ничего не изменено.' 'The game folder already has a different dinput8.dll from another mod. Nothing was changed.'
    }
    foreach ($name in $missing) {
        Copy-Item -LiteralPath (Join-Path $required $name) -Destination (Join-Path $game $name)
        if ((Get-FileHash -LiteralPath (Join-Path $game $name)).Hash -ne (Get-FileHash -LiteralPath (Join-Path $required $name)).Hash) { throw "Copy differs: $name" }
        Write-Output "Добавлен файл другого автора / third-party file added: $name"
    }
}
foreach ($name in 'dinput8.dll', 'modengine.ini', 'ds2s_memfix.dll') {
    if (-not (Test-Path -LiteralPath (Join-Path $game $name))) { Stop-WithMessage "Сначала установите Mod Engine и ds2s_memfix: в папке игры нет $name." "Install Mod Engine and ds2s_memfix first: $name is missing from the game folder." }
}
if (-not ([regex]::IsMatch($IniEncoding.GetString([IO.File]::ReadAllBytes($ini)), '(?m)^[ \t]*blockNetworkAccess[ \t]*=[ \t]*1[ \t]*\r?$'))) {
    Stop-WithMessage 'Мод работает только офлайн: поставьте blockNetworkAccess=1 в modengine.ini и повторите.' 'The mod works offline only: set blockNetworkAccess=1 in modengine.ini and try again.'
}
$chain = Get-Chain $ini
if ($chain -ne $MemfixChain -and $chain -ne $LoaderChain) {
    Stop-WithMessage "В chainDInput8DLLPath уже указан другой мод: $chain. Ничего не изменено." "chainDInput8DLLPath already points to another mod: $chain. Nothing was changed."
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
New-Item -ItemType Directory -Path (Join-Path $data 'install-backup') -Force | Out-Null
Copy-Item -LiteralPath $ini -Destination (Join-Path $data ('install-backup\modengine-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '.ini'))
$copies = @(
    @('BuildSwap.dll', (Join-Path $modFolder 'BuildSwap.dll')),
    @('BuildSwapLoader.dll', (Join-Path $game 'BuildSwapLoader.dll')))
foreach ($pair in $copies) {
    Copy-Item -LiteralPath (Join-Path $files $pair[0]) -Destination $pair[1] -Force
    if ((Get-FileHash -LiteralPath $pair[1]).Hash -ne (Get-FileHash -LiteralPath (Join-Path $files $pair[0])).Hash) { throw "Copy differs: $($pair[0])" }
}
$modIni = Join-Path $modFolder 'BuildSwap.ini'   # an update keeps the player's settings
if (-not (Test-Path -LiteralPath $modIni)) {
    $settings = [IO.File]::ReadAllText((Join-Path $files 'BuildSwap.ini'))
    if ($DataFolder) { $settings = [regex]::Replace($settings, '(?m)^DataFolder=[^\r\n]*', { 'DataFolder=' + $DataFolder }) }
    # UTF-16 with BOM: GetPrivateProfileString then reads non-Latin folder names.
    [IO.File]::WriteAllText($modIni, $settings, [Text.Encoding]::Unicode)
}
if ($chain -ne $LoaderChain) { Set-Chain $ini $LoaderChain }   # last: everything it needs is in place
Write-Output "Готово. Мод включается сам вместе с игрой: $game"
Write-Output "Done. The mod starts with the game: $game"
Write-Output "Наборы и лог / builds and log: $data"
