param(
    [ValidateSet('Core','UI','Launcher','Mod','All')][string]$Target = 'All',
    [string]$Zig = "$PSScriptRoot\tools\zig-windows-x86_64-0.13.0\zig.exe"
)
$ErrorActionPreference = 'Stop'
$taskRoot = $PSScriptRoot
$env:ZIG_GLOBAL_CACHE_DIR = Join-Path $taskRoot 'tools\zig-cache'
$env:ZIG_LOCAL_CACHE_DIR = Join-Path $taskRoot 'tools\zig-local-cache'
$dist = Join-Path $taskRoot 'dist'
New-Item -ItemType Directory -Path $dist -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $taskRoot 'tools\zig-local-cache') -Force | Out-Null
Push-Location $taskRoot
try {
    $common = @('c++','-target','x86_64-windows-gnu','-std=c++17','-O2','-Wall','-Wextra')
    if ($Target -in @('Core','All')) {
        & $Zig @common src/core/build_system.cpp tests/core_tests.cpp -o dist/core_tests.exe
        if ($LASTEXITCODE -ne 0) { throw 'Core build failed' }
        & ./dist/core_tests.exe
        if ($LASTEXITCODE -ne 0) { throw 'Core tests failed' }
    }
    if ($Target -in @('Launcher','All')) {
        & $Zig @common src/runtime/loader.cpp -o dist/StartBuildSwap.exe -lbcrypt
        if ($LASTEXITCODE -ne 0) { throw 'Launcher build failed' }
        & $Zig @common -shared src/runtime/dinput8.cpp -s -o dist/dinput8.dll -lbcrypt -luser32
        if ($LASTEXITCODE -ne 0) { throw 'Autostart DLL build failed' }
        # Load the DLL like the game does, like Mod Engine does, and not at all.
        foreach ($mode in 'game', 'chain', 'control') { New-Item -ItemType Directory -Path "dist/autostart-test/$mode" -Force | Out-Null }
        & $Zig @common tests/autostart_test.cpp -o dist/autostart-test/autostart_test.exe -lws2_32 -ldinput8 -luser32
        if ($LASTEXITCODE -ne 0) { throw 'Autostart test build failed' }
        Copy-Item -LiteralPath dist/dinput8.dll -Destination dist/autostart-test/game/dinput8.dll -Force
        Copy-Item -LiteralPath dist/dinput8.dll -Destination dist/autostart-test/chain/BuildSwapLoader.dll -Force
        foreach ($mode in 'game', 'chain', 'control') {
            Copy-Item -LiteralPath dist/autostart-test/autostart_test.exe -Destination "dist/autostart-test/$mode" -Force
            # Any harmless DLL stands in for the memory fix.
            if ($mode -ne 'control') { Copy-Item -LiteralPath "$env:SystemRoot/System32/version.dll" -Destination "dist/autostart-test/$mode/ds2s_memfix.dll" -Force }
            & "./dist/autostart-test/$mode/autostart_test.exe" $mode
            if ($LASTEXITCODE -ne 0) { throw "Autostart test failed: $mode" }
        }
    }
    $imgui = @('third_party/imgui/imgui.cpp','third_party/imgui/imgui_draw.cpp','third_party/imgui/imgui_tables.cpp','third_party/imgui/imgui_widgets.cpp','third_party/imgui/backends/imgui_impl_win32.cpp','third_party/imgui/backends/imgui_impl_dx11.cpp')
    $uiIncludes = @('-Ithird_party/imgui','-Ithird_party/imgui/backends')
    $uiLibs = @('-ld3d11','-ldxgi','-ld3dcompiler_47','-ldwmapi','-luser32','-lgdi32','-limm32')
    if ($Target -in @('UI','All')) {
        & $Zig @common @uiIncludes -mwindows -municode src/runtime/preview.cpp src/ui/build_ui.cpp src/core/build_system.cpp @imgui -o dist/BuildSwapPreview.exe @uiLibs
        if ($LASTEXITCODE -ne 0) { throw 'UI preview build failed' }
    }
    if ($Target -in @('Mod','All')) {
        $hookSources = @('third_party/minhook/src/buffer.c','third_party/minhook/src/hook.c','third_party/minhook/src/trampoline.c','third_party/minhook/src/hde/hde64.c')
        $hookObjects = @()
        foreach ($hookSource in $hookSources) {
            $hookObject = 'tools/zig-local-cache/' + [IO.Path]::GetFileNameWithoutExtension($hookSource) + '.o'
            & $Zig cc -target x86_64-windows-gnu -O2 -c $hookSource -o $hookObject
            if ($LASTEXITCODE -ne 0) { throw 'Hook library build failed' }
            $hookObjects += $hookObject
        }
        $nativeSources = @('src/game/native_adapter.cpp','src/game/native_statistics.cpp','src/game/native_components.cpp','src/game/native_equipment.cpp','src/game/native_equipment_scene.cpp','src/game/native_diagnostics.cpp','src/game/native_herald.cpp','src/game/native_production_bonfire.cpp')
        if (Test-Path -LiteralPath src/game/native_dialog.cpp) { $nativeSources += 'src/game/native_dialog.cpp' }
        if (Test-Path -LiteralPath src/game/native_herald_scene.cpp) { $nativeSources += 'src/game/native_herald_scene.cpp' }
        if (Test-Path -LiteralPath src/game/native_name_entry.cpp) { $nativeSources += 'src/game/native_name_entry.cpp' }
        & $Zig @common -Ithird_party/minhook/include -shared src/runtime/mod.cpp @nativeSources src/core/build_system.cpp @hookObjects -s -o dist/BuildSwap.dll -luser32 -lbcrypt
        if ($LASTEXITCODE -ne 0) { throw 'Mod build failed' }
    }
    if (Test-Path -LiteralPath config/StartBuildSwap.cmd) { Copy-Item -LiteralPath config/StartBuildSwap.cmd -Destination $dist -Force }
    if ((Test-Path -LiteralPath config/BuildSwap.ini) -and -not (Test-Path -LiteralPath dist/BuildSwap.ini)) { Copy-Item -LiteralPath config/BuildSwap.ini -Destination $dist }
    Write-Output ('Build finished: ' + $Target)
} finally {
    Pop-Location
}
