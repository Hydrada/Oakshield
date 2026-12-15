# Oakshield

Oakshield is an unofficial Unreal Engine 5.7 front end for Fable 2: Return to Albion. It loads the game runtime from your own Return to Albion installation and draws the world, HUD, menus and video in Unreal. Saves, logs and settings stay in Oakshield's own folder, so your normal installation and saves are left alone.

Oakshield is not part of Return to Albion and is not endorsed by its authors. It needs a working Return to Albion installation and ships none of its files or any game assets.

## Download & Play (Windows)

You don't need Unreal Engine or Visual Studio to play.

1. Download **`Oakshield-*-win64.zip`** from the [Latest Release](https://github.com/Hydrada/Oakshield/releases/latest).
2. Extract the zip anywhere **outside** your Return to Albion folder (for example `C:\Games\Oakshield`).
3. Double-click **`Play Oakshield.bat`**.
4. The first time you run it, select your **Fable 2: Return to Albion** folder (the folder containing `bin\` and `assets\`) when prompted. Oakshield remembers it for future launches and keeps its own saves in `Data\`.

## Requirements

- Windows 10 or 11, x64, with a DirectX 12 GPU.
- A local Fable 2: Return to Albion installation.
- *(Only if building from source)* Unreal Engine 5.7 with MSVC 14.44 and the Windows 10 SDK.

## Build from Source

```powershell
.\UnrealHost\BuildAndStage.ps1            # full build, cook and stage
.\UnrealHost\BuildAndStage.ps1 -SkipBuild # restage only
.\UnrealHost\Scripts\PackageRelease.ps1   # create distributable win64 zip
```

## Run from Source Build

Tell Oakshield where Return to Albion is installed, either once with an environment variable or on each launch:

```powershell
setx OAKSHIELD_INSTALL "D:\Games\Fable Return to Albion"
.\UnrealHost\Scripts\LaunchDesktop.ps1 -Windowed

# or
.\UnrealHost\Scripts\LaunchDesktop.ps1 -Install "D:\Games\Fable Return to Albion" -Windowed
```

Oakshield refuses to start if its data folder would sit inside the game installation.

## Documentation

- [Host developer guide](UnrealHost/README.md): architecture, build details, isolation rules and probes.
- [Third-party notices](THIRD_PARTY_NOTICES.md): what comes from Return to Albion and under which licence.

## Licence

MIT, see [LICENSE](LICENSE). Code ported from Return to Albion stays under its own MIT licence; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Fable II belongs to its respective owners.
