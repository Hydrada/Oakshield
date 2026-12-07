#pragma once

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"

class FAlbionBnkFileSystem;

struct FAlbionModMenuEntryDef
{
    FString Name;
    FString Tag;
    FString Opens;
    FString Command;
};

struct FAlbionModMenuDef
{
    FString Name;
    FString OwnerMod;
    FString TitleTag;
    FString Source; // "rows" for dynamic Lua-populated menus
    TArray<FAlbionModMenuEntryDef> Entries;
};

struct FAlbionModStatedRow
{
    FString Name;
    FString Label;
    FString Command;
    bool bGhosted = false;
};

struct FAlbionModNotice
{
    uint32 Id = 0;
    int32 Player = 1;
    FString Title;
    FString Text;
    float Seconds = 4.0f;
    double ReceivedAt = 0.0;
};

struct FAlbionModMenuViewRow
{
    FString Name;
    FString Label;
    FString Opens;
    FString Command;
    FString OwnerMod;
    bool bIsFolder = false;
    bool bGhosted = false;
};

struct FAlbionItemDetailsResult
{
    bool bValid = false;
    uint32 RecordHash = 0;
    FString DisplayName;
    FString Description;
    FString IconTexPath;
    int32 BasePrice = -1;
    int32 Rating = 0;
    int32 Category = 0;
    bool bUsable = false;
    TPair<FString, FString> PrimaryStat;
    TArray<TPair<FString, FString>> StatLines;
    TArray<FString> Augments;

    // Stock 3D menu preview metadata from globals.gdb (GUIScreenMesh / ModelFile + offsets)
    uint32 PreviewMeshHash = 0;
    FVector3f PreviewTranslation = FVector3f::ZeroVector;
    FVector3f PreviewRotation = FVector3f::ZeroVector;
    float PreviewScale = 0.0f;
    int32 PreviewRotationAxis = 0;
};

struct FAlbionRealEstateGdbDetails
{
    bool bValid = false;
    FString BuildingName;
    FString Address;
    FString Anecdotes;
    FString HeroTitle;
    bool bCanSell = false;
    TArray<FString> Bonuses;
};

struct FAlbionAbilityDetailsResult
{
    bool bValid = false;
    int32 Type = 0;
    int32 Level = 0;
    int32 MaxLevel = 0;
    bool bMaxed = false;
    FString BaseRecord;
    FString Title;
    FString Description;
    FString TarotTexPath;
    FString TotalXp;
    FString Page1Target;
    FString Page1TargetValue;
    FString Page1Range;
    FString Page1RangeValue;
    FString LearnLabel;
    FString UnlearnLabel;
    FString AbilityCost;
    FString StatsHeading;
    TArray<TPair<FString, FString>> TargetedStats;
    TArray<TPair<FString, FString>> AreaStats;
    int32 OrbSlides[4] = { 1, 1, 1, 1 };
};

struct FAlbionExpressionDetailsResult
{
    bool bValid = false;
    FString Title;
    FString Description;
    FString IconTexPath;
    TArray<TPair<FString, FString>> Effects;
};

/**
 * Read-only F2MOD container loader, Babel/CSV text resolver, Lua init composer,
 * and dynamic mod menu state host (supporting cheat_menu.f2mod and its full catalog
 * via the Fable 2: Return to Albion Refii mod API).
 */
class FAlbionModHost
{
public:
    static uint32 Fnv1Exact(const FString& Text);

    /**
     * Load base game English book.babel from BnkFs, then inspect read-only
     * <InstallRoot>/assets/Fable2/mods/loadorder.toml + enabled .f2mod containers.
     * Composes refii/mod_init.lua into BnkFs when any enabled mod supplies mod/init.lua.
     */
    bool LoadFromInstall(const FString& InstallRoot, const TSharedRef<FAlbionBnkFileSystem>& BnkFs);

