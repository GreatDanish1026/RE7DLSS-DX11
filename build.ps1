# RE7DLSS-DX11 2.0 (no ReShade): builds bin\RE7DLSS-DX11.dll, a REFramework plugin holding the whole
# add-on and the rdx D3D11 hook layer (src\rdx) that replaces ReShade. MSVC (Visual Studio 2022+ with
# C++ tools).
# Usage: .\build.ps1 [-Install] [-Package] [-GameDir <folder of re7.exe>]
#   -Install  copies RE7DLSS-DX11.dll to reframework\plugins, nvngx_dlss.dll, the FSR runtime and the
#             REFramework script into the game folder (game closed). A 1.x install there
#             (RE7DLSS-DX11.addon64 for ReShade) is switched off by renaming it to *.1x-off, so the two
#             never run together. The game must be on the Steam beta branch dx11_non-rt.
#   -Package  makes bin\release\RE7DLSS-DX11-<version>.zip for Fluffy Mod Manager: one folder,
#             RE7DLSS-DX11, with modinfo.ini and the files as they go in the game folder, including
#             REFramework's TDB49 build (third_party\reframework\SOURCE.md).
param(
    [switch]$Install,
    [switch]$Package,
    [string]$GameDir = "E:\SteamLibrary\steamapps\common\RESIDENT EVIL 7 biohazard"
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$exe = "re7.exe"
$name = "RE7DLSS-DX11"

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
# vcvars64.bat runs vswhere by name; PATH entries with parentheses in odd places (a Steam tool's
# folder) break cmd's parsing of vcvars, so only the Windows folders are kept for the build.
$env:PATH = "$(Split-Path $vswhere);$env:SystemRoot\System32;$env:SystemRoot;$env:SystemRoot\System32\WindowsPowerShell\v1.0"
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "Visual Studio with the C++ x64 tools not found." }
$vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"

$obj = "$root\bin\obj2"
New-Item -ItemType Directory -Force $obj | Out-Null
$dll = "$root\bin\$name.dll"

# src\rdx comes first: its reshade.hpp stands in for ReShade's (third_party\reshade: ReShade 6.8.0's
# add-on headers, for the API types).
$inc = "/I `"$root\src\rdx`" /I `"$obj`" /I `"$root\src`" /I `"$root\third_party\imgui`" /I `"$root\third_party\reshade\include`" " +
       "/I `"$root\third_party\dlss\include`" /I `"$root\third_party\fidelityfx\api\include`" /I `"$root\third_party\fidelityfx\upscalers\include`""
