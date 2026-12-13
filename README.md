# RE7DLSS-DX11 2.0.0

REFramework plugin for the **DirectX 11 version of Resident Evil 7** (Resident Evil 7 biohazard, Steam beta
branch `dx11_non-rt`, without ray tracing) that replaces the game's TAA with **NVIDIA DLSS** or
**AMD FSR 3.1 / FSR 4**. For the current DirectX 12 version of the game, use RE7DLSS instead.

## 2.0.0

- **No ReShade needed.** RE7DLSS-DX11 is now a REFramework plugin (`reframework\plugins\RE7DLSS-DX11.dll`)
  with its own DirectX 11 hooks in place of ReShade's; what it does is unchanged. REFramework
  comes with it, as before.
- **Settings in REFramework's menu** (Insert key), saved in `RE7DLSS-DX11.ini`; 1.x's settings come
  over from `ReShade.ini` the first time.
- **Crash logging** from the DirectX 12 mods: a crash is written to `RE7DLSS-DX11.log` (where, and the
  stack) with a working `RE7DLSS-DX11-crash.dmp`.
- Tested on all render resolutions with DLSS and FSR, switching between them in game.

## What it does

- **Native anti-aliasing**: at 100% render resolution, DLSS (DLAA) or FSR anti-alias at native
  resolution.
- **Upscaling**: below 100%, DLSS or FSR upscale to your screen resolution, and the game's bloom,
  tonemapping, lens effects and film grain run at full resolution.
- **Render resolution dropdown**: Native, Quality (67%), Balanced (58%), Performance (50%), or the
  game's own Image Quality slider. The bundled REFramework sets it.
- **Upscaler**: Auto (DLSS on NVIDIA RTX cards, FSR on others), DLSS, or FSR. AMD's FSR runtime is
  Direct3D 12 only, so FSR runs on a Direct3D 12 device next to the game's, with the images shared
  between the two; on Radeon cards that support it, AMD's runtime picks FSR 4.
- **DLSS model**: Automatic (K at Native, Quality and Balanced, M at Performance), or K, J, L or M.
  Changing the render resolution in the menu sets it back to Automatic.
- **Clean upscaling at low resolutions**: the RE Engine's motion vectors include each frame's camera
  jitter; the add-on takes it out before DLSS and FSR get them (in Resident Evil 3's DirectX 11
  version, the jitter left soft striped patches on still faces at Performance). It also gives the
  game a longer jitter sequence while upscaling (32 positions at Performance instead of the game's
  16), as DLSS asks for.
- **Effect mask** (1.1.0, on by default): the game's anti-aliasing has no mask for particles, fire,
  smoke and other effects, so the add-on makes one by comparing the picture just before the game
  draws its effects with the picture after. DLSS and FSR then trust the current frame more there,
  against ghosting and smearing on effects. The volumetric fog is left out of it.
- **Sharpening** slider (off by default): AMD's contrast-adaptive sharpening (RCAS) after DLSS, or
  FSR's own for FSR.
- **Sharper textures** (on by default): when upscaling, textures are sampled as at your screen
  resolution (mip bias, as NVIDIA recommends), following the render resolution as it changes.
- **F9** switches upscaling on and off, to compare with the game's TAA.

## Requirements

- Resident Evil 7 on the Steam beta branch **dx11_non-rt** (Properties > Betas), with DirectX 11
  selected and **TAA** anti-aliasing (the plain TAA option).
- DLSS: an NVIDIA RTX graphics card. FSR: any graphics card with Direct3D 12 support, Windows 10 or
  later.
- REFramework (included). ReShade isn't needed any more.

## Install

**Updating from 1.x**: uninstall RE7DLSS-DX11 1.x first (in Fluffy Mod Manager, or delete
`RE7DLSS-DX11.addon64`). While `RE7DLSS-DX11.addon64` is still there, 2.0 stays off and says so in its menu
section, so the two never run together. ReShade can then be removed too, unless you use it for
something else.

**With Fluffy Mod Manager**: put `RE7DLSS-DX11-2.0.0.zip` in Fluffy Mod Manager's `Games\RE7\Mods`
folder (or drag it onto the manager) and enable it. **By hand**: copy the contents of the zip's
`RE7DLSS-DX11` folder into the game folder (where `re7.exe` is).

It installs:

- `reframework\plugins\RE7DLSS-DX11.dll` (the plugin), `nvngx_dlss.dll` (NVIDIA's DLSS 310.9.16) and
  `amd_fidelityfx_loader_dx12.dll`, `amd_fidelityfx_upscaler_dx12.dll` (AMD's FSR SDK 2.4.0 runtime).
- `dinput8.dll`: **REFramework**, the build for this version of the game (TDB49, from REFramework
  nightly 01366). It replaces any REFramework already in
  the folder; newer REFramework builds don't support this game version.
- `reframework\autorun\RE7DLSS-DX11.lua`: sets the render resolution chosen in the menu.

## Settings

REFramework's menu (Insert key), **RE7DLSS-DX11**; saved in `RE7DLSS-DX11.ini` next to `re7.exe`.

- **Settings**: upscaling on/off (F9), upscaler, render resolution, DLSS model, sharpening.
- **Status**: what's running (upscaler, render size, native or upscaling), or why it isn't.
- **Advanced**: upscaling below 100% (off: the upscaler anti-aliases at the render resolution and
  the game stretches the result), the game's film grain at full resolution, the longer jitter
  sequence, the effect mask (and a view of it for testing), sharper textures, the game's exposure for DLSS (off by default: in Resident Evil 2 it
  made characters' dithered fade look see-through), and testing switches and a frame capture tool
  for development.

## Notes

- Not supported: frame generation, and Ray Reconstruction (this version of the game has no ray
  tracing).
- If the NVIDIA app's DLSS override (model preset) is set, the driver uses that model whatever the
  DLSS model setting here says.
- Not tested yet: RenoDX HDR, and FSR 4 on Radeon cards.
- `RE7DLSS-DX11.log` next to `re7.exe` records what the plugin found and did, and any crash.
- ReShade (for RenoDX, for example) installed alongside 2.0: not tested yet.

## Licence

MIT (LICENSE). Third-party licences in `RE7DLSS-DX11-licenses` and THIRD_PARTY_NOTICES.txt.
