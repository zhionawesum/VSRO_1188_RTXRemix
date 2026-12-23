# VSRO 1.188 RTX Remix

Installs [NVIDIA RTX Remix](https://github.com/NVIDIAGameWorks/rtx-remix) **1.6.1** (x86 games release) into a
Silkroad Online vSRO 1.188 client.

> **Status: playable base.** The world is path traced and the interface works. There are no remastered textures,
> models or hand-placed lights yet.

## What it does

- **Camera and ground:** meshes stay in place and the ground is drawn with its real textures.
- **Interface:** every 2D element is shown automatically, so nothing has to be tagged by hand.
- **Sun and moon:** the main light follows the client's own day/night clock.
- **Buildings:** walls made of several see-through layers no longer vanish while the camera moves.
- **Characters:** every character is ray traced, also when a name label is drawn before it or the mouse is over a name.
- **Draw distance:** two sliders set how far away small objects (benches, lamp posts) and everything else stay visible.
- **Lamps, fires and windows:** street lamps and lit windows glow at night, torches and campfires always give light.
- **Effects:** portals, magic and glowing weapons light up their surroundings in their own colour.
- **Distance fade:** far-away buildings fade into the sky instead of popping in and out.
- **Water:** rivers, lakes and fountains have their own water colour.
- **Moving textures:** textures that the client moves, such as the water in fountains, move in the ray-traced image too.
- **Trees and plants:** leaves let light through and are lit softly instead of flat.
- **GM console:** opens with Shift+~ on keyboards where ~ is a dead key, such as US-International (game master accounts only).
- **Weather:** rain and snow replace the sharp sunlight by soft, grey light.
- **Normals:** characters are lit by the pose they are in, rotated objects are lit from the right side, and edges under 60 degrees are smooth.
- **Enhanced gear:** the moving glow on enhanced (+) weapons and armour is visible.
- **Portrait:** the face at the top left is no longer squeezed on wide screens.
- **Shiny gear:** armour and weapons show their own texture instead of a black reflection image.
- **Glow:** the client's glow effect no longer covers the path-traced image.

This needs a small compatibility layer (`bin/d3d9.dll`, source in `src/`), because Remix cannot read some of the
client's drawing methods by itself. The game loads it, and it loads Remix, which is installed as `d3d9_remix.dll`.

## Requirements

- Your own vSRO 1.188 client (no game files are included here) and a server to connect to
- 64-bit Windows 10 or 11
- A ray tracing capable graphics card with a recent driver (tested on a GeForce RTX 4070 Ti SUPER)
- About 3 GB of free disk space while installing

## Install

1. Click **Code > Download ZIP** on this page and unpack it anywhere.
2. Close Silkroad and run `install.bat`.
3. Enter the path of your Silkroad folder, the one that contains `sro_client.exe`.
4. Start the game as usual. **Alt+X** opens the Remix menu.

While the Remix menu is open, two sliders are shown at the bottom left:

- **Small object draw distance:** 480 (the client's own distance) to 8000.
- **Large object draw distance:** 2500 (the client's own maximum) to 8000. At the lowest setting the game's own view distance option applies.

Your choice is kept in `vsro_compat.ini` in the game folder. High values are very demanding. Measured in Constantinople at 1280x720
on an RTX 4070 Ti SUPER: 480/2500 about 45 fps, 2000/2500 about 40 fps, 4400/4400 16 fps, 8000/8000 4 fps.

The installer downloads Remix (about 860 MB) from NVIDIA's official GitHub release, checks its SHA-256 and copies
it into the game folder. It does not change any original game files. Remix is not stored in this repository because
some of its files are larger than GitHub's 100 MB limit.

Already have the zip? Run:

```powershell
powershell -ExecutionPolicy Bypass -File install.ps1 -GameDir "C:\Path\To\Silkroad" -ZipPath "C:\Path\To\remix.zip"
```

## Uninstall

Run `uninstall.bat` and enter the same folder. Only files added by the installer are removed; `rtx.conf`,
`vsro_compat.ini` and the `rtx-remix` folder (logs, captures, mods) are kept.

## Troubleshooting

- **`Á¢¼Ó ½ÇÆÐ(9)`** is garbled Korean for "Connection failed (9)". The client cannot reach its server. This is not
  caused by Remix.
- **Ground or interface looks wrong:** the installer keeps an `rtx.conf` that was already there. Replace it with the one
  from this download.
- **Characters look see-through:** a GM character that is invisible is drawn that way by the client.
- **The sun does not move the shadows:** this only works with the original 1.188 `sro_client.exe`; other builds keep
  the client's fixed light direction. The sliders, lamp lights and weather do not work there either.
- **Sunlight too strong or too weak:** change `rtx.lightConversionDistantLightFixedIntensity` in `rtx.conf`.
- **No fade into the sky:** set `rtx.viewDistance.distanceMode = 0` in `rtx.conf`.
- **Nights too dark or too bright:** change `rtx.autoExposure.evMinValue` in `rtx.conf`; lower is brighter.
- **Surfaces too matte or too shiny:** change `rtx.legacyMaterial.roughnessConstant` in `rtx.conf`.
- Remix logs are in `rtx-remix\logs` inside the game folder.

## Credits

RTX Remix is made by NVIDIA and is covered by its own licences, which are copied to `.trex\licenses` on install.
Silkroad Online belongs to its respective owners. This is an unofficial fan project.