$sources = @("main.cpp", "upscaler.cpp", "dlss.cpp", "bridge.cpp", "fsr.cpp", "refplugin.cpp",
             "rdx\rdx_events.cpp", "rdx\rdx_api.cpp", "rdx\rdx_hooks.cpp", "rdx\rdx_overlay.cpp", "rdx\rdx_convert.cpp") |
           ForEach-Object { "`"$root\src\$_`"" }
$cmd = @(
    "call `"$vcvars`" >nul",
    "fxc /nologo /T vs_5_0 /E VsMain /O3 /Vn kBlitVs /Fh `"$obj\blit_vs.h`" `"$root\src\blit.hlsl`" >nul",
    "fxc /nologo /T ps_5_0 /E PsMain /O3 /Vn kBlitPs /Fh `"$obj\blit_ps.h`" `"$root\src\blit.hlsl`" >nul",
    "fxc /nologo /T cs_5_0 /E main /O3 /Vn kRcasCs /Fh `"$obj\rcas_cs.h`" `"$root\src\rcas.hlsl`" >nul",
    "fxc /nologo /T vs_5_0 /E VsMain /O3 /Vn kDownVs /Fh `"$obj\down_vs.h`" `"$root\src\downsample.hlsl`" >nul",
    "fxc /nologo /T ps_5_0 /E PsMain /O3 /Vn kDownPs /Fh `"$obj\down_ps.h`" `"$root\src\downsample.hlsl`" >nul",
    "fxc /nologo /T cs_5_0 /E main /O3 /Vn kMvFixCs /Fh `"$obj\mvfix_cs.h`" `"$root\src\mvfix.hlsl`" >nul",
    "fxc /nologo /T cs_5_0 /E main /O3 /Vn kExposureCs /Fh `"$obj\exposure_cs.h`" `"$root\src\exposure.hlsl`" >nul",
    "fxc /nologo /T cs_5_0 /E main /O3 /Vn kEffMaskCs /Fh `"$obj\effmask_cs.h`" `"$root\src\effmask.hlsl`" >nul",
    "fxc /nologo /T cs_5_0 /E main /O3 /Vn kEffViewCs /Fh `"$obj\effview_cs.h`" `"$root\src\effview.hlsl`" >nul",
    "cl /nologo /c /O2 /MT /W3 /Fo`"$obj\\`" `"$root\src\rdx\rdx_slots.c`"",
    ("cl /nologo /std:c++17 /O2 /EHsc /MT /W3 /MP /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX $inc /Fo`"$obj\\`" " +
     ($sources -join ' ') + " `"$obj\rdx_slots.obj`" " +
     "user32.lib advapi32.lib ole32.lib d3d11.lib d3d12.lib dxgi.lib `"$root\third_party\dlss\lib\nvsdk_ngx_s.lib`" " +
     "/link /DLL /OUT:`"$dll`" /PDB:`"$obj\$name.pdb`" /DEBUG /OPT:REF")
) -join " && "
cmd /c $cmd
if ($LASTEXITCODE) { throw "build failed" }
Write-Host "Built $dll"

# NVIDIA's signed DLSS runtime (310.9.16; not in git).
$ngx = "$root\third_party\bin\nvngx_dlss.dll"
# AMD's signed FSR runtime (FSR SDK 2.4.0, Kits\FidelityFX\signedbin; not in git), next to the exe.
$ffx = "$root\third_party\fidelityfx\bin"
$ffxFiles = "amd_fidelityfx_loader_dx12.dll", "amd_fidelityfx_upscaler_dx12.dll"
foreach ($f in $ffxFiles) { if (($Install -or $Package) -and -not (Test-Path "$ffx\$f")) { throw "$f not found in $ffx" } }
if ($Install) {
    if (-not (Test-Path $ngx)) { throw "nvngx_dlss.dll not found in third_party\bin" }
    if (-not (Test-Path "$GameDir\$exe")) { throw "$exe not found in $GameDir (pass -GameDir)" }
    if (Get-Process ([IO.Path]::GetFileNameWithoutExtension($exe)) -ErrorAction SilentlyContinue) { throw "Close the game first." }
    if (-not (Test-Path "$GameDir\dinput8.dll")) { Write-Warning "REFramework (dinput8.dll) not installed: $name 2.0 is a REFramework plugin and needs it" }
    New-Item -ItemType Directory -Force "$GameDir\reframework\plugins", "$GameDir\reframework\autorun" | Out-Null
    Copy-Item $dll "$GameDir\reframework\plugins" -Force
    Copy-Item $ngx $GameDir -Force
    foreach ($f in $ffxFiles) { Copy-Item "$ffx\$f" $GameDir -Force }
    # REFramework companion script: sets the render scale for the render resolution dropdown.
    Copy-Item "$root\reframework\$name.lua" "$GameDir\reframework\autorun" -Force
    # 1.x (the ReShade add-on) off, so it and 2.0 never both replace the TAA.
    $old = "$GameDir\$name.addon64"
    if (Test-Path $old) {
        Move-Item $old "$old.1x-off" -Force
        Write-Host "Switched off 1.x: $name.addon64 -> $name.addon64.1x-off"
    }
    Write-Host "Installed to $GameDir"
}

