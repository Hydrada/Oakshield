# Oakshield: Unreal Engine 5.7 host

The developer guide for the Oakshield host. Oakshield is an unofficial front end for Fable 2: Return to Albion and is not affiliated with that project; see [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md).

Standalone Unreal Engine 5.7 C++ host (`UnrealHost/`) for the locally compiled **Fable II** guest runtime from a Fable 2: Return to Albion installation (`refii_hostbridge.dll` ABI 248, `refii_generated.dll`, `refii_runtime.dll`, `refii_binkdecode.dll`). Focuses exclusively on **Fable II** until playable; Fable III is out of scope here.

No original game assets, saves, or upstream binaries are stored in this repository. All runtime reads come from the local game installation read-only, and all writable state (config, saves, cache, logs) is isolated under `UnrealHost/Saved/AlbionIsolated/`.

## Build, Cook & Stage (NetFxSDK-Free Recovery)

Building `AlbionHostEditor` fails on Windows machines without the legacy .NET Framework 4.6+ SDK because the Editor target pulls in `SwarmInterface.Build.cs`. This host recovers cleanly using official UE 5.7 tools without requiring NetFxSDK:

1. **Game target compilation**: `Source/AlbionHost.Target.cs` builds `TargetType.Game` (`AlbionHost Win64 Development`) with MSVC 14.44 + Windows 10 SDK (`SwarmInterface` is not part of `TargetType.Game`).
2. **Content-only cooking**: `Scripts/CreateAlbionMaterial.py` creates `/Game/Materials/M_AlbionLit` (vertex-color + `TintColor` lit material) in an isolated content-only cook project (`Saved/CookProject/AlbionHost.uproject`), cooked alongside `/Engine/Maps/Entry` via `UnrealEditor-Cmd.exe -run=cook -targetplatform=Windows`.
3. **Official staging**: `RunUAT.bat BuildCookRun -skipbuild -skipcook -stage -nopak` stages all required UE 5.7 runtime binaries, ICU data, shaders, and cooked content into `Saved/StagedBuilds/Windows/`, and overlays `AlbionHost.exe`, `Config/*.ini`, and cooked `Content/Materials/M_AlbionLit.{uasset,uexp}`.

Run the full build/cook/stage script from the repository root:

```powershell
# Full build + cook + stage (first run or after material/content changes)
.\UnrealHost\BuildAndStage.ps1

# Fast incremental C++ rebuild + binary overlay (reuses existing cook & stage)
.\UnrealHost\BuildAndStage.ps1 -SkipCook
```

## Architecture (`Source/AlbionHost/`)

| File | Responsibility |
| --- | --- |
| `AlbionHostBridge.h/.cpp` | Dynamic loader for `refii_hostbridge.dll` (ABI 248), `refii_runtime.dll` (Stage-1 mixed audio ring & `refii_bridge_rex_runtime_instance`), and `refii_binkdecode.dll`; isolated `refii.toml` + directory prep; post-boot `RefiiHostGetSaveRoot` isolation enforcement; host VFS asset callbacks (`RefiiHostSetAssetReader`, `RefiiHostSetAssetOverrideQuery`, `RefiiHostSetAssetNameResolver`) bound before `RefiiHostInitialize`; `FAlbionGuestPacer` (30 Hz); RH Z-up meters → UE5 LH Z-up cm transforms; upstream cross-ABI `Runtime::game_data_root_` 256-byte alignment guard. |
| `AlbionBnkFileSystem.h/.cpp` | Format 2 & 3 `.bnk` archive reader, zlib chunk inflation, nested bank expansion (up to 256 MB), `update` overlay, loose file indexing, FNV-1 32-bit `AssetHashIndex`, culture fallback aliases (`en-us`/`en-uk`), and transparent header+payload stitching for split `.mdl` (`globals_model_headers.bnk` 104-byte header + body) and `.tex` entries. |
| `AlbionAssetDecoders.h/.cpp` | `.ghf` gunzip heightfield decoder, `.ehf` heightfield + Xbox 360 untiling decoder, chunked terrain mesh builder with vertex colors, `.mdl` (`MeshFile`/`DefMeshF` v33–36 rigid/skinned/tree) decoder, and `.engine_level` (`LevelGraphicsFile` v11–12) prop/heightfield decoder. |
| `AlbionAudioComponent.h/.cpp` | `USynthComponent` (48 kHz stereo) pulling 6-channel planar big-endian float32 frames from `refii_runtime.dll`'s Stage-1 ring with ITU 5.1→stereo fold + Bink movie audio mix. |
| `AlbionVideoPlayer.h/.cpp` | `refii_binkdecode.dll` YUV420p→BGRA `UTexture2D` + stereo audio player with skip (`RefiiHostFinishMovie`). |
| `AlbionOverlayWidget.h/.cpp` | Slate UI overlay: Bink video surface, Front-End menu (New Game Boy/Girl + Load Save Cards), Loading screen, In-Game HUD vitals/feed, Pause tab bar, `H`-toggleable controls help, telemetry, and verified isolated save root badge. |
| `AlbionWorldActor.h/.cpp` & `AlbionHostMode.h/.cpp` | Interactive host loop sharing `UAlbionGameInstance::SharedBnkFs`, loading `/Game/Materials/M_AlbionLit`, driving Title→MainMenu presentation events, `RegisterPlayer`, region terrain/prop/entity `UProceduralMeshComponent` sync, focus-gated keyboard/mouse/gamepad XInput forwarding, audio, video, and Slate UI. |
| `AlbionGameInstance.h/.cpp` | Manages shared BNK mount, isolated guest lifecycle, and headless CLI verification probes (`-AlbionPreflight`, `-AlbionBnkProbe`, `-AlbionBootProbe`). |
| `AlbionPreflightCommandlet.h/.cpp` | Original commandlet source preserved for Editor builds when NetFxSDK is present. |

