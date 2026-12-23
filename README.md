# VSRO 1.188 RTX Remix

Installs [NVIDIA RTX Remix](https://github.com/NVIDIAGameWorks/rtx-remix) **1.6.1** (x86 games release) into a
Silkroad Online vSRO 1.188 client.

> **Status: early base.** Remix loads with the client and creates its renderer. In-game rendering has not been
> tested yet, and there are no remastered textures, models, lights or game-specific settings so far.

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

The installer downloads Remix (about 860 MB) from NVIDIA's official GitHub release, checks its SHA-256 and copies
it into the game folder. It does not change any original game files. Remix is not stored in this repository because
some of its files are larger than GitHub's 100 MB limit.

Already have the zip? Run:

```powershell
powershell -ExecutionPolicy Bypass -File install.ps1 -GameDir "C:\Path\To\Silkroad" -ZipPath "C:\Path\To\remix.zip"
```

## Uninstall

Run `uninstall.bat` and enter the same folder. Only files added by the installer are removed; `rtx.conf` and the
`rtx-remix` folder (logs, captures, mods) are kept.

## Troubleshooting

- **`Á¢¼Ó ½ÇÆÐ(9)`** is garbled Korean for "Connection failed (9)". The client cannot reach its server. This is not
  caused by Remix.
- Remix logs are in `rtx-remix\logs` inside the game folder.

## Credits

RTX Remix is made by NVIDIA and is covered by its own licences, which are copied to `.trex\licenses` on install.
Silkroad Online belongs to its respective owners. This is an unofficial fan project.
