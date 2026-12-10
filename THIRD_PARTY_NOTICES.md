# Third-party notices

This project is an independent Unreal Engine 5.7 host. It is not part of, and is not endorsed by, **Fable 2: Return to Albion** or its authors.

## What comes from Fable 2: Return to Albion

- **Runtime dependency, not redistributed.** At run time the host loads the user's own installed Return to Albion libraries (`refii_hostbridge.dll`, `refii_generated.dll`, `refii_runtime.dll`, `refii_binkdecode.dll`) and reads game data from that installation read-only. None of those binaries, the game's assets or any saves are in this repository.
- **Ported logic.** Some host code reimplements behaviour from the Return to Albion launcher source (the Godot/C# `sdk/src/Engine` tree) in C++ so the host matches the original's file formats, UI and mod API. The mod API preamble in `AlbionModHost.cpp` reproduces the `Engine_ModLua.cs` Lua preamble text so existing `.f2mod` packages behave the same. The files and the upstream sources they draw on are listed below.

| Host file | Upstream sources referenced |
| --- | --- |
| `AlbionAssetDecoders.cpp` | Engine_EhfSplat, Engine_EngineLevelFile, Engine_MdlData, Engine_MdlFoliage, Engine_PropDrawRange, Engine_WaterMask |
| `AlbionBgfPresentation.cpp` | Engine_BgfDocument, Engine_FrontEndCardChoice, Engine_FrontEndMenuView, Engine_FrontEndSaveCards, Engine_FrontEndTitle, Engine_HudView, Engine_HudWorldIcons, Engine_UiBindings, Engine_UiKeyGlyphs, Engine_UiLiveValues, Engine_UiMenuConstants, Engine_UiOwnedBook, Engine_UiRestState, Engine_UiSceneBuilder, Engine_UiSpellAssign, Engine_UiTimeline, Engine_UiWidescreen |
| `AlbionBgfPresentation.h` | Engine_FrontEndCardChoice, Engine_HudView, Engine_UiHeadlessElements, Engine_UiOwnedBook, Engine_UiSlideStatements |
| `AlbionBitmapFont.cpp` | Engine_UiKeyGlyphs, Engine_UiTextMarkup |
| `AlbionBitmapFont.h` | Engine_UiKeyGlyphs |
| `AlbionBnkFileSystem.cpp` | Engine_BnkFileSystem, Engine_TexHeader |
| `AlbionGameInstance.cpp` | Engine_UiBehaviourEvents |
| `AlbionHostBridge.cpp` | Engine_ClassicFeed, Engine_LightingFrame, HostBridge (attachments), Fable2Bridge (minimap live) |
| `AlbionHostBridge.h` | HostBridge (EntityAppearance draw rule) |
| `AlbionModHost.cpp` | Engine_AbilityRecords, Engine_ItemDetails, Engine_ModLua, Engine_UiAbilityPage, Engine_UiAbilitySource, Engine_UiItemStats, Engine_UiRealEstatePage, refii_mod_events.h |
| `AlbionModHost.h` | Engine_AbilityRecords, Engine_UiAbilityPage, Engine_UiLogbookPage, Engine_UiModMenuCommand |
| `AlbionTexDecoder.cpp` | Engine_LhTexCodec |
| `AlbionWorldActor.cpp` | Engine_EntityAttachments, Engine_LevelProps, GameEntities (principals), Engine_LightingFrame, Engine_MdlMaterial, Engine_PropDrawRange, Engine_PauseBackKeys, Engine_UiAbilityPage, Engine_UiBindings, Engine_UiBoxes, Engine_UiCrimePage, Engine_UiGameTemplates, Engine_UiHudTopBox, Engine_UiItemPage, Engine_UiLogbookPage, Engine_UiModals, Engine_UiOptionsPage, Engine_UiOwnedBook, Engine_UiOwnedSurfaces, Engine_UiPauseMapKey, Engine_UiQuestBoxPage, Engine_UiRealEstatePage, Engine_UiScreenInput, Engine_UiScreenLevel, Engine_UiShopFrontPage, Engine_UiSpellAssignSet, Engine_UiWorldMapPage, Engine_WaterTheme |
| `AlbionWorldActor.h` | Engine_UiDisplayBoxes, Engine_UiPauseMapKey |

Our own work includes the Unreal host, the desktop launch script (`UnrealHost/Scripts/LaunchDesktop.ps1`), the QA harness, and the oak-leaf shield application icon (`UnrealHost/Build/Windows/`). That icon is original artwork made for this project and is not taken from the Return to Albion launcher.

## Fable 2: Return to Albion licence

The ported portions above are used under the following licence, reproduced from the Return to Albion `LICENSE` file:

```
MIT License

Copyright (c) 2026 Ryan Matthew Fisher (Loreaxe), Matthew (adarec1994), Mirai-Miki 
and the Fable 2: Return to Albion contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

Fable II and its assets belong to their respective owners. This project ships none of them.