if ($Package) {
    $refw = "$root\third_party\reframework\dinput8.dll"
    if (-not (Test-Path $ngx)) { throw "nvngx_dlss.dll not found in third_party\bin" }
    if (-not (Test-Path $refw)) { throw "dinput8.dll not found in third_party\reframework (see SOURCE.md there)" }
    $version = [regex]::Match((Get-Content "$root\src\version.h" -Raw), 'RD_VERSION "([^"]+)"').Groups[1].Value
    $stage = "$root\bin\release\$name-$version"
    $mod = "$stage\$name"
    if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
    New-Item -ItemType Directory -Force "$mod\reframework\autorun", "$mod\reframework\plugins", "$mod\$name-licenses" | Out-Null

    # Files installed into the game folder (where re7.exe is).
    Copy-Item $ngx, $refw $mod
    Copy-Item $dll "$mod\reframework\plugins"
    foreach ($f in $ffxFiles) { Copy-Item "$ffx\$f" $mod }
    Copy-Item "$root\reframework\$name.lua" "$mod\reframework\autorun"
    Copy-Item "$root\README.md" "$mod\$name-README.md"
    Copy-Item "$root\THIRD_PARTY_NOTICES.txt" "$mod\$name-THIRD_PARTY_NOTICES.txt"
    Copy-Item "$root\LICENSE" "$mod\$name-licenses\$name-LICENSE.txt"
    Copy-Item "$root\third_party\dlss\LICENSE.txt" "$mod\$name-licenses\NVIDIA-DLSS-LICENSE.txt"
    Copy-Item "$root\third_party\reshade\LICENSE.md" "$mod\$name-licenses\ReShade-LICENSE.md"
    Copy-Item "$root\third_party\reframework\LICENSE.txt" "$mod\$name-licenses\REFramework-LICENSE.txt"
    Copy-Item "$root\third_party\fidelityfx\license.md" "$mod\$name-licenses\AMD-FSR-LICENSE.txt"

    # Fluffy Mod Manager's mod information (key=value, one per line).
    @(
        "name=$name - DLSS and FSR for Resident Evil 7 (DirectX 11 version)",
        "version=v$version",
        "description=For the DirectX 11 (non-ray-tracing) version of Resident Evil 7 (Steam beta branch dx11_non-rt). Replaces the game's TAA with NVIDIA DLSS or AMD FSR 3.1 / FSR 4: native anti-aliasing, or upscaling with the game's bloom, tonemapping, lens effects and film grain at full resolution; an effect mask against ghosting on particles and effects; sharper textures and a sharpening slider. A REFramework plugin (included: REFramework's TDB49 build); ReShade is no longer needed. DLSS needs an NVIDIA RTX card, FSR any Direct3D 12 capable card. Settings: REFramework's menu (Insert), $name; F9 switches upscaling on and off. Uninstall 1.x first.",
        "author=GreatDanish"
    ) | Set-Content "$mod\modinfo.ini" -Encoding ascii

    # Zip with forward-slash entry names (Compress-Archive in PowerShell 5.1 writes backslashes).
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $zip = "$root\bin\release\$name-$version.zip"
    if (Test-Path $zip) { Remove-Item $zip -Force }
    $archive = [IO.Compression.ZipFile]::Open($zip, [IO.Compression.ZipArchiveMode]::Create)
    try {
        Get-ChildItem $stage -Recurse -File | ForEach-Object {
            $entry = $_.FullName.Substring($stage.Length + 1).Replace('\', '/')
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $_.FullName, $entry,
                [IO.Compression.CompressionLevel]::Optimal)
        }
    } finally { $archive.Dispose() }
    Write-Host "Packaged $zip"
    Get-ChildItem $stage -Recurse -File | ForEach-Object {
        "{0,-60} {1,12:N0}" -f $_.FullName.Substring($stage.Length + 1), $_.Length
    }
}
