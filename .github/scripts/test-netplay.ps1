[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildDir,
    [Parameter(Mandatory)][string[]]$CMakeArgs,
    [switch]$CheckXpImports
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

cmake -S . -B $BuildDir @CMakeArgs -DCMAKE_BUILD_TYPE=Release -DDREAM_DEV_INTERPRETER=OFF `
    "-DPython3_EXECUTABLE=$((Get-Command python).Source)"
cmake --build $BuildDir --config Release --parallel

$tests = ctest --test-dir $BuildDir -C Release -N
if (!($tests | Select-String -SimpleMatch 'netplay.history')) {
    throw "Rollback tests were not registered in $BuildDir"
}

if ($CheckXpImports) {
    python tools/check_windows_imports.py xp "$BuildDir/framework/netplay/Release/dream_netplay_tests.exe"
}

ctest --test-dir $BuildDir -C Release --output-on-failure --timeout 300