    bool HasCheatMenu() const { return bHasCheatMenu; }
    const FString& GetCheatMenuRootName() const { return CheatMenuRootName; }
    const FString& GetCheatMenuPauseRowName() const { return CheatMenuPauseRowName; }
    const FString& GetCheatMenuOwnerMod() const { return CheatMenuOwnerMod; }
    int32 GetLoadedModCount() const { return LoadedMods.Num(); }
    int32 GetLoadedMenuCount() const { return MenuDefs.Num(); }
    int32 GetLoadedTextCount() const { return BabelByHash.Num() + ModStrings.Num(); }

    /**
     * Resolve a bare Babel tag (A-Za-z0-9_) or any {TAG} tokens inside a string.
     * Thread-safe after LoadFromInstall (called by guest tick thread via RefiiHostSetModTextLookup).
     */
    FString ResolveText(const FString& InText) const;

    /** Resolve text and strip inline <...> icon markup for Slate display. */
    FString ResolveDisplayText(const FString& InText) const;

    /** Resolve a numeric FNV-1 Babel hash directly from base book.babel (stripped for Slate). */
    FString ResolveBabelHash(uint32 Hash) const;

    /** Stock level display name (globals.gdb LevelNameTextTags -> Babel); falls back to the raw level key. */
    FString ResolveLevelDisplayName(const FString& LevelKey) const;

    /** Resolve a numeric FNV-1 Babel hash preserving original inline Fable II markup (<a_img>, <b>, etc.). */
    FString ResolveBabelHashRaw(uint32 Hash) const;
    /** Resolve stock local globals.gdb item stats, augments, base price, rating, icon, preview mesh, and description. */
    bool ResolveItemDetails(uint32 RecordHash, const FString& FallbackNameTag, FAlbionItemDetailsResult& OutDetails) const;
    uint32 FindOwnedWeaponDefinition(const FString& NameTag, TFunctionRef<bool(uint32)> IsOwned) const;
    /** Resolve stock local globals.gdb Real Estate building metadata and two-level Bonuses list (sub_82917F60). */
    bool ResolveRealEstateDetails(uint32 BuildingRecord, uint32 BonusesRecord, uint32 TitleRecord, FAlbionRealEstateGdbDetails& OutDetails) const;
    /** Resolve stock local globals.gdb + book.babel Ability page details (Engine_AbilityRecords.cs + Engine_UiAbilityPage.cs). */
    bool ResolveAbilityDetails(
        const FString& RowName,
        const FString& FallbackLabel,
        const int32* AbilityLevels15,
        const float* Wallet4,
        const float* SpellDamage6,
        FAlbionAbilityDetailsResult& OutDetails) const;
    /** Resolve Hero title record hex handle (c57+92) -> HeroTitleComponent.TextTag -> Babel (Engine_UiLogbookPage.cs). */
    FString ResolveHeroTitle(const FString& TitleHandleHex) const;
    /** Resolve RegionRenownBands renown rank label from globals.gdb -> Babel (Engine_UiLogbookPage.cs). */
    FString ResolveRenownRankLabel(int32 Renown) const;
    /** Resolve Logbook Expression details (title, desc, icon .tex, up to 4 opinion effects) from globals.gdb + Babel. */
    bool ResolveLogbookExpressionDetails(uint32 RecordHash, const FString& FallbackName, const FString& FallbackLabel, FAlbionExpressionDetailsResult& OutDetails) const;
    /** Resolve Logbook Completed Quest title, body markup, and DisplayPriority from globals.gdb + Babel. */
    bool ResolveCompletedQuestDetails(uint32 QuestRecordHash, int32 Money, int32 Renown, const FString& ConclusionTag, FString& OutTitle, FString& OutDescription, int32& OutPriority) const;
    /** QA/diagnostics: log every stock Babel string containing Needle (e.g. a controller tag such as "rightbutton.img"). */
    int32 DumpBabelContaining(const FString& Needle, int32 MaxLines = 80) const;

    /** Process a drained guest mod event (kind 1003 menu_rows, kind 1002 notice/open_menu). */
    void HandleGuestModEvent(int32 Kind, const FString& Payload, double Now);

    /** Retrieve displayable rows for a mod menu (combining template entries and dynamic set_menu_rows). */
    bool BuildMenuRows(const FString& MenuName, int32 Player, FString& OutTitle, TArray<FAlbionModMenuViewRow>& OutRows) const;