## Isolation Contract

Before any guest boot, `FAlbionHostBridge::BuildIsolationConfig` and `PrepareIsolatedDirectoriesAndConfig`:
- Refuse any `IsolatedRoot` located inside the game installation root (given with `-Install=<folder>` or the `OAKSHIELD_INSTALL` environment variable).
- Generate an isolated `Config/refii.toml` (`allow_game_relative_writes = false`, `rexnet = false`) and redirect `RefiiHostSetConfigPath`, `RefiiHostSetLogDirectory`, `--user_data_root=`, and `--cache_root=` into `UnrealHost/Saved/AlbionIsolated/`.
- Re-check `RefiiHostGetSaveRoot()` after `RefiiHostInitialize` (and mid-run if deferred), immediately shutting down if any path escapes `IsolatedRoot`.
- Never load or modify the owner's primary saves, `refii.toml`, or mod load order.

## Upstream Cross-ABI Workaround (`InstalledLanguageCultures`)

During verification, `refii_generated.dll` (compiled with Clang/libc++) crashed intermittently (~65%) right after `'New Game'` with a stack/RBP corruption (`refii_generated.dll+0x4c7ba3b` / `0x4c7ab16`, UTF-16LE `L"data"`/`L"game"` overwriting saved `RBP` and return address). Root cause: `bin/recompile/include/01/core/installed_cultures.h:166` reads `rex::Runtime::instance()->game_data_root()` (an MSVC `std::wstring` at offset `+0x00` inside `refii_runtime.dll`) as a libc++ `std::__1::__fs::filesystem::path`. Because MSVC's heap pointer `_Ptr` is 16-byte aligned (bit 0 = 0), libc++ mistakes `(_Ptr & 0xFF) >> 1` for a short-string length and underflows inline capacity inside `LanguageRoot()`.

Without modifying any file in the game installation, `FAlbionHostBridge::ApplyInstalledCulturesAbiWorkaround()` validates `Runtime::game_data_root_` right after `RefiiHostInitialize` and realigns its `ucrtbase` heap buffer to a 256-byte boundary (`low byte == 0x00`). MSVC `refii_runtime.dll` sees the exact intact path while libc++ safely sees `empty() == true` and skips `ReadInstalledCultures()`.

## Running Probes & Interactive Host

```powershell
$exe = (Resolve-Path 'UnrealHost\Saved\StagedBuilds\Windows\AlbionHost\Binaries\Win64\AlbionHost.exe').Path
$iso = (Resolve-Path 'UnrealHost\Saved').Path + '\AlbionIsolated'

# Stage 1: Bridge ABI 248 + guest memory probe + isolated config prep (no guest boot)
Start-Process -FilePath $exe -Wait -NoNewWindow -ArgumentList "-nullrhi -nosound -unattended -nop4 -stdout -FullStdOutLogOutput -AlbionPreflight `"-IsolatedRoot=$iso`""

# Stage 2: Mount all Fable II BNK archives and verify GHF, stitched MDL, and engine_level decoders
Start-Process -FilePath $exe -Wait -NoNewWindow -ArgumentList "-nullrhi -nosound -unattended -nop4 -stdout -FullStdOutLogOutput -AlbionBnkProbe `"-IsolatedRoot=$iso`""

# Stage 3: Isolated Fable II boot -> Title -> Main Menu -> New Game -> BWSSlums playable loop + live region audit
Start-Process -FilePath $exe -Wait -NoNewWindow -ArgumentList "-nullrhi -nosound -unattended -nop4 -stdout -FullStdOutLogOutput -AlbionBootProbe -AutoSkipMovies -AutoNewGame -ProbeSeconds=22 `"-IsolatedRoot=$iso`""

