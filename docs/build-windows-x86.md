# 在 Windows 本地构筑 x86 DX11 测试版

从仓库的 `x86` 分支检出源码，使用自己的合法 Atomiswave 卡带转储生成并运行测试版。
下面的命令都在仓库根目录执行。编译和首次运行生成的游戏数据留在本机。

## 准备工具

- 安装 Visual Studio 或 Build Tools 的「使用 C++ 的桌面开发」工作负载，包含 MSVC x86 工具、CMake 3.24 或更高版本、Ninja 和带 `fxc.exe` 的 Windows SDK。
- 安装 Python 3.10 或更新版本，并让 `python` 可以在终端运行。
- 下载 SDL 3.4.22 的 Visual C++ 开发包 `SDL3-devel-3.4.22-VC.zip`，解压到 `C:\SDK\SDL3-3.4.22` 或其他目录。这个目录应直接包含 `cmake/` 和 `lib/x86/SDL3.dll`。 [SDL 官方发布页](https://github.com/libsdl-org/SDL/releases/tag/release-3.4.22)

在 64 位 Windows 上打开 Visual Studio 的 **x64_x86 Cross Tools Command Prompt**，输入 `powershell -NoProfile`，然后进入仓库根目录。可以用 `$env:VSCMD_ARG_TGT_ARCH` 确认目标显示 `x86`。 [Microsoft 的命令行工具说明](https://learn.microsoft.com/cpp/build/building-on-the-command-line)

用 `Get-Command fxc.exe, rc.exe, mt.exe` 检查 SDK 工具。如果已安装 SDK，但开发者终端没有载入它，可以在当前终端补上路径。将版本号改成自己安装的版本。

```powershell
$SdkRoot = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits/10'
$SdkVersion = '10.0.26100.0'
$SdkBin = Join-Path $SdkRoot "bin/$SdkVersion/x64"
$SdkInclude = Join-Path $SdkRoot "Include/$SdkVersion"
$SdkLib = Join-Path $SdkRoot "Lib/$SdkVersion"
$env:Path = "$SdkBin;$env:Path"
$env:INCLUDE = "$SdkInclude/ucrt;$SdkInclude/shared;$SdkInclude/um;$SdkInclude/winrt;$env:INCLUDE"
$env:LIB = "$SdkLib/ucrt/x86;$SdkLib/um/x86;$env:LIB"
```

## 准备自己的转储

将自己卡带的完整芯片转储**复制**到 `src/game/cart/`，保留芯片文件名。如果转储是 ZIP，先把其中的芯片文件解压到这个目录。准备脚本会核对芯片文件，并生成静态重编译所需的 `src/game/extracted/mslug6_payload.bin`。

```powershell
$Python = (python -c 'import sys; print(sys.executable)').Trim().Replace('\', '/')
& $Python -m pip install numpy
& $Python tools/prepare_ms6.py --roms src/game/cart
```

准备脚本还会生成 `decrypted/`。卡带转储、解密文件、生成的 C++、游戏存档和测试 EXE 都应留在本机。

## 编译 DX11 独立版

将 `$Sdl3Root` 改为实际的 SDL3 开发包路径。此配置只构筑 Direct3D 11 后端，使用独立的 `build-dx11-x86` 构建目录。

```powershell
$Sdl3Root = 'C:/SDK/SDL3-3.4.22'
$Fxc = (Get-Command fxc.exe -ErrorAction Stop).Source.Replace('\', '/')
$Rc = (Get-Command rc.exe -ErrorAction Stop).Source.Replace('\', '/')
$Mt = (Get-Command mt.exe -ErrorAction Stop).Source.Replace('\', '/')

cmake -S . -B build-dx11-x86 -G Ninja `
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_DEPENDS_USE_COMPILER=OFF `
  -DCMAKE_TRY_COMPILE_CONFIGURATION=Release `
  -DDREAM_RENDERER=ON -DDREAM_DX11=ON -DDREAM_VULKAN_DX11=OFF `
  -DDREAM_WIN32_GUI=ON -DDREAM_WERROR=OFF `
  "-DSDL3_DIR=$Sdl3Root/cmake" "-DPython3_EXECUTABLE=$Python" `
  "-DDREAM_FXC=$Fxc" "-DCMAKE_RC_COMPILER=$Rc" "-DCMAKE_MT=$Mt"

cmake --build build-dx11-x86 --target mslug6_boot --parallel 8
```

配置成功时，CMake 会显示 `Direct3D 11 enabled`。如果提示找不到 `mslug6_boot` 目标，先确认上一步生成了 `src/game/extracted/mslug6_payload.bin`，再重新配置。编译内存不足时，可降低 `--parallel` 的数值。

## 本地运行

将 x86 的 `SDL3.dll` 放在 EXE 旁，并把同一套转储的副本放到 EXE 旁的 `data/cart/`。下面的命令会从已经准备好的 `src/game/cart/` 复制文件。

```powershell
$GameDir = (Resolve-Path 'build-dx11-x86/src/game').Path
$CartDir = Join-Path $GameDir 'data/cart'

New-Item -ItemType Directory -Force -Path $CartDir | Out-Null
Get-ChildItem -LiteralPath 'src/game/cart' -File | Copy-Item -Destination $CartDir
Copy-Item -LiteralPath (Join-Path $Sdl3Root 'lib/x86/SDL3.dll') -Destination $GameDir
Start-Process -FilePath (Join-Path $GameDir 'mslug6_boot.exe') -WorkingDirectory $GameDir
```

首次启动时，程序会验证 `data/cart/` 并生成运行时载荷。设置和 NVRAM 保存在此构建目录的 `data/` 下。
运行环境需要 Windows 10 或更新版本、Direct3D 11 特性级别 `11_0` 的显卡及 x86 VC++ 运行库。如果提示缺少 `MSVCP140.dll` 或 `VCRUNTIME140.dll`，安装官方页面上的 **X86** 运行库。 [DXGI 交换链要求](https://learn.microsoft.com/windows/win32/api/dxgi/ne-dxgi-dxgi_swap_effect) · [Microsoft Visual C++ 运行库](https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist/)
