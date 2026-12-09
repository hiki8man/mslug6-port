# Package a portable Windows release of Metal Slug 6 into dist/MetalSlug6/.
# Contains NO ROMs, BIOS, or original game assets.
param(
    [string]$BuildDir = "build-win",
    [string]$OutDir = "dist\MetalSlug6"
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$ExeSrc = Join-Path $RepoRoot "$BuildDir\games\mslug6\mslug6_boot.exe"
$SdlSrc = Join-Path $RepoRoot "$BuildDir\games\mslug6\SDL3.dll"
$Dest = Join-Path $RepoRoot $OutDir

if (!(Test-Path $ExeSrc)) {
    throw "Executable not found: $ExeSrc (build mslug6_boot first)"
}
if (!(Test-Path $SdlSrc)) {
    throw "SDL3.dll not found: $SdlSrc"
}

if (Test-Path $Dest) {
    Remove-Item -Recurse -Force $Dest
}
New-Item -ItemType Directory -Force -Path (Join-Path $Dest "data") | Out-Null

Copy-Item $ExeSrc (Join-Path $Dest "MetalSlug6.exe")
Copy-Item $SdlSrc (Join-Path $Dest "SDL3.dll")

$Readme = @"
Metal Slug 6 (Atomiswave)
=========================

使用说明：
1. 将合法获取的 MAME 标准版 mslug6.zip（或解压后的 5 个 ROM 芯片文件：
   ax3001p01.fmem1、ax3001m01.mrom1 ~ ax3004m01.mrom4）放入本目录下的 data 文件夹。
2. 双击运行 MetalSlug6.exe。
   - 首次启动会自动校验、解压并解密 ROM，转换完成后自动清理原 mslug6.zip 压缩包。
   - 如果尚未放入 ROM，会弹窗提示；放好后直接点击“确认”即可继续。

默认按键（可在菜单中自定义）：
- 菜单键：Tab
- 暂停：~
- 帧率显示：F10
- 投币：5 (1P) / 6 (2P)
- 开始：1 (1P) / 2 (2P)
- 1P 移动 / 按键1~6：WASD / J K L U I O

注意：本发布包不包含任何原版 ROM、BIOS 或游戏资源文件。
"@
Set-Content -Path (Join-Path $Dest "README.txt") -Value $Readme -Encoding UTF8

$ImGuiLic = Join-Path $RepoRoot "third_party\imgui\LICENSE.txt"
if (Test-Path $ImGuiLic) {
    Copy-Item $ImGuiLic (Join-Path $Dest "LICENSE-imgui.txt")
}

Write-Host "Release package ready at: $Dest"
Get-ChildItem $Dest | Select-Object Name, Length
