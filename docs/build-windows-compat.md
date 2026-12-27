# Windows compatibility builds

For static EXE packages, build on a modern Windows development machine with MSVC, Ninja, CMake 3.24 or newer,
Python 3.11 or newer and the Windows SDK including `fxc.exe`. Follow the
[cartridge preparation instructions](../README.md#prepare-the-rom-data) first.
Use separate build and package directories for each architecture.
For [MinGW DLL packages](framework-aot.md#build-a-dll-package), both architectures
target Windows 7 SP1 or later. Use the x86 MSVC build below for XP.

| Release target | CPU | Automatic renderer order |
| --- | --- | --- |
| Windows 7 SP1 x64 | x86-64 | Direct3D 11, Vulkan, Direct3D 9Ex, OpenGL 3.3 |
| Windows XP SP3 x86 | x86 with SSE2 | Direct3D 11, Direct3D 9Ex, Direct3D 9, OpenGL 3.3 |

These are compatibility targets. The original systems still need hardware testing.
Windows XP skips the missing DX11 and 9Ex interfaces. Traditional D3D9 requires Shader
Model 3.0, hardware vertex processing and dynamic textures. OpenGL needs a driver
providing a 3.3 core context. Windows 7 can use DX11 on a feature level 11_0 adapter.

## Shared build settings

The [x64 build](../README.md#windows) defaults to `DREAM_WINDOWS_COMPAT=win7` in a
fresh combined MSVC build directory. Use `native` to opt out of compatibility linking.
The compatibility configurations link the static MSVC runtime. CMake downloads
[YY-Thunks 1.2.3](https://www.nuget.org/packages/YY-Thunks/1.2.3) and verifies its SHA-256.
For offline builds, unpack the NuGet package and set `FETCHCONTENT_SOURCE_DIR_YY_THUNKS`
to the directory containing `build/native/objs`.

## Build the x86 SDL3 DLL

Use the **x64_x86 Cross Tools Command Prompt** for Visual Studio and launch PowerShell
in it. Verify `$env:VSCMD_ARG_TGT_ARCH` is `x86`. Unpack the
[SDL 3.4.22 source archive](https://github.com/libsdl-org/SDL/releases/tag/release-3.4.22)
into a separate SDK directory. Set the `SDL3_SOURCE` environment variable to that directory. This build
uses DirectSound and disables SDL's own renderers. The application supplies its graphics
backends. The standard x86 VC DLL can import APIs missing on XP.

```powershell
$src = $env:SDL3_SOURCE
$prefix = Join-Path $PWD 'build-sdl-xp/install'
cmake -S $src -B build-sdl-xp -G Ninja -DCMAKE_BUILD_TYPE=Release `
  "-DCMAKE_INSTALL_PREFIX=$prefix" -DCMAKE_TRY_COMPILE_CONFIGURATION=Release `
  "-DCMAKE_SHARED_LINKER_FLAGS=/SUBSYSTEM:WINDOWS,5.01" `
  -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_LIBC=OFF `
  -DSDL_TESTS=OFF -DSDL_TEST_LIBRARY=OFF -DSDL_EXAMPLES=OFF `
  -DSDL_VULKAN=OFF -DSDL_GPU=OFF -DSDL_RENDER=OFF `
  -DSDL_OPENGLES=OFF -DSDL_OPENGL=ON -DSDL_WASAPI=OFF `
  -DSDL_DIRECTX=ON -DSDL_CAMERA=OFF -DSDL_XINPUT=ON
cmake --build build-sdl-xp --parallel 4
cmake --install build-sdl-xp
```

## Build the x86 launcher

From the same shell, in the repository root, use the following commands.
This configuration does not look for the Vulkan SDK or loader.

```powershell
cmake -S . -B build-xp -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_TRY_COMPILE_CONFIGURATION=Release -DDREAM_WINDOWS_COMPAT=xp `
  -DAW_FRAMEWORK_DLL=OFF -DDREAM_NETPLAY=ON -DDREAM_EXTRA_FILTERS=ON `
  -DDREAM_RENDERER=ON -DDREAM_WIN32_GUI=ON -DDREAM_WERROR=OFF `
  "-DSDL3_DIR=$prefix/cmake"
cmake --build build-xp --target mslug6_boot --parallel 4
pwsh -File tools/package_release.ps1 -BuildDir build-xp -OutDir dist/MetalSlug6-x86-release
```

The x86 window includes [P2P play](netplay.md#cross-architecture-rollback-timing)
by default. Pass `-DDREAM_NETPLAY=ON` when reusing an older offline cache.
To omit netplay, use `-DDREAM_NETPLAY=OFF`. Keep the XP-compatible SDL3 DLL
next to both executables if you also build the `mslug6_lan` test driver.

The build copies the matching SDL3 DLL next to the executable and checks both files for
machine type, subsystem version and known incompatible direct imports. Run the check
again if you replace a DLL. Use `win7` instead of `xp` for the x64 package.

```powershell
python tools/check_windows_imports.py xp build-xp/game/mslug6_boot.exe build-xp/game/SDL3.dll
```

The check covers known loader regressions. Test the packaged application on the target OS
with the vendor's graphics driver. Check automatic selection, the Tab menu, audio, window
resize and recovery after switching applications. For P2P, test both room roles and a loading transition. Force traditional D3D9 with
`--dx9classic`. The existing `--dx9` and `--dx9ex` options still select 9Ex first.
Keep each package with its own SDL3 DLL. The packager reads `game/profile/project.json` in
the build directory and refuses to overwrite a nonempty destination. The example uses a fresh
`-OutDir`. Omitting it selects `dist/MetalSlug6-x86/` for this XP build.