    /** Look up menu definition by name. */
    const FAlbionModMenuDef* FindMenuDef(const FString& MenuName) const { return MenuDefs.Find(MenuName); }

    /** Most recent mod notice (e.g. "Added The Daichi"), if active within duration. */
    bool GetRecentNotice(double Now, FAlbionModNotice& OutNotice) const;
    FString GetLastNoticeSummary() const;

    /** Take any pending open_menu request posted by a mod via Refii.open_menu. */
    bool ConsumePendingOpenMenu(FString& OutMenuName);

    /** Build exact guest mod command line for menu_row (Engine_UiModMenuCommand.RowCommandLine). */
    static FString BuildMenuRowCommandLine(
        const FString& Menu,
        const FString& Row,
        int32 Player,
        const FString& Mod,
        const FString& RowCommand = FString());

    /**
     * Parse "Mod:lua:<fn>[:<arg>]" and build exact run_lua chunk calling Refii._menu_row(...)
     * (Engine_UiModMenuCommand.LuaCall). Returns empty string if not a Mod:lua: command.
     */
    static FString BuildModLuaCommandLine(
        const FString& Command,
        const FString& Menu,
        const FString& Row,
        int32 Player,
        const FString& Mod);

    static bool TryParseOpensCommand(const FString& Command, FString& OutMenuName);
    static void ParseBusFields(const FString& Payload, TMap<FString, FString>& OutFields);

private:
    struct FPartAssembly
    {
        int64 Seq = 0;
        TArray<FString> Parts;
        TArray<bool> Received;
    };

    bool LoadBaseBookBabel(const TSharedRef<FAlbionBnkFileSystem>& BnkFs);
    bool LoadGlobalsGdb(const FString& InstallRoot, const TSharedRef<FAlbionBnkFileSystem>& BnkFs);
    bool ParseF2ModPackage(const FString& ModName, const FString& PackagePath, FString& OutInitLua);
    void ParseBabelCsvBytes(const TArray<uint8>& Bytes);
    void ParseTemplatesJsonBytes(const FString& ModName, const TArray<uint8>& Bytes);
    static FString ComposeModInitLua(const TArray<TPair<FString, FString>>& ModInits);
    static TArray<FAlbionModStatedRow> ParseStatedRowsText(const FString& Text);
    static FString UnescapeBusValue(const FString& Raw);
    static FString EscapeLuaSingleQuoted(const FString& Text);
    static FString SanitizeCommandWord(const FString& Word);
    bool LookupSingleKey(const FString& Key, FString& OutValue) const;

    TMap<uint32, FString> BabelByHash;
    TMap<FString, FString> ModStrings;
    TMap<FString, FAlbionModMenuDef> MenuDefs;
    TArray<FString> LoadedMods;

    // Read-only local globals.gdb tables for stock item stats/description/base-price resolution
    struct FGdbFieldVal
    {
        uint8 Type = 0; // 0=bool, 1=int, 3=float, 4=string/tag hash, 5=enum, 6/7=ref
        uint32 Raw = 0;
    };
    TMap<uint32, TMap<uint32, FGdbFieldVal>> GdbRecords;
    TMap<uint32, uint32> GdbAliases;
    TMap<uint32, FString> GdbNames;
    TMap<FString, uint32> GdbNameTagToRecord;
    TMultiMap<FString, uint32> GdbWeaponNameTagToRecords;
    bool bGlobalsGdbLoaded = false;

    bool bHasCheatMenu = false;
    FString CheatMenuRootName = TEXT("cheat_menu.root");
    FString CheatMenuPauseRowName = TEXT("cheat_menu.menu");
    FString CheatMenuOwnerMod = TEXT("cheat_menu");

    mutable FCriticalSection RuntimeLock;
    TMap<FString, TArray<FAlbionModStatedRow>> DynamicMenuRows; // key: "p|menu"
    TMap<FString, FPartAssembly> PendingRowAssemblies;
    FAlbionModNotice LatestNotice;
    bool bHasNotice = false;
    FString PendingOpenMenu;
};