# Interactive windowed launch (only when not running the original game)
& $exe -windowed -ResX=1280 -ResY=720 "-IsolatedRoot=$iso"
```

### Interactive Controls

- Move with `WASD` and look with the mouse. Right-click and middle-click while moving both use Fable II’s contextual sprint and roll action. `V` resets the camera.
- `Tab` interacts, `Space` locks on, left-click attacks with melee, and `E` or `R` fires the ranged weapon. Hold and release `C` to charge and cast Will.
- Hold `1`–`5` (number row or numpad) to charge the spell assigned to that slot and release the key to cast. Set the Naga side buttons to send those keys. `C` charges through the currently assigned tiers. Hold `Shift` to open the Spell Selector, use scroll/up/down to highlight a tier and left/right to change its spell. `Q` opens the Expression Wheel. `F1`–`F4` and the arrows select the four contextual slots.
- Normal turning uses the original 0.25 multiplier on Unreal's processed mouse delta. Use `-MouseLook` with `LaunchDesktop.ps1` to opt into raw-count sensitivity. Aimed shots default to 0.12 degrees per raw count and can be adjusted with `-MouseAim`.
- `Esc` pauses or backs out, `E` or `Enter` confirms in menus, and `M` opens Quests/Maps. `H` toggles controls help and `F9` toggles telemetry.

## Verified Results & Current Scope

Verified offline/headless against a local Return to Albion installation (2026-11-27):
- **Build & Stage**: `AlbionHost Win64 Development` compiled and linked with 0 errors and 0 warnings; `/Game/Materials/M_AlbionLit` cooked and staged.
- **Stage 1 (`-AlbionPreflight`)**: **PASS (exit 0)** — `ABI=248`, `Start=present`, `Init=present`, `AudioRing=present`, `Bink=present`, `MemProbe=ok (virtual_membase=0x100000000, physical_membase=0x200000000)`.
- **Stage 2 (`-AlbionBnkProbe`)**: **PASS (exit 0)** — mounted 496 archives, 123,661 virtual files, 247,292 FNV-1 hashes; decoded GHF heightfields (`bloodstone`, `bowerlake`), stitched MDL meshes (`ch_herochild_female.mdl` 15,333 verts / 17,497 tris, `ch_herochild_male.mdl` 15,264 verts / 17,822 tris, clothing masks), and `.engine_level` prop tables.
- **Stage 3 (`-AlbionBootProbe -AutoSkipMovies -AutoNewGame -ProbeSeconds=22`)**: **5/5 CONSECUTIVE PASSES (exit 0)** — cleanly traversed Legal → Title → Main Menu → `New Game` → `RegisterPlayer` → **`Albion/BWSSlums (scenario=DefaultScenario)`**; confirmed live Hero vitals (`hero=0x42A569B0 hp=100.0/100.0`), live region audit (`5` GHF files, `8,450` tested terrain verts, `5` engine_levels, `10,473` prop instances, `10` prop MDLs and `10/10` live entity MDLs decoded), `1,439` live entities, live camera movement during controller input (`(204.1,93.7,54.7)` → `(199.2,93.1,53.9)`), Stage-1 48 kHz audio ring draining with `0` drops (~4,118 frames/run), and clean `RefiiHostShutdown`.
- **Isolation Audit**: SHA-256 of primary `refii.toml`, primary `assets\saves\*`, and primary `logs\*` verified **100% unchanged** across all runs; guest save root verified inside `UnrealHost/Saved/AlbionIsolated/Saves/Default`.

### Remaining Parity Gaps (Honest Scope)
- **Interactive D3D12 GUI / live playtest**: Headless/CLI probes verified end-to-end boot, asset decoding, input stepping, camera response, audio ring draining, and isolation; interactive windowed D3D12 rendering, live speaker audio playback, and interactive Slate/save-reload playtest remain pending owner launch/visual check.
- **Visual parity**: Terrain, static `.engine_level` props, and live entity `.mdl` meshes currently use untextured vertex-colored `M_AlbionLit` geometry (`UProceduralMeshComponent`). Fable II `.tex` DXT/Xbox-360-untiled texture decoding, skeletal bone skinning (`RefiiHostGetEntityBones`), dynamic lighting/skybox, and full GameFace `.bgf` HUD rendering are the next milestones beyond the initial playable loop.
