# Shared by Install.ps1 and Uninstall.ps1 (Windows PowerShell 5.1).
$ErrorActionPreference = 'Stop'
$SupportedHash = '0045931B8914504531B7864A9488D396DC50CBAF524964016E1D69C3D1173131'
$LoaderChain = '"\BuildSwapLoader.dll"'
$MemfixChain = '"\ds2s_memfix.dll"'

function Stop-WithMessage([string]$Russian, [string]$English) {
    throw ("`r`n" + $Russian + "`r`n" + $English)
}

function Find-GameFolder([string]$Requested) {
    if ($Requested) {
        if (Test-Path -LiteralPath (Join-Path $Requested 'DarkSoulsII.exe')) { return (Resolve-Path -LiteralPath $Requested).ProviderPath }
        Stop-WithMessage "В папке нет DarkSoulsII.exe: $Requested" "DarkSoulsII.exe is not in: $Requested"
    }
    $libraries = @()
    $steam = (Get-ItemProperty -Path 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue).SteamPath
    if ($steam) {
        $libraries += $steam
        $list = Join-Path $steam 'steamapps\libraryfolders.vdf'
        if (Test-Path -LiteralPath $list) {
            foreach ($match in [regex]::Matches([IO.File]::ReadAllText($list), '"path"\s+"([^"]+)"')) { $libraries += $match.Groups[1].Value.Replace('\\', '\') }
        }
    }
    foreach ($library in $libraries) {
        $folder = Join-Path $library 'steamapps\common\Dark Souls II Scholar of the First Sin\Game'
        if (Test-Path -LiteralPath (Join-Path $folder 'DarkSoulsII.exe')) { return (Resolve-Path -LiteralPath $folder).ProviderPath }
    }
    Stop-WithMessage 'Игра не найдена. Запустите с параметром -GameFolder "путь к папке Game".' 'The game was not found. Run with -GameFolder "path to the Game folder".'
}

# Our DLL is dinput8.dll itself or, next to Mod Engine, BuildSwapLoader.dll.
function Test-OurLoader([string]$Path) {
    return (Test-Path -LiteralPath $Path) -and [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($Path)).Contains('BuildSwapLoaderVersion')
}

function Assert-GameClosed {
    if (@(Get-CimInstance Win32_Process -Filter "Name='DarkSoulsII.exe'").Count -gt 0) {
        Stop-WithMessage 'Полностью закройте игру и повторите.' 'Close the game completely and try again.'
    }
}

# Mod Engine's ini is edited as raw single-byte text so every other byte stays.
$IniEncoding = [Text.Encoding]::GetEncoding(28591)
$ChainPattern = '(?m)^([ \t]*chainDInput8DLLPath[ \t]*=[ \t]*)([^\r\n]*)'

function Get-Chain([string]$IniPath) {
    $found = [regex]::Matches($IniEncoding.GetString([IO.File]::ReadAllBytes($IniPath)), $ChainPattern)
    if ($found.Count -ne 1) { Stop-WithMessage 'В modengine.ini должна быть ровно одна строка chainDInput8DLLPath.' 'modengine.ini must contain exactly one chainDInput8DLLPath line.' }
    return $found[0].Groups[2].Value.Trim()
}

function Set-Chain([string]$IniPath, [string]$Value) {
    $original = [IO.File]::ReadAllBytes($IniPath)
    $text = [regex]::Replace($IniEncoding.GetString($original), $ChainPattern, { param($m) $m.Groups[1].Value + $Value })
    try {
        [IO.File]::WriteAllBytes($IniPath, $IniEncoding.GetBytes($text))
        if ((Get-Chain $IniPath) -ne $Value) { throw 'verification failed' }
    } catch {
        [IO.File]::WriteAllBytes($IniPath, $original)
        throw
    }
}

function Get-DataFolder([string]$Requested, [string]$Game = '') {
    if ($Requested) { return $Requested }
    # An update or removal uses the folder the installed mod already uses.
    $settings = if ($Game) { Join-Path $Game 'BuildSwap\BuildSwap.ini' } else { '' }
    if ($settings -and (Test-Path -LiteralPath $settings)) {
        $configured = [regex]::Match([IO.File]::ReadAllText($settings), '(?m)^DataFolder=([^\r\n]*)').Groups[1].Value.Trim()
        if ($configured) { return $configured }
    }
    return (Join-Path $env:LOCALAPPDATA 'BuildSwap-DS2')
}

# A packaged (Store/MSIX) app that runs this script gets a private copy of
# AppData. Builds written there would be invisible to the game, which would then
# treat a known character as new. Refuse unless the file is where it seems to be.
function Assert-RealFolder([string]$Folder) {
    if (-not ('BuildSwapInstall.Native' -as [type])) {
        Add-Type -Namespace BuildSwapInstall -Name Native -MemberDefinition '[DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)] public static extern uint GetFinalPathNameByHandleW(Microsoft.Win32.SafeHandles.SafeFileHandle file, System.Text.StringBuilder path, uint length, uint flags);'
    }
    New-Item -ItemType Directory -Path $Folder -Force | Out-Null
    $probe = Join-Path $Folder ('probe-' + [guid]::NewGuid().ToString('N') + '.tmp')
    $stream = [IO.File]::Open($probe, 'CreateNew', 'ReadWrite', 'Read')
    try {
        $path = New-Object Text.StringBuilder 2048
        [void][BuildSwapInstall.Native]::GetFinalPathNameByHandleW($stream.SafeFileHandle, $path, 2048, 0)
    } finally { $stream.Close(); Remove-Item -LiteralPath $probe -Force }
    if ($path.ToString() -match '\\Packages\\[^\\]+\\LocalCache\\') {
        Stop-WithMessage 'Windows подменяет эту папку для программы, из которой запущена установка. Запустите Install.cmd двойным щелчком из Проводника. Ничего не изменено.' 'Windows redirects this folder for the program that started the installer. Run Install.cmd from Explorer. Nothing was changed.'
    }
}

# Active page (1-based) of a SharedLevels profile, or 0 when it is unreadable.
function Get-ActiveBuild([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -lt 100 -or [Text.Encoding]::ASCII.GetString($bytes, 0, 6) -ne 'DS2BLD' -or [BitConverter]::ToInt32($bytes, 12) -ne 5) { return 0 }
    $name = [BitConverter]::ToInt32($bytes, 24)
    $offset = 28 + $name + 36 + 8
    if ($name -lt 1 -or $name -gt 256 -or $offset + 4 -gt $bytes.Length) { return 0 }
    return 1 + [BitConverter]::ToInt32($bytes, $offset)
}
