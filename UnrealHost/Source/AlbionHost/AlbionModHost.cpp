#include "AlbionModHost.h"
#include "AlbionInputBindings.h"
#include "AlbionBnkFileSystem.h"
#include "AlbionHostBridge.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/Base64.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace
{
    uint32 ReadBE32(const uint8* P)
    {
        return (static_cast<uint32>(P[0]) << 24) |
               (static_cast<uint32>(P[1]) << 16) |
               (static_cast<uint32>(P[2]) << 8) |
               static_cast<uint32>(P[3]);
    }

    uint16 ReadBE16(const uint8* P)
    {
        return static_cast<uint16>((static_cast<uint32>(P[0]) << 8) | static_cast<uint32>(P[1]));
    }

    uint16 ReadLE16(const uint8* P)
    {
        return static_cast<uint16>(P[0]) | (static_cast<uint16>(P[1]) << 8);
    }

    uint32 ReadLE32(const uint8* P)
    {
        return static_cast<uint32>(P[0]) |
               (static_cast<uint32>(P[1]) << 8) |
               (static_cast<uint32>(P[2]) << 16) |
               (static_cast<uint32>(P[3]) << 24);
    }

    uint64 ReadLE64(const uint8* P)
    {
        return static_cast<uint64>(ReadLE32(P)) | (static_cast<uint64>(ReadLE32(P + 4)) << 32);
    }

    bool IsBareKeyChar(TCHAR C)
    {
        return (C >= TEXT('A') && C <= TEXT('Z')) ||
               (C >= TEXT('a') && C <= TEXT('z')) ||
               (C >= TEXT('0') && C <= TEXT('9')) ||
               C == TEXT('_');
    }

    bool IsBareKey(const FString& S)
    {
        if (S.IsEmpty()) return false;
        for (int32 i = 0; i < S.Len(); ++i)
        {
            if (!IsBareKeyChar(S[i])) return false;
        }
        return true;
    }

    bool IsLuaFuncPath(const FString& Name)
    {
        if (Name.IsEmpty()) return false;
        bool bStart = true;
        for (int32 i = 0; i < Name.Len(); ++i)
        {
            const TCHAR C = Name[i];
            if (C == TEXT('.'))
            {
                if (bStart) return false;
                bStart = true;
                continue;
            }
            const bool bLetter = (C >= TEXT('a') && C <= TEXT('z')) || (C >= TEXT('A') && C <= TEXT('Z')) || C == TEXT('_');
            const bool bDigit = (C >= TEXT('0') && C <= TEXT('9'));
            if (!bLetter && !(bDigit && !bStart)) return false;
            bStart = false;
        }
        return !bStart;
    }

    TArray<FString> ParseLoadOrderEnabled(const FString& TomlText)
    {
        TArray<FString> Result;
        TArray<FString> Lines;
        TomlText.ParseIntoArrayLines(Lines);
        for (const FString& RawLine : Lines)
        {
            FString Line = RawLine.TrimStartAndEnd();
            if (Line.StartsWith(TEXT("#"))) continue;
            if (!Line.StartsWith(TEXT("enabled"))) continue;
            const int32 EqIdx = Line.Find(TEXT("="));
            if (EqIdx == INDEX_NONE) continue;
            const FString Key = Line.Left(EqIdx).TrimStartAndEnd();
            if (Key != TEXT("enabled")) continue;

            const FString Val = Line.Mid(EqIdx + 1);
            int32 Pos = 0;
            while (Pos < Val.Len())
            {
                const int32 Q1 = Val.Find(TEXT("\""), ESearchCase::CaseSensitive, ESearchDir::FromStart, Pos);
                if (Q1 == INDEX_NONE) break;
                const int32 Q2 = Val.Find(TEXT("\""), ESearchCase::CaseSensitive, ESearchDir::FromStart, Q1 + 1);
                if (Q2 == INDEX_NONE) break;
                const FString Name = Val.Mid(Q1 + 1, Q2 - Q1 - 1).TrimStartAndEnd();
                if (!Name.IsEmpty())
                {
                    Result.AddUnique(Name);
                }
                Pos = Q2 + 1;
            }
            break;
        }
        return Result;
    }
}

uint32 FAlbionModHost::Fnv1Exact(const FString& Text)
{
    FTCHARToUTF8 Utf8(*Text);
    uint32 Hash = 2166136261u;
    const uint8* Bytes = reinterpret_cast<const uint8*>(Utf8.Get());
    const int32 Len = Utf8.Length();
    for (int32 i = 0; i < Len; ++i)
    {
        Hash = (Hash * 16777619u) ^ static_cast<uint32>(Bytes[i]);
    }
    return Hash;
}

bool FAlbionModHost::LoadBaseBookBabel(const TSharedRef<FAlbionBnkFileSystem>& BnkFs)
{
    TArray<uint8> Bytes;
    const TCHAR* Candidates[] = {
        TEXT("language/en-uk/text/book.babel"),
        TEXT("data/language/en-uk/text/book.babel"),
        TEXT("language/en-us/text/book.babel"),
        TEXT("data/language/en-us/text/book.babel"),
    };
    FString LoadedPath;
    for (const TCHAR* Cand : Candidates)
    {
        if (BnkFs->ReadFile(Cand, Bytes) && Bytes.Num() > 16)
        {
            LoadedPath = Cand;
            break;
        }
    }
    if (Bytes.Num() <= 16)
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[Mods] Could not read base book.babel from BNK VFS"));
        return false;
    }

    const uint8* Data = Bytes.GetData();
    const int32 Size = Bytes.Num();
    const uint32 EntryCount = ReadBE32(Data + 4);
    const int64 TableEnd = 8LL + static_cast<int64>(EntryCount) * 12LL;
    if (TableEnd + 4LL > Size || EntryCount > 500000u)
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[Mods] Malformed book.babel header (%u entries, %d bytes)"), EntryCount, Size);
        return false;
    }

    int64 Pos = TableEnd;
    const uint32 BlockCount = ReadBE32(Data + Pos);
    Pos += 4;
    if (BlockCount > 100000u)
    {
        return false;
    }

    TMap<uint32, TArray<uint8>> Blocks;
    Blocks.Reserve(static_cast<int32>(BlockCount));
    for (uint32 b = 0; b < BlockCount; ++b)
    {
        if (Pos + 12LL > Size) break;
        const uint32 BlockId = ReadBE32(Data + Pos);
        const uint32 CompSize = ReadBE32(Data + Pos + 4);
        const uint32 UncompSize = ReadBE32(Data + Pos + 8);
        Pos += 12;
        if (Pos + static_cast<int64>(CompSize) > Size) break;

        TArray<uint8> Inflated;
        if (FAlbionBnkArchive::InflateAuto(Data + Pos, static_cast<int32>(CompSize), Inflated, static_cast<int32>(UncompSize)))
        {
            Blocks.Add(BlockId, MoveTemp(Inflated));
        }
        Pos += CompSize;
    }

    BabelByHash.Reserve(static_cast<int32>(EntryCount));
    for (uint32 i = 0; i < EntryCount; ++i)
    {
        const uint8* E = Data + 8 + static_cast<int64>(i) * 12;
        const uint32 Hash = ReadBE32(E);
        const uint32 BlockId = ReadBE32(E + 4);
        const uint32 Offset = ReadBE32(E + 8);

        const TArray<uint8>* Block = Blocks.Find(BlockId);
        if (!Block || static_cast<int64>(Offset) + 4 > Block->Num()) continue;

        const uint8* Raw = Block->GetData();
        const uint32 CharCount = ReadBE32(Raw + Offset);
        if (CharCount == 0 || CharCount > 16384u) continue;
        const int64 ByteEnd = static_cast<int64>(Offset) + 4LL + static_cast<int64>(CharCount) * 2LL;
        if (ByteEnd > Block->Num()) continue;

        const uint32 StrLen = (CharCount > 0) ? (CharCount - 1u) : 0u;
        FString Value;
        Value.Reserve(static_cast<int32>(StrLen));
        for (uint32 c = 0; c < StrLen; ++c)
        {
            const uint16 CodeUnit = ReadBE16(Raw + Offset + 4 + c * 2);
            if (CodeUnit == 0) break;
            Value.AppendChar(static_cast<TCHAR>(CodeUnit));
        }
        BabelByHash.Add(Hash, MoveTemp(Value));
    }

    UE_LOG(LogAlbionHost, Display, TEXT("[Mods] Loaded %d base Babel strings from '%s' (%d blocks)"),
        BabelByHash.Num(), *LoadedPath, Blocks.Num());
    return BabelByHash.Num() > 0;
}

void FAlbionModHost::ParseBabelCsvBytes(const TArray<uint8>& Bytes)
{
    if (Bytes.Num() == 0) return;
    FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), Bytes.Num());
    const FString Text(Conv.Length(), Conv.Get());

    int32 Pos = 0;
    const int32 Len = Text.Len();
    // Skip UTF-8 BOM if decoded
    if (Len > 0 && Text[0] == 0xFEFF) ++Pos;

    auto ReadField = [&](bool& bOutRowEnd) -> FString
    {
        bOutRowEnd = false;
        FString Field;
        if (Pos >= Len)
        {
            bOutRowEnd = true;
            return Field;
        }
        if (Text[Pos] == TEXT('"'))
        {
            ++Pos;
            while (Pos < Len)
            {
                if (Text[Pos] == TEXT('"'))
                {
                    if (Pos + 1 < Len && Text[Pos + 1] == TEXT('"'))
                    {
                        Field.AppendChar(TEXT('"'));
                        Pos += 2;
                    }
                    else
                    {
                        ++Pos;
                        break;
                    }
                }
                else
                {
                    Field.AppendChar(Text[Pos++]);
                }
            }
            while (Pos < Len && Text[Pos] != TEXT(',') && Text[Pos] != TEXT('\n') && Text[Pos] != TEXT('\r'))
            {
                ++Pos;
            }
        }
        else
        {
            while (Pos < Len && Text[Pos] != TEXT(',') && Text[Pos] != TEXT('\n') && Text[Pos] != TEXT('\r'))
            {
                Field.AppendChar(Text[Pos++]);
            }
        }

        if (Pos < Len && Text[Pos] == TEXT(','))
        {
            ++Pos;
        }
        else
        {
            bOutRowEnd = true;
            if (Pos < Len && Text[Pos] == TEXT('\r')) ++Pos;
            if (Pos < Len && Text[Pos] == TEXT('\n')) ++Pos;
        }
        return Field;
    };

    int32 Added = 0;
    while (Pos < Len)
    {
        if (Text[Pos] == TEXT('\r') || Text[Pos] == TEXT('\n'))
        {
            ++Pos;
            continue;
        }
        bool bEnd1 = false;
        const FString Key = ReadField(bEnd1).TrimStartAndEnd();
        FString Val;
        if (!bEnd1)
        {
            bool bEnd2 = false;
            Val = ReadField(bEnd2);
            while (!bEnd2 && Pos < Len)
            {
                ReadField(bEnd2);
            }
        }
        if (!Key.IsEmpty() && !Key.Equals(TEXT("tag"), ESearchCase::IgnoreCase))
        {
            ModStrings.Add(Key, Val);
            ++Added;
        }
    }
    UE_LOG(LogAlbionHost, Display, TEXT("[Mods] Parsed %d localized CSV rows from mod book.babel.csv"), Added);
}

void FAlbionModHost::ParseTemplatesJsonBytes(const FString& ModName, const TArray<uint8>& Bytes)
{
    if (Bytes.Num() == 0) return;
    FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), Bytes.Num());
    const FString JsonText(Conv.Length(), Conv.Get());

    TSharedPtr<FJsonObject> RootObj;
    TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonText);
    if (!FJsonSerializer::Deserialize(Reader, RootObj) || !RootObj.IsValid())
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[Mods] Failed to parse ui/templates.json in mod '%s'"), *ModName);
        return;
    }

    const TSharedPtr<FJsonObject>* MenusObj = nullptr;
    if (!RootObj->TryGetObjectField(TEXT("menus"), MenusObj) || !MenusObj || !MenusObj->IsValid())
    {
        return;
    }

    int32 MenuCount = 0;
    for (const auto& Pair : (*MenusObj)->Values)
    {
        const FString& MenuName = Pair.Key;
        const TSharedPtr<FJsonObject>* MenuVal = nullptr;
        if (!Pair.Value.IsValid() || !Pair.Value->TryGetObject(MenuVal) || !MenuVal || !MenuVal->IsValid())
        {
            continue;
        }

        FAlbionModMenuDef Def;
        Def.Name = MenuName;
        Def.OwnerMod = ModName;
        (*MenuVal)->TryGetStringField(TEXT("title"), Def.TitleTag);
        (*MenuVal)->TryGetStringField(TEXT("source"), Def.Source);

        const TArray<TSharedPtr<FJsonValue>>* EntriesArr = nullptr;
        if ((*MenuVal)->TryGetArrayField(TEXT("entries"), EntriesArr) && EntriesArr)
        {
            for (const TSharedPtr<FJsonValue>& EntryVal : *EntriesArr)
            {
                const TSharedPtr<FJsonObject>* EntryObj = nullptr;
                if (!EntryVal.IsValid() || !EntryVal->TryGetObject(EntryObj) || !EntryObj || !EntryObj->IsValid())
                {
                    continue;
                }
                FAlbionModMenuEntryDef E;
                (*EntryObj)->TryGetStringField(TEXT("name"), E.Name);
                (*EntryObj)->TryGetStringField(TEXT("tag"), E.Tag);
                (*EntryObj)->TryGetStringField(TEXT("opens"), E.Opens);
                (*EntryObj)->TryGetStringField(TEXT("command"), E.Command);
                if (!E.Name.IsEmpty() || !E.Tag.IsEmpty())
                {
                    Def.Entries.Add(MoveTemp(E));
                }
            }
        }

        // Detect pause-root entry (e.g. cheat_menu.menu -> opens cheat_menu.root)
        if (MenuName.Equals(TEXT("pause-root"), ESearchCase::IgnoreCase))
        {
            for (const FAlbionModMenuEntryDef& E : Def.Entries)
            {
                if (!E.Opens.IsEmpty())
                {
                    bHasCheatMenu = true;
                    CheatMenuRootName = E.Opens;
                    CheatMenuPauseRowName = E.Name;
                    CheatMenuOwnerMod = ModName;
                }
            }
        }

        MenuDefs.Add(MenuName, MoveTemp(Def));
        ++MenuCount;
    }

    if (MenuDefs.Contains(TEXT("cheat_menu.root")))
    {
        bHasCheatMenu = true;
    }

    UE_LOG(LogAlbionHost, Display, TEXT("[Mods] Parsed %d UI menu templates from '%s' (cheatMenu=%d root='%s')"),
        MenuCount, *ModName, bHasCheatMenu ? 1 : 0, *CheatMenuRootName);
}

bool FAlbionModHost::ParseF2ModPackage(const FString& ModName, const FString& PackagePath, FString& OutInitLua)
{
    OutInitLua.Reset();
    TArray<uint8> Pack;
    if (!FFileHelper::LoadFileToArray(Pack, *PackagePath))
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[Mods] Could not read f2mod package: %s"), *PackagePath);
        return false;
    }
    if (Pack.Num() < 36 || FMemory::Memcmp(Pack.GetData(), "F2MD", 4) != 0)
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[Mods] Invalid F2MD header in: %s"), *PackagePath);
        return false;
    }

    const uint8* P = Pack.GetData();
    const uint32 Version = ReadLE32(P + 4);
    const uint64 IndexOffset = ReadLE64(P + 24);
    if (Version != 1u || IndexOffset + 4ULL > static_cast<uint64>(Pack.Num()))
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[Mods] Unsupported F2MD version=%u or bad index offset in %s"), Version, *PackagePath);
        return false;
    }

    const uint32 EntryCount = ReadLE32(P + IndexOffset);
    uint64 Pos = IndexOffset + 4ULL;
    TArray<uint8> EnUkCsv;
    TArray<uint8> EnUsCsv;
    bool bHasAnySupportedAsset = false;

    for (uint32 i = 0; i < EntryCount; ++i)
    {
        if (Pos + 2ULL > static_cast<uint64>(Pack.Num())) break;
        const uint16 PathLen = ReadLE16(P + Pos);
        Pos += 2ULL;
        if (Pos + PathLen + 28ULL > static_cast<uint64>(Pack.Num())) break;

        FUTF8ToTCHAR PathConv(reinterpret_cast<const ANSICHAR*>(P + Pos), PathLen);
        FString EntryPath(PathConv.Length(), PathConv.Get());
        Pos += PathLen;

        const uint64 DataOffset = ReadLE64(P + Pos);
        const uint64 DataSize = ReadLE64(P + Pos + 8);
        Pos += 28ULL;

        if (DataOffset + DataSize > static_cast<uint64>(Pack.Num())) continue;

        EntryPath.ReplaceInline(TEXT("\\"), TEXT("/"));
        while (EntryPath.StartsWith(TEXT("/"))) EntryPath.RightChopInline(1);
        if (EntryPath.StartsWith(TEXT("files/"), ESearchCase::IgnoreCase))
        {
            EntryPath.RightChopInline(6);
        }

        auto SliceBytes = [&]() -> TArray<uint8>
        {
            TArray<uint8> Slice;
            Slice.SetNumUninitialized(static_cast<int32>(DataSize));
            if (DataSize > 0)
            {
                FMemory::Memcpy(Slice.GetData(), P + DataOffset, static_cast<size_t>(DataSize));
            }
            return Slice;
        };

        if (EntryPath.Equals(TEXT("mod/init.lua"), ESearchCase::IgnoreCase))
        {
            const TArray<uint8> LuaBytes = SliceBytes();
            FUTF8ToTCHAR LuaConv(reinterpret_cast<const ANSICHAR*>(LuaBytes.GetData()), LuaBytes.Num());
            OutInitLua = FString(LuaConv.Length(), LuaConv.Get());
            bHasAnySupportedAsset = true;
        }
        else if (EntryPath.Equals(TEXT("ui/templates.json"), ESearchCase::IgnoreCase))
        {
            ParseTemplatesJsonBytes(ModName, SliceBytes());
            bHasAnySupportedAsset = true;
        }
        else if (EntryPath.Equals(TEXT("language/en-uk/text/book.babel.csv"), ESearchCase::IgnoreCase))
        {
            EnUkCsv = SliceBytes();
        }
        else if (EntryPath.Equals(TEXT("language/en-us/text/book.babel.csv"), ESearchCase::IgnoreCase))
        {
            EnUsCsv = SliceBytes();
        }
    }

    if (EnUkCsv.Num() > 0)
    {
        ParseBabelCsvBytes(EnUkCsv);
        bHasAnySupportedAsset = true;
    }
    if (EnUsCsv.Num() > 0)
    {
        ParseBabelCsvBytes(EnUsCsv);
        bHasAnySupportedAsset = true;
    }

    UE_LOG(LogAlbionHost, Display, TEXT("[Mods] Mounted f2mod '%s' (%u entries, initLua=%d chars) from %s"),
        *ModName, EntryCount, OutInitLua.Len(), *PackagePath);
    return bHasAnySupportedAsset;
}

FString FAlbionModHost::ComposeModInitLua(const TArray<TPair<FString, FString>>& ModInits)
{
    FString Out;
    Out.Reserve(200 * 1024);

    // 1. SavePreamble (Engine_ModLua.cs)
    Out += TEXT("RefiiModSave = RefiiModSave or {}\n");
    Out += TEXT("if GetSaveTable and LoadScriptSave and not RefiiModSaveWrapped then\n");
    Out += TEXT("\tRefiiModSaveWrapped = true\n");
    Out += TEXT("\tlocal get_save, load_save = GetSaveTable, LoadScriptSave\n");
    Out += TEXT("\tGetSaveTable = function() local t = get_save() t.RefiiMods = RefiiModSave return t end\n");
    Out += TEXT("\tLoadScriptSave = function(t)\n");
    Out += TEXT("\t\tif t and type(t.RefiiMods) == 'table' then RefiiModSave = t.RefiiMods end\n");
    Out += TEXT("\t\treturn load_save(t)\n");
    Out += TEXT("\tend\n");
    Out += TEXT("end\n");

    // 2. RuntimePreamble matching Engine_ModLua.cs & refii_mod_events.h (API v2, 20-bit float-exact masks)
    Out += TEXT("Refii = Refii or {}\n");
    Out += TEXT("Refii.api_version = 2\n");
    Out += TEXT("Refii._handlers = Refii._handlers or {}\n");
    Out += TEXT("Refii._masks = Refii._masks or {}\n");
    Out += TEXT("Refii._dirty = false\n");
    Out += TEXT("Refii._hero = Refii._hero or {}\n");
    Out += TEXT("Refii.CUTSCENE_FULL = 1 Refii.CUTSCENE_INTERACTIVE = 2 Refii.CUTSCENE_LOOK_AT = 4\n");
    Out += TEXT("Refii._kinds = {");
    Out += TEXT("tick=0,hero_ready=1,hero_gone=2,lua_ready=3,save_loaded=4,game_action=5,ability_request=6,");
    Out += TEXT("melee_swing=7,roll_can_start=8,roll_started=9,block=10,anim_event=11,hit=12,hit_landed=13,");
    Out += TEXT("hit_response=14,spell_charge=15,spell_charge_level=16,spell_launch=17,spell_launched=18,");
    Out += TEXT("spell_created=19,experience=20,entity_died=21,hero_downed=22,damage=23,level_loaded=24,");
    Out += TEXT("level_unloading=25,game_saving=26,item_added=27,item_used=28,held_item=29,weapon_equipped=30,");
    Out += TEXT("ability_level=31,gold=32,relation=33,input_action=34,quest_started=35,quest_ended=36,");
    Out += TEXT("quest_objective=37,dialogue=38,entity_spawned=39,entity_removed=40,expression_started=41,");
    Out += TEXT("renown=42,morality=43,purity=44,marriage=45,dog_trick=46,ranged_shot=47,status_effect=48,");
    Out += TEXT("target_changed=49,opinion_deed=50,opinion_modified=51,time_of_day=52,weather_theme=53,");
    Out += TEXT("sleep_menu=54,travel=55,fast_travel=56,menu_opened=57,menu_closed=58,menu_screen=59,");
    Out += TEXT("mod_menu_row=87,mod_message_box=88,mod_notice=89,mod_menu_box=90,mod_ability=91,");
    Out += TEXT("spell_pick=92,partner_message=93,look_at_button=94,paused=98,start_game=99,cutscene=100,");
    Out += TEXT("health_changed=101,save_written=103,item_removed=106");
    Out += TEXT("}\n");
    Out += TEXT("Refii._writable = {}\n");

    Out += TEXT("function Refii.on(name, fn)\n");
    Out += TEXT("\tlocal kind = Refii._kinds[name]\n");
    Out += TEXT("\tif kind == nil then error('Refii.on: no event \"' .. tostring(name) .. '\"') end\n");
    Out += TEXT("\tif type(fn) ~= 'function' then error('Refii.on: a function is needed for \"' .. name .. '\"') end\n");
    Out += TEXT("\tlocal list = Refii._handlers[kind]\n");
    Out += TEXT("\tif list == nil then list = {} Refii._handlers[kind] = list end\n");
    Out += TEXT("\tlist[#list + 1] = fn\n");
    Out += TEXT("\tlocal group = math.floor(kind / 20) + 1\n");
    Out += TEXT("\tlocal bit = 2 ^ (kind % 20)\n");
    Out += TEXT("\tlocal mask = Refii._masks[group] or 0\n");
    Out += TEXT("\tif math.floor(mask / bit) % 2 == 0 then Refii._masks[group] = mask + bit end\n");
    Out += TEXT("\tRefii._dirty = true\n");
    Out += TEXT("end\n");

    Out += TEXT("function Refii.off(name, fn)\n");
    Out += TEXT("\tlocal list = Refii._handlers[Refii._kinds[name] or name]\n");
    Out += TEXT("\tif list == nil then return false end\n");
    Out += TEXT("\tfor i = #list, 1, -1 do\n");
    Out += TEXT("\t\tif list[i] == fn then table.remove(list, i) return true end\n");
    Out += TEXT("\tend\n");
    Out += TEXT("\treturn false\n");
    Out += TEXT("end\n");

    Out += TEXT("function Refii._report(where, err)\n");
    Out += TEXT("\tlocal text = tostring(where) .. ': ' .. tostring(err)\n");
    Out += TEXT("\tRefiiModErrors = (RefiiModErrors or '') .. text .. '\\n'\n");
    Out += TEXT("\tif #RefiiModErrors > 4096 then RefiiModErrors = string.sub(RefiiModErrors, -4096) end\n");
    Out += TEXT("\tif Refii._error then Refii._error(text) end\n");
    Out += TEXT("end\n");

    Out += TEXT("function Refii._fire(kind, e)\n");
    Out += TEXT("\tlocal list = Refii._handlers[kind]\n");
    Out += TEXT("\tif list == nil then return true end\n");
    Out += TEXT("\tlocal keep = true\n");
    Out += TEXT("\tfor i = 1, #list do\n");
    Out += TEXT("\t\tlocal ok, cancel = pcall(list[i], e)\n");
    Out += TEXT("\t\tif not ok then Refii._report('event ' .. tostring(kind), cancel)\n");
    Out += TEXT("\t\telseif cancel == true or e.cancel == true then keep = false end\n");
    Out += TEXT("\tend\n");
    Out += TEXT("\treturn keep\n");
    Out += TEXT("end\n");

    Out += TEXT("function Refii.setting(key, default)\n");
    Out += TEXT("\tlocal v = RefiiSettings and RefiiSettings[key]\n");
    Out += TEXT("\tif v == nil then return default end\n");
    Out += TEXT("\treturn v\n");
    Out += TEXT("end\n");

    Out += TEXT("function Refii.hero(player)\n");
    Out += TEXT("\tlocal h = Refii._hero[player or 1]\n");
    Out += TEXT("\tif h == nil or h == 0 then return nil end\n");
    Out += TEXT("\treturn h\n");
    Out += TEXT("end\n");

    Out += TEXT("function Refii._menu_row(path, arg, e)\n");
    Out += TEXT("\tlocal f = _G\n");
    Out += TEXT("\tlocal at = 1\n");
    Out += TEXT("\twhile f ~= nil do\n");
    Out += TEXT("\t\tlocal dot = string.find(path, '.', at, true)\n");
    Out += TEXT("\t\tlocal part = string.sub(path, at, (dot or 0) - 1)\n");
    Out += TEXT("\t\tif type(f) ~= 'table' then f = nil break end\n");
    Out += TEXT("\t\tf = f[part]\n");
    Out += TEXT("\t\tif dot == nil then break end\n");
    Out += TEXT("\t\tat = dot + 1\n");
    Out += TEXT("\tend\n");
    Out += TEXT("\tlocal where = 'menu row ' .. tostring(e.menu) .. '/' .. tostring(e.row)\n");
    Out += TEXT("\tif type(f) ~= 'function' then Refii._report(where, 'no Lua function ' .. tostring(path)) return end\n");
    Out += TEXT("\tlocal ok, err = pcall(f, arg, e)\n");
    Out += TEXT("\tif not ok then Refii._report(where, err) end\n");
    Out += TEXT("end\n");

    Out += TEXT("function Refii.set_menu_rows(menu, rows, p)\n");
    Out += TEXT("\tif Refii._menu_rows == nil or type(rows) ~= 'table' then return false end\n");
    Out += TEXT("\tlocal function esc(v)\n");
    Out += TEXT("\t\tv = string.gsub(tostring(v or ''), '\\\\', '\\\\\\\\')\n");
    Out += TEXT("\t\tv = string.gsub(v, '|', '\\\\|')\n");
    Out += TEXT("\t\treturn (string.gsub(v, ';', '\\\\;'))\n");
    Out += TEXT("\tend\n");
    Out += TEXT("\tlocal text = ''\n");
    Out += TEXT("\tfor i = 1, #rows do\n");
    Out += TEXT("\t\tlocal r = rows[i]\n");
    Out += TEXT("\t\tlocal row\n");
    Out += TEXT("\t\tif type(r) == 'table' then\n");
    Out += TEXT("\t\t\trow = esc(r.name or r.label or i) .. '|' .. esc(r.label or '') .. '|' .. esc(r.command or '') .. '|' .. (r.ghosted and '1' or '0')\n");
    Out += TEXT("\t\telse\n");
    Out += TEXT("\t\t\trow = esc(r) .. '|' .. esc(r) .. '||0'\n");
    Out += TEXT("\t\tend\n");
    Out += TEXT("\t\tif i > 1 then text = text .. ';' end\n");
    Out += TEXT("\t\ttext = text .. row\n");
    Out += TEXT("\tend\n");
    Out += TEXT("\treturn Refii._menu_rows(menu or '', text, p or 0)\n");
    Out += TEXT("end\n");

    Out += TEXT("function Refii.text(text, a, b, c, d, e, f, g, h)\n");
    Out += TEXT("\tlocal s = tostring(text or '')\n");
    Out += TEXT("\tif Refii._text ~= nil then s = Refii._text(s) or s end\n");
    Out += TEXT("\tlocal args = { a, b, c, d, e, f, g, h }\n");
    Out += TEXT("\treturn (string.gsub(s, '%%(%d+)', function(i)\n");
    Out += TEXT("\t\tlocal v = args[tonumber(i)]\n");
    Out += TEXT("\t\tif v == nil then return '%' .. i end\n");
    Out += TEXT("\t\treturn tostring(v)\n");
    Out += TEXT("\tend))\n");
    Out += TEXT("end\n");

    // Pluto permanent table registration so Refii is never serialized by value in saves
    Out += TEXT("function Refii._permanent(value, name)\n");
    Out += TEXT("\tlocal save = PlutoPermanentsSaveTable\n");
    Out += TEXT("\tif save == nil or FNVHash == nil or save[value] ~= nil then return end\n");
    Out += TEXT("\tlocal hash = FNVHash(name)\n");
    Out += TEXT("\tsave[value] = hash\n");
    Out += TEXT("\tif PlutoPermanentsLoadTable ~= nil and IsLoadedFromSaveGame ~= nil and IsLoadedFromSaveGame() then\n");
    Out += TEXT("\t\trawset(PlutoPermanentsLoadTable, hash, value)\n");
    Out += TEXT("\tend\n");
    Out += TEXT("end\n");
    Out += TEXT("Refii._permanent(Refii, 'RefiiApi')\n");
    Out += TEXT("RefiiSettings = RefiiSettings or {}\n");

    // 3. Wrap each mod's mod/init.lua cleanly inside protected call
    for (const TPair<FString, FString>& ModPair : ModInits)
    {
        FString EscMod = ModPair.Key;
        EscMod.ReplaceInline(TEXT("\\"), TEXT("\\\\"));
        EscMod.ReplaceInline(TEXT("\""), TEXT("\\\""));
        Out += TEXT("do\n");
        Out += TEXT("local ok, err = pcall(function()\n");
        Out += ModPair.Value;
        Out += TEXT("\nend)\n");
        Out += FString::Printf(TEXT("if not ok then Refii._report(\"%s\", err) end\n"), *EscMod);
        Out += TEXT("end\n");
    }

    return Out;
}

bool FAlbionModHost::LoadFromInstall(const FString& InstallRoot, const TSharedRef<FAlbionBnkFileSystem>& BnkFs)
{
    LoadBaseBookBabel(BnkFs);
    LoadGlobalsGdb(InstallRoot, BnkFs);

    const FString ModsDir = FPaths::Combine(InstallRoot, TEXT("assets"), TEXT("Fable2"), TEXT("mods"));
    if (!IFileManager::Get().DirectoryExists(*ModsDir))
    {
        UE_LOG(LogAlbionHost, Display, TEXT("[Mods] No mods directory at %s"), *ModsDir);
        return false;
    }

    TArray<FString> EnabledMods;
    const FString LoadOrderPath = FPaths::Combine(ModsDir, TEXT("loadorder.toml"));
    FString LoadOrderToml;
    if (FFileHelper::LoadFileToString(LoadOrderToml, *LoadOrderPath))
    {
        EnabledMods = ParseLoadOrderEnabled(LoadOrderToml);
    }

    // Fallback: if loadorder.toml had no enabled list, still look for cheat_menu.f2mod if present
    if (EnabledMods.Num() == 0 && IFileManager::Get().FileExists(*FPaths::Combine(ModsDir, TEXT("cheat_menu.f2mod"))))
    {
        EnabledMods.Add(TEXT("cheat_menu"));
    }

    TArray<TPair<FString, FString>> ModInits;
    // Load in reverse priority order so first entry in loadorder.toml wins conflicts (matching Engine_ModLua.cs)
    for (int32 i = EnabledMods.Num() - 1; i >= 0; --i)
    {
        const FString& ModName = EnabledMods[i];
        const FString PkgPath = FPaths::Combine(ModsDir, ModName + TEXT(".f2mod"));
        if (!IFileManager::Get().FileExists(*PkgPath))
        {
            UE_LOG(LogAlbionHost, Warning, TEXT("[Mods] Enabled mod '%s' missing package at %s"), *ModName, *PkgPath);
            continue;
        }
        FString InitLua;
        if (ParseF2ModPackage(ModName, PkgPath, InitLua))
        {
            LoadedMods.Add(ModName);
            if (!InitLua.IsEmpty())
            {
                ModInits.Emplace(ModName, MoveTemp(InitLua));
            }
        }
    }

    if (ModInits.Num() > 0)
    {
        const FString Composed = ComposeModInitLua(ModInits);
        FTCHARToUTF8 Utf8(*Composed);
        TArray<uint8> Bytes;
        Bytes.SetNumUninitialized(Utf8.Length());
        if (Utf8.Length() > 0)
        {
            FMemory::Memcpy(Bytes.GetData(), Utf8.Get(), Utf8.Length());
        }
        BnkFs->AddMemoryFile(TEXT("refii/mod_init.lua"), MoveTemp(Bytes));
        UE_LOG(LogAlbionHost, Display, TEXT("[Mods] Registered virtual 'refii/mod_init.lua' (%d bytes from %d Lua mod(s); %d menu templates, %d text keys)"),
            Utf8.Length(), ModInits.Num(), MenuDefs.Num(), GetLoadedTextCount());
    }

    return LoadedMods.Num() > 0;
}

bool FAlbionModHost::LookupSingleKey(const FString& Key, FString& OutValue) const
{
    if (Key.IsEmpty()) return false;
    if (const FString* ModVal = ModStrings.Find(Key))
    {
        OutValue = *ModVal;
        return true;
    }
    if (const FString* GameVal = BabelByHash.Find(Fnv1Exact(Key)))
    {
        OutValue = *GameVal;
        return true;
    }
    if (!Key.StartsWith(TEXT("TEXT_")))
    {
        if (const FString* PrefixedVal = BabelByHash.Find(Fnv1Exact(TEXT("TEXT_") + Key)))
        {
            OutValue = *PrefixedVal;
            return true;
        }
    }
    return false;
}

// Stock text correction: one stock tutorial string names the right trigger for the Expression Wheel while every other
// stock wheel string (and the host's actual binding) uses the wheel button, so keep prompts truthful to the real binding.
static void NormalizeExpressionWheelTag(FString& Text)
{
    if (Text.Contains(TEXT("Expression Wheel"), ESearchCase::IgnoreCase) && Text.Contains(TEXT("<righttrigger.img>")))
    {
        Text.ReplaceInline(TEXT("<righttrigger.img>"), TEXT("<rightbutton.img>"));
    }
}

FString FAlbionModHost::ResolveText(const FString& InText) const
{
    if (InText.IsEmpty()) return InText;

    if (IsBareKey(InText))
    {
        FString Found;
        return LookupSingleKey(InText, Found) ? Found : InText;
    }

    int32 OpenIdx = INDEX_NONE;
    if (!InText.FindChar(TEXT('{'), OpenIdx))
    {
        return InText;
    }

    FString Out;
    Out.Reserve(InText.Len() + 32);
    int32 Cursor = 0;
    const int32 Len = InText.Len();
    while (Cursor < Len)
    {
        const int32 L = InText.Find(TEXT("{"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Cursor);
        if (L == INDEX_NONE)
        {
            Out += InText.Mid(Cursor);
            break;
        }
        Out += InText.Mid(Cursor, L - Cursor);
        const int32 R = InText.Find(TEXT("}"), ESearchCase::CaseSensitive, ESearchDir::FromStart, L + 1);
        if (R == INDEX_NONE)
        {
            Out += InText.Mid(L);
            break;
        }
        const FString Key = InText.Mid(L + 1, R - L - 1);
        FString Found;
        if (IsBareKey(Key) && LookupSingleKey(Key, Found))
        {
            Out += Found;
        }
        else
        {
            Out += InText.Mid(L, R - L + 1);
        }
        Cursor = R + 1;
    }
    return Out;
}

FString FAlbionModHost::ResolveDisplayText(const FString& InText) const
{
    FString Out = ResolveText(InText);
    NormalizeExpressionWheelTag(Out);
    Out.ReplaceInline(TEXT("<exclamation.img>"), TEXT(" [!]"));
    // Inline controller/list glyph tags found in stock Fable II English text (<y_img>, <rightbutton.img>, ...).
    // Controller action tags resolve dynamically from FAlbionInputBindings (default PC keyboard/mouse,
    // matching PumpInput 1-to-1; switches to gamepad labels only if gamepad input is active).
    if (Out.Contains(TEXT("<")))
    {
        static const TCHAR* const NonControllerLabels[][2] = {
            { TEXT("<e.img>"), TEXT("[Extendable]") },
            { TEXT("<gold_img>"), TEXT("Gold") },
            { TEXT("<motif.img>"), TEXT(" ") }, { TEXT("<bullet.img>"), TEXT("- ") },
            { TEXT("<star-1.img>"), TEXT("[1*]") }, { TEXT("<star-2.img>"), TEXT("[2*]") },
            { TEXT("<star-3.img>"), TEXT("[3*]") }, { TEXT("<star-4.img>"), TEXT("[4*]") },
            { TEXT("<star-5.img>"), TEXT("[5*]") },
            { TEXT("<br>"), TEXT(" ") },
        };
        for (const TCHAR* const (&Pair)[2] : NonControllerLabels)
        {
            Out.ReplaceInline(Pair[0], Pair[1], ESearchCase::IgnoreCase);
        }

        // Resolve all controller tags (<a_img>, <rightbutton.img>, <back.img>, etc.) via shared FAlbionInputBindings
        int32 SearchFrom = 0;
        while (SearchFrom < Out.Len())
        {
            const int32 Lt = Out.Find(TEXT("<"), ESearchCase::CaseSensitive, ESearchDir::FromStart, SearchFrom);
            if (Lt == INDEX_NONE) break;
            const int32 Gt = Out.Find(TEXT(">"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Lt + 1);
            if (Gt == INDEX_NONE) break;
            const FString Inner = Out.Mid(Lt + 1, Gt - Lt - 1);
            FString BoundLabel;
            if (FAlbionInputBindings::ResolveControllerTag(Inner, BoundLabel))
            {
                Out = Out.Left(Lt) + BoundLabel + Out.Mid(Gt + 1);
                SearchFrom = Lt + BoundLabel.Len();
            }
            else
            {
                SearchFrom = Gt + 1;
            }
        }
    }
    int32 LtIdx = INDEX_NONE;
    while (Out.FindChar(TEXT('<'), LtIdx))
    {
        const int32 GtIdx = Out.Find(TEXT(">"), ESearchCase::CaseSensitive, ESearchDir::FromStart, LtIdx);
        if (GtIdx == INDEX_NONE) break;
        Out.RemoveAt(LtIdx, GtIdx - LtIdx + 1);
    }
    return Out;
}

FString FAlbionModHost::ResolveBabelHash(uint32 Hash) const
{
    if (Hash == 0u) return FString();
    if (const FString* Found = BabelByHash.Find(Hash))
    {
        return ResolveDisplayText(*Found);
    }
    return FString();
}

FString FAlbionModHost::ResolveLevelDisplayName(const FString& LevelKey) const
{
    if (LevelKey.IsEmpty()) return LevelKey;
    FString Norm = LevelKey.ToLower();
    for (TCHAR& Ch : Norm)
    {
        if (Ch == TEXT(' ') || Ch == TEXT('/') || Ch == TEXT('\\') || Ch == TEXT('(') || Ch == TEXT(')')) Ch = TEXT('_');
    }
    const TMap<uint32, FGdbFieldVal>* Rec = GdbRecords.Find(0x56A9C11Au);
    if (!Rec) Rec = GdbRecords.Find(0xD1ACE1FAu);
    if (!Rec) return LevelKey;
    const FGdbFieldVal* Val = Rec->Find(Fnv1Exact(Norm));
    if (!Val) return LevelKey;
    if (const FString* Tag = GdbNames.Find(Val->Raw))
    {
        if (!Tag->IsEmpty())
        {
            const FString Text = ResolveText(*Tag);
            if (!Text.IsEmpty() && !Text.Equals(*Tag)) return Text;
        }
    }
    const FString ByHash = ResolveBabelHash(Val->Raw);
    return ByHash.IsEmpty() ? LevelKey : ByHash;
}

FString FAlbionModHost::ResolveBabelHashRaw(uint32 Hash) const
{
    if (Hash == 0u) return FString();
    if (const FString* Found = BabelByHash.Find(Hash))
    {
        FString Raw = ResolveText(*Found);
        NormalizeExpressionWheelTag(Raw);
        return Raw;
    }
    return FString();
}

FString FAlbionModHost::UnescapeBusValue(const FString& Raw)
{
    FString Out;
    Out.Reserve(Raw.Len());
    for (int32 i = 0; i < Raw.Len(); ++i)
    {
        if (Raw[i] == TEXT('\\') && i + 1 < Raw.Len())
        {
            const TCHAR Next = Raw[i + 1];
            if (Next == TEXT('n')) { Out.AppendChar(TEXT('\n')); ++i; continue; }
            if (Next == TEXT('r')) { Out.AppendChar(TEXT('\r')); ++i; continue; }
            if (Next == TEXT('\'')) { Out.AppendChar(TEXT('\'')); ++i; continue; }
            if (Next == TEXT('\\')) { Out.AppendChar(TEXT('\\')); ++i; continue; }
        }
        Out.AppendChar(Raw[i]);
    }
    return Out;
}

void FAlbionModHost::ParseBusFields(const FString& Payload, TMap<FString, FString>& OutFields)
{
    OutFields.Reset();
    int32 Pos = 0;
    const int32 Len = Payload.Len();
    while (Pos < Len)
    {
        while (Pos < Len && (Payload[Pos] == TEXT(',') || Payload[Pos] == TEXT(' '))) ++Pos;
        if (Pos >= Len) break;

        const int32 Eq = Payload.Find(TEXT("="), ESearchCase::CaseSensitive, ESearchDir::FromStart, Pos);
        if (Eq == INDEX_NONE) break;
        const FString Key = Payload.Mid(Pos, Eq - Pos).TrimStartAndEnd();
        Pos = Eq + 1;

        FString Val;
        if (Pos < Len && Payload[Pos] == TEXT('\''))
        {
            ++Pos;
            const int32 Start = Pos;
            while (Pos < Len && Payload[Pos] != TEXT('\''))
            {
                ++Pos;
            }
            Val = Payload.Mid(Start, Pos - Start);
            if (Pos < Len && Payload[Pos] == TEXT('\'')) ++Pos;
        }
        else
        {
            const int32 Start = Pos;
            while (Pos < Len && Payload[Pos] != TEXT(',')) ++Pos;
            Val = Payload.Mid(Start, Pos - Start).TrimStartAndEnd();
        }
        if (!Key.IsEmpty())
        {
            OutFields.Add(Key, Val);
        }
    }
}

TArray<FAlbionModStatedRow> FAlbionModHost::ParseStatedRowsText(const FString& Text)
{
    TArray<FAlbionModStatedRow> Rows;
    TArray<FString> Fields;
    FString Cur;
    bool bEsc = false;

    auto FlushRow = [&]()
    {
        Fields.Add(Cur);
        Cur.Reset();
        FString Name = Fields.Num() > 0 ? Fields[0].TrimStartAndEnd() : FString();
        const FString Label = Fields.Num() > 1 ? Fields[1] : FString();
        if (Name.IsEmpty()) Name = Label.TrimStartAndEnd();
        if (!Name.IsEmpty())
        {
            FAlbionModStatedRow R;
            R.Name = Name;
            R.Label = Label;
            R.Command = Fields.Num() > 2 ? Fields[2] : FString();
            const FString GhostStr = Fields.Num() > 3 ? Fields[3].TrimStartAndEnd() : FString();
            R.bGhosted = (GhostStr == TEXT("1") || GhostStr.Equals(TEXT("true"), ESearchCase::IgnoreCase));
            Rows.Add(MoveTemp(R));
        }
        Fields.Reset();
    };

    for (int32 i = 0; i < Text.Len(); ++i)
    {
        const TCHAR C = Text[i];
        if (bEsc)
        {
            Cur.AppendChar(C);
            bEsc = false;
        }
        else if (C == TEXT('\\'))
        {
            bEsc = true;
        }
        else if (C == TEXT('|'))
        {
            Fields.Add(Cur);
            Cur.Reset();
        }
        else if (C == TEXT(';'))
        {
            FlushRow();
        }
        else
        {
            Cur.AppendChar(C);
        }
    }
    if (!Cur.IsEmpty() || Fields.Num() > 0)
    {
        FlushRow();
    }
    return Rows;
}

void FAlbionModHost::HandleGuestModEvent(int32 Kind, const FString& Payload, double Now)
{
    if (Kind != 1002 && Kind != 1003) return;

    TMap<FString, FString> Fields;
    ParseBusFields(Payload, Fields);
    const FString Op = Fields.FindRef(TEXT("op"));
    const int32 Player = FMath::Clamp(FCString::Atoi(*Fields.FindRef(TEXT("player"))), 0, 2);

    if (Kind == 1003 && Op == TEXT("menu_rows"))
    {
        const FString Menu = Fields.FindRef(TEXT("menu")).TrimStartAndEnd();
        if (Menu.IsEmpty()) return;
        const int64 Seq = FCString::Atoi64(*Fields.FindRef(TEXT("seq")));
        const int32 Part = FMath::Clamp(FCString::Atoi(*Fields.FindRef(TEXT("part"))), 0, 32);
        const int32 Parts = FMath::Clamp(FCString::Atoi(*Fields.FindRef(TEXT("parts"))), 1, 32);
        const FString RawRows = Fields.FindRef(TEXT("rows"));
        const FString MapKey = FString::Printf(TEXT("%d|%s"), Player, *Menu);

        FString WholeText;
        bool bComplete = false;
        {
            FScopeLock Lock(&RuntimeLock);
            if (Parts <= 1)
            {
                PendingRowAssemblies.Remove(MapKey);
                WholeText = RawRows;
                bComplete = true;
            }
            else if (Part >= 0 && Part < Parts)
            {
                FPartAssembly& Asm = PendingRowAssemblies.FindOrAdd(MapKey);
                if (Asm.Seq != Seq || Asm.Parts.Num() != Parts)
                {
                    Asm.Seq = Seq;
                    Asm.Parts.SetNum(Parts);
                    Asm.Received.Init(false, Parts);
                }
                Asm.Parts[Part] = RawRows;
                Asm.Received[Part] = true;
                bComplete = true;
                for (int32 i = 0; i < Parts; ++i)
                {
                    if (!Asm.Received[i]) { bComplete = false; break; }
                }
                if (bComplete)
                {
                    for (int32 i = 0; i < Parts; ++i) WholeText += Asm.Parts[i];
                    PendingRowAssemblies.Remove(MapKey);
                }
            }

            if (bComplete)
            {
                TArray<FAlbionModStatedRow> Parsed = ParseStatedRowsText(WholeText);
                const int32 Count = Parsed.Num();
                if (Count == 0)
                {
                    DynamicMenuRows.Remove(MapKey);
                }
                else
                {
                    DynamicMenuRows.Add(MapKey, MoveTemp(Parsed));
                }
                UE_LOG(LogAlbionHost, Display, TEXT("[Mods][MenuRows] '%s' (p=%d) updated: %d row(s)%s"),
                    *Menu, Player, Count, Parts > 1 ? *FString::Printf(TEXT(" (%d parts)"), Parts) : TEXT(""));
            }
        }
    }
    else if (Kind == 1002 && Op == TEXT("notice"))
    {
        FAlbionModNotice N;
        N.Id = static_cast<uint32>(FCString::Atoi64(*Fields.FindRef(TEXT("id"))));
        N.Player = Player > 0 ? Player : 1;
        N.Title = ResolveDisplayText(UnescapeBusValue(Fields.FindRef(TEXT("title"))));
        N.Text = ResolveDisplayText(UnescapeBusValue(Fields.FindRef(TEXT("text"))));
        const float Sec = FCString::Atof(*Fields.FindRef(TEXT("seconds")));
        N.Seconds = (FMath::IsFinite(Sec) && Sec > 0.5f) ? FMath::Min(Sec, 30.0f) : 5.0f;
        N.ReceivedAt = Now;

        {
            FScopeLock Lock(&RuntimeLock);
            LatestNotice = N;
            bHasNotice = true;
        }
        UE_LOG(LogAlbionHost, Display, TEXT("[Mods][Notice] p=%d title='%s' text='%s'"),
            N.Player, *N.Title, *N.Text);
    }
    else if (Kind == 1002 && Op == TEXT("open_menu"))
    {
        const FString Name = Fields.FindRef(TEXT("name")).TrimStartAndEnd();
        if (!Name.IsEmpty() && MenuDefs.Contains(Name))
        {
            FScopeLock Lock(&RuntimeLock);
            PendingOpenMenu = Name;
        }
    }
}

bool FAlbionModHost::BuildMenuRows(const FString& MenuName, int32 Player, FString& OutTitle, TArray<FAlbionModMenuViewRow>& OutRows) const
{
    OutRows.Reset();
    const FAlbionModMenuDef* Def = MenuDefs.Find(MenuName);
    if (!Def) return false;

    OutTitle = Def->TitleTag.IsEmpty() ? MenuName : ResolveDisplayText(Def->TitleTag);

    // 1. Static entries from ui/templates.json
    for (const FAlbionModMenuEntryDef& E : Def->Entries)
    {
        FAlbionModMenuViewRow R;
        R.Name = E.Name;
        R.Label = ResolveDisplayText(E.Tag.IsEmpty() ? E.Name : E.Tag);
        R.Opens = E.Opens;
        R.Command = E.Command;
        R.OwnerMod = Def->OwnerMod;
        R.bIsFolder = !E.Opens.IsEmpty() && MenuDefs.Contains(E.Opens);
        if (!R.bIsFolder)
        {
            FString CmdOpens;
            if (TryParseOpensCommand(E.Command, CmdOpens) && MenuDefs.Contains(CmdOpens))
            {
                R.Opens = CmdOpens;
                R.bIsFolder = true;
            }
        }
        OutRows.Add(MoveTemp(R));
    }

    // 2. Dynamic rows stated via Refii.set_menu_rows(menu, rows, p)
    if (Def->Source.StartsWith(TEXT("rows"), ESearchCase::IgnoreCase))
    {
        FString ListName = MenuName;
        if (Def->Source.StartsWith(TEXT("rows:"), ESearchCase::IgnoreCase))
        {
            ListName = Def->Source.Mid(5).TrimStartAndEnd();
        }
        TArray<FAlbionModStatedRow> Stated;
        {
            FScopeLock Lock(&RuntimeLock);
            const FString PlayerKey = FString::Printf(TEXT("%d|%s"), Player, *ListName);
            const FString SharedKey = FString::Printf(TEXT("0|%s"), *ListName);
            if (const TArray<FAlbionModStatedRow>* Found = DynamicMenuRows.Find(PlayerKey))
            {
                Stated = *Found;
            }
            else if (const TArray<FAlbionModStatedRow>* Shared = DynamicMenuRows.Find(SharedKey))
            {
                Stated = *Shared;
            }
        }
        for (const FAlbionModStatedRow& S : Stated)
        {
            FAlbionModMenuViewRow R;
            R.Name = S.Name;
            R.Label = ResolveDisplayText(S.Label.IsEmpty() ? S.Name : S.Label);
            R.Command = S.Command;
            R.OwnerMod = Def->OwnerMod;
            R.bGhosted = S.bGhosted;
            FString CmdOpens;
            if (TryParseOpensCommand(S.Command, CmdOpens) && MenuDefs.Contains(CmdOpens))
            {
                R.Opens = CmdOpens;
                R.bIsFolder = true;
            }
            OutRows.Add(MoveTemp(R));
        }
    }

    return true;
}

bool FAlbionModHost::GetRecentNotice(double Now, FAlbionModNotice& OutNotice) const
{
    FScopeLock Lock(&RuntimeLock);
    if (!bHasNotice) return false;
    if ((Now - LatestNotice.ReceivedAt) > static_cast<double>(LatestNotice.Seconds))
    {
        return false;
    }
    OutNotice = LatestNotice;
    return true;
}

FString FAlbionModHost::GetLastNoticeSummary() const
{
    FScopeLock Lock(&RuntimeLock);
    if (!bHasNotice) return FString();
    if (!LatestNotice.Title.IsEmpty() && !LatestNotice.Text.IsEmpty())
    {
        return FString::Printf(TEXT("%s: %s"), *LatestNotice.Title, *LatestNotice.Text);
    }
    return LatestNotice.Text.IsEmpty() ? LatestNotice.Title : LatestNotice.Text;
}

bool FAlbionModHost::ConsumePendingOpenMenu(FString& OutMenuName)
{
    FScopeLock Lock(&RuntimeLock);
    if (PendingOpenMenu.IsEmpty()) return false;
    OutMenuName = PendingOpenMenu;
    PendingOpenMenu.Reset();
    return true;
}

FString FAlbionModHost::SanitizeCommandWord(const FString& Word)
{
    FString Out = Word.TrimStartAndEnd();
    Out.ReplaceInline(TEXT(" "), TEXT("_"));
    Out.ReplaceInline(TEXT("\t"), TEXT("_"));
    Out.ReplaceInline(TEXT("\n"), TEXT("_"));
    Out.ReplaceInline(TEXT("\r"), TEXT("_"));
    return Out.IsEmpty() ? TEXT("-") : Out;
}

FString FAlbionModHost::EscapeLuaSingleQuoted(const FString& Text)
{
    FString Out;
    Out.Reserve(Text.Len() + 4);
    Out.AppendChar(TEXT('\''));
    for (TCHAR C : Text)
    {
        if (C == TEXT('\\')) Out += TEXT("\\\\");
        else if (C == TEXT('\'')) Out += TEXT("\\'");
        else if (C == TEXT('\n')) Out += TEXT("\\n");
        else if (C == TEXT('\r')) Out += TEXT("\\r");
        else if (C == TEXT('\0')) Out += TEXT("\\0");
        else Out.AppendChar(C);
    }
    Out.AppendChar(TEXT('\''));
    return Out;
}

FString FAlbionModHost::BuildMenuRowCommandLine(
    const FString& Menu,
    const FString& Row,
    int32 Player,
    const FString& Mod,
    const FString& RowCommand)
{
    FString EncCmd = TEXT("-");
    if (!RowCommand.IsEmpty())
    {
        FTCHARToUTF8 Utf8(*RowCommand);
        EncCmd = FBase64::Encode(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
    }
    return FString::Printf(
        TEXT("menu_row %d %s %s %s %s - - - -1"),
        Player,
        *SanitizeCommandWord(Menu),
        *SanitizeCommandWord(Row),
        *SanitizeCommandWord(Mod),
        *EncCmd);
}

bool FAlbionModHost::TryParseOpensCommand(const FString& Command, FString& OutMenuName)
{
    if (!Command.StartsWith(TEXT("Opens:"), ESearchCase::CaseSensitive)) return false;
    OutMenuName = Command.Mid(6).TrimStartAndEnd();
    return !OutMenuName.IsEmpty();
}

FString FAlbionModHost::BuildModLuaCommandLine(
    const FString& Command,
    const FString& Menu,
    const FString& Row,
    int32 Player,
    const FString& Mod)
{
    if (!Command.StartsWith(TEXT("Mod:lua:"), ESearchCase::CaseSensitive))
    {
        return FString();
    }
    const FString Body = Command.Mid(8);
    int32 Colon = INDEX_NONE;
    FString FuncName;
    bool bHasArg = false;
    FString ArgStr;
    if (Body.FindChar(TEXT(':'), Colon))
    {
        FuncName = Body.Left(Colon).TrimStartAndEnd();
        ArgStr = Body.Mid(Colon + 1);
        bHasArg = true;
    }
    else
    {
        FuncName = Body.TrimStartAndEnd();
    }
    if (!IsLuaFuncPath(FuncName))
    {
        return FString();
    }

    const FString ArgLua = bHasArg ? EscapeLuaSingleQuoted(ArgStr) : TEXT("nil");
    return FString::Printf(
        TEXT("run_lua if Refii and Refii._menu_row then Refii._menu_row(%s, %s, {menu=%s,row=%s,player=%d,mod=%s,command=%s,button='',subject_kind='',definition='',spell=-1}) end"),
        *EscapeLuaSingleQuoted(FuncName),
        *ArgLua,
        *EscapeLuaSingleQuoted(Menu),
        *EscapeLuaSingleQuoted(Row),
        Player,
        *EscapeLuaSingleQuoted(Mod),
        *EscapeLuaSingleQuoted(Command));
}

int32 FAlbionModHost::DumpBabelContaining(const FString& Needle, int32 MaxLines) const
{
    int32 Found = 0;
    for (const TPair<uint32, FString>& Pair : BabelByHash)
    {
        if (!Pair.Value.Contains(Needle, ESearchCase::IgnoreCase)) continue;
        if (Found < MaxLines)
        {
            UE_LOG(LogTemp, Display, TEXT("[LiveQA][Babel] 0x%08X | %s"), Pair.Key, *Pair.Value.Left(220).ReplaceCharWithEscapedChar());
        }
        ++Found;
    }
    UE_LOG(LogTemp, Display, TEXT("[LiveQA][Babel] '%s' matched %d strings"), *Needle, Found);
    return Found;
}

bool FAlbionModHost::LoadGlobalsGdb(const FString& InstallRoot, const TSharedRef<FAlbionBnkFileSystem>& BnkFs)
{
    bGlobalsGdbLoaded = false;
    GdbRecords.Reset();
    GdbAliases.Reset();
    GdbNames.Reset();
    GdbNameTagToRecord.Reset();
    GdbWeaponNameTagToRecords.Reset();

    TArray<uint8> Bytes;
    FString LoadedFrom;
    const FString DiskPath = FPaths::Combine(InstallRoot, TEXT("assets"), TEXT("Fable2"), TEXT("game"), TEXT("data"), TEXT("Globals"), TEXT("globals.gdb"));
    if (FFileHelper::LoadFileToArray(Bytes, *DiskPath) && Bytes.Num() > 32)
    {
        LoadedFrom = DiskPath;
    }
    else
    {
        const TCHAR* VfsCandidates[] = {
            TEXT("globals/globals.gdb"),
            TEXT("data/globals/globals.gdb"),
        };
        for (const TCHAR* Cand : VfsCandidates)
        {
            if (BnkFs->ReadFile(Cand, Bytes) && Bytes.Num() > 32)
            {
                LoadedFrom = Cand;
                break;
            }
        }
    }

    if (Bytes.Num() <= 32)
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[Mods] Could not read globals.gdb for stock item stats"));
        return false;
    }

    const uint8* Data = Bytes.GetData();
    const int32 Size = Bytes.Num();
    const uint32 RecordCount = ReadBE32(Data + 4);
    const uint32 DataSize    = ReadBE32(Data + 8);
    const uint32 SchemaSize  = ReadBE32(Data + 12);
    const uint32 AliasCount  = ReadBE32(Data + 16);

    const uint64 SchemaBase = 24ull + DataSize;
    const uint64 HashBase   = SchemaBase + SchemaSize;
    const uint64 AliasBase  = (HashBase + 6ull * RecordCount + 3ull) & ~3ull;
    if (AliasBase + 8ull * AliasCount + 12ull > static_cast<uint64>(Size))
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[Mods] globals.gdb truncated header (size=%d)"), Size);
        return false;
    }

    GdbAliases.Reserve(static_cast<int32>(AliasCount));
    for (uint32 i = 0; i < AliasCount; ++i)
    {
        const uint32 Key = ReadBE32(Data + AliasBase + 8ull * i);
        const uint32 Val = ReadBE32(Data + AliasBase + 8ull * i + 4ull);
        GdbAliases.Add(Key, Val);
    }

    uint64 Pos = AliasBase + 8ull * AliasCount + 12ull;
    const uint32 NameCount = ReadBE32(Data + Pos - 4ull);
    GdbNames.Reserve(static_cast<int32>(NameCount));
    for (uint32 i = 0; i < NameCount && Pos + 4ull < static_cast<uint64>(Size); ++i)
    {
        const uint32 Key = ReadBE32(Data + Pos);
        Pos += 4ull;
        const uint64 Start = Pos;
        while (Pos < static_cast<uint64>(Size) && Data[Pos] != 0) ++Pos;
        FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(Data + Start), static_cast<int32>(Pos - Start));
        GdbNames.Add(Key, FString(Conv.Length(), Conv.Get()));
        if (Pos < static_cast<uint64>(Size)) ++Pos;
    }

    GdbRecords.Reserve(static_cast<int32>(RecordCount));
    uint64 RecPos = 24ull;
    for (uint32 i = 0; i < RecordCount; ++i)
    {
        if (RecPos + 4ull > SchemaBase) break;
        const uint64 SchemaOff = SchemaBase + ReadBE32(Data + RecPos);
        if (SchemaOff + 4ull > HashBase) break;
        uint32 FieldCount = ReadBE32(Data + SchemaOff) >> 8;
        if (SchemaOff + 4ull + 8ull * FieldCount > HashBase)
        {
            FieldCount = static_cast<uint32>(Data[SchemaOff])
                       + (static_cast<uint32>(Data[SchemaOff + 1]) << 8)
                       + (static_cast<uint32>(Data[SchemaOff + 2]) << 16);
        }
        if (SchemaOff + 4ull + 8ull * FieldCount > HashBase || RecPos + 4ull + 4ull * FieldCount > SchemaBase)
        {
            break;
        }
        const uint32 RecHash = ReadBE32(Data + HashBase + 4ull * i);
        TMap<uint32, FGdbFieldVal>& RecMap = GdbRecords.FindOrAdd(RecHash);
        RecMap.Reserve(static_cast<int32>(FieldCount));
        for (uint32 j = 0; j < FieldCount; ++j)
        {
            const uint32 FieldKey = ReadBE32(Data + SchemaOff + 4ull + 4ull * j);
            const uint8 FieldType = static_cast<uint8>(ReadBE32(Data + SchemaOff + 4ull + 4ull * (FieldCount + j)) >> 24);
            const uint32 FieldRaw = ReadBE32(Data + RecPos + 4ull + 4ull * j);
            RecMap.Add(FieldKey, FGdbFieldVal{ FieldType, FieldRaw });
        }
        RecPos += 4ull + 4ull * FieldCount;
    }

    // Build NameTag -> Definition record lookup for fallback when ShopPrice.Record is pending or on Inventory screens
    constexpr uint32 HashParent = 0x5F6317D5u;
    constexpr uint32 HashInvComp = 0xC3318103u;
    constexpr uint32 HashNameTag = 0x9555A6FCu;
    const uint32 HashShopComp = Fnv1Exact(TEXT("ShopItemComponent"));
    const uint32 HashWeaponComp = Fnv1Exact(TEXT("WeaponComponent"));

    auto FindInherited = [&](uint32 StartHash, uint32 KeyHash, FGdbFieldVal& OutVal) -> bool
    {
        uint32 Cur = StartHash;
        if (!GdbRecords.Contains(Cur))
        {
            if (const uint32* Aliased = GdbAliases.Find(Cur)) Cur = *Aliased;
        }
        for (int32 Depth = 0; Depth < 32 && Cur != 0u; ++Depth)
        {
            const TMap<uint32, FGdbFieldVal>* Rec = GdbRecords.Find(Cur);
            if (!Rec) break;
            if (const FGdbFieldVal* Found = Rec->Find(KeyHash))
            {
                OutVal = *Found;
                return true;
            }
            const FGdbFieldVal* Parent = Rec->Find(HashParent);
            if (!Parent || Parent->Raw == 0u || Parent->Raw == Cur) break;
            uint32 Next = Parent->Raw;
            if (!GdbRecords.Contains(Next))
            {
                if (const uint32* Aliased = GdbAliases.Find(Next)) Next = *Aliased;
            }
            Cur = Next;
        }
        return false;
    };

    for (const TPair<uint32, TMap<uint32, FGdbFieldVal>>& KV : GdbRecords)
    {
        FGdbFieldVal InvVal;
        if (!FindInherited(KV.Key, HashInvComp, InvVal) || InvVal.Raw == 0u) continue;
        FGdbFieldVal TagVal;
        if (!FindInherited(InvVal.Raw, HashNameTag, TagVal) || TagVal.Raw == 0u) continue;
        const FString* TagName = GdbNames.Find(TagVal.Raw);
        if (!TagName || TagName->IsEmpty()) continue;

        const FString UpperTag = TagName->ToUpper();
        FGdbFieldVal WeaponVal;
        if (FindInherited(KV.Key, HashWeaponComp, WeaponVal) && WeaponVal.Raw != 0u)
        {
            GdbWeaponNameTagToRecords.Add(UpperTag, KV.Key);
        }
        if (!GdbNameTagToRecord.Contains(UpperTag))
        {
            GdbNameTagToRecord.Add(UpperTag, KV.Key);
        }
        else
        {
            // Prefer records carrying ShopItemComponent when multiple definitions share a NameTag
            FGdbFieldVal ShopVal;
            if (FindInherited(KV.Key, HashShopComp, ShopVal) && ShopVal.Raw != 0u)
            {
                GdbNameTagToRecord[UpperTag] = KV.Key;
            }
        }
    }

    bGlobalsGdbLoaded = (GdbRecords.Num() > 0);
    UE_LOG(LogAlbionHost, Display, TEXT("[Mods] Loaded globals.gdb (%d records, %d aliases, %d names, %d item tags) from '%s'"),
        GdbRecords.Num(), GdbAliases.Num(), GdbNames.Num(), GdbNameTagToRecord.Num(), *LoadedFrom);
    return bGlobalsGdbLoaded;
}

uint32 FAlbionModHost::FindOwnedWeaponDefinition(const FString& NameTag, TFunctionRef<bool(uint32)> IsOwned) const
{
    const FString Key = NameTag.ToUpper();
    uint32 Owned = 0u;
    for (auto It = GdbWeaponNameTagToRecords.CreateConstKeyIterator(Key); It; ++It)
    {
        if (!IsOwned(It.Value())) continue;
        if (Owned != 0u) return 0u;
        Owned = It.Value();
    }
    return Owned;
}

bool FAlbionModHost::ResolveItemDetails(uint32 RecordHash, const FString& FallbackNameTag, FAlbionItemDetailsResult& OutDetails) const
{
    OutDetails = FAlbionItemDetailsResult{};
    if (!bGlobalsGdbLoaded) return false;

    constexpr uint32 HashParent  = 0x5F6317D5u;
    constexpr uint32 HashNullGdb = 0x811C9DC5u; // FNV-1("")
    constexpr uint32 HashInvComp = 0xC3318103u;
    constexpr uint32 HashNameTag = 0x9555A6FCu;
    constexpr uint32 HashDescTag = 0xD823B12Bu;
    constexpr uint32 HashIcon    = 0x46F0F9CEu;
    constexpr uint32 HashCat     = 0xFE6FDF41u;

    auto ResolveAlias = [&](uint32 H) -> uint32
    {
        if (H == 0u || H == HashNullGdb) return 0u;
        if (GdbRecords.Contains(H)) return H;
        if (const uint32* Aliased = GdbAliases.Find(H)) return *Aliased;
        return H;
    };

    auto FindInherited = [&](uint32 StartHash, uint32 KeyHash, FGdbFieldVal& OutVal) -> bool
    {
        uint32 Cur = ResolveAlias(StartHash);
        for (int32 Depth = 0; Depth < 32 && Cur != 0u; ++Depth)
        {
            const TMap<uint32, FGdbFieldVal>* Rec = GdbRecords.Find(Cur);
            if (!Rec) break;
            if (const FGdbFieldVal* Found = Rec->Find(KeyHash))
            {
                OutVal = *Found;
                return true;
            }
            const FGdbFieldVal* Parent = Rec->Find(HashParent);
            if (!Parent || Parent->Raw == 0u || Parent->Raw == Cur) break;
            Cur = ResolveAlias(Parent->Raw);
        }
        return false;
    };

    auto TryRef = [&](uint32 OwnerHash, const TCHAR* PropName, uint32& OutTarget) -> bool
    {
        OutTarget = 0u;
        FGdbFieldVal V;
        if (!FindInherited(OwnerHash, Fnv1Exact(PropName), V)) return false;
        const uint32 Target = ResolveAlias(V.Raw);
        if (Target == 0u || !GdbRecords.Contains(Target)) return false;
        OutTarget = Target;
        return true;
    };

    auto ReadInt = [&](uint32 OwnerHash, const TCHAR* PropName, int32 DefaultVal = 0) -> int32
    {
        FGdbFieldVal V;
        if (!FindInherited(OwnerHash, Fnv1Exact(PropName), V)) return DefaultVal;
        return static_cast<int32>(V.Raw);
    };

    auto ReadBool = [&](uint32 OwnerHash, const TCHAR* PropName) -> bool
    {
        FGdbFieldVal V;
        if (!FindInherited(OwnerHash, Fnv1Exact(PropName), V)) return false;
        return V.Raw != 0u;
    };

    auto ReadFloat = [&](uint32 OwnerHash, const TCHAR* PropName) -> float
    {
        FGdbFieldVal V;
        if (!FindInherited(OwnerHash, Fnv1Exact(PropName), V)) return 0.0f;
        if (V.Type == 3)
        {
            float F = 0.0f;
            FMemory::Memcpy(&F, &V.Raw, sizeof(float));
            return FMath::IsFinite(F) ? F : 0.0f;
        }
        if (V.Type == 1)
        {
            return static_cast<float>(static_cast<int32>(V.Raw));
        }
        return 0.0f;
    };

    auto BabelTag = [&](const FString& Tag) -> FString
    {
        if (Tag.IsEmpty()) return FString();
        FString Val;
        if (LookupSingleKey(Tag, Val)) return Val;
        return FString();
    };

    auto FormatFloat = [](float V, bool bPercent) -> FString
    {
        const float Scaled = (bPercent && FMath::Abs(V) < 1.0f) ? (V * 100.0f) : V;
        FString Num = FString::Printf(TEXT("%.2f"), Scaled);
        while (Num.Contains(TEXT(".")) && (Num.EndsWith(TEXT("0")) || Num.EndsWith(TEXT("."))))
        {
            const bool bWasDot = Num.EndsWith(TEXT("."));
            Num.LeftChopInline(1);
            if (bWasDot) break;
        }
        if (Num == TEXT("-0")) Num = TEXT("0");
        return (bPercent && FMath::Abs(V) < 1.0f) ? (Num + TEXT("%")) : Num;
    };

    uint32 RootHash = ResolveAlias(RecordHash);
    if (RootHash == 0u || !GdbRecords.Contains(RootHash))
    {
        if (!FallbackNameTag.IsEmpty())
        {
            const uint32 ByFnv = ResolveAlias(Fnv1Exact(FallbackNameTag));
            if (ByFnv != 0u && GdbRecords.Contains(ByFnv))
            {
                RootHash = ByFnv;
            }
            else if (const uint32* ByTag = GdbNameTagToRecord.Find(FallbackNameTag.ToUpper()))
            {
                RootHash = ResolveAlias(*ByTag);
            }
        }
    }
    if (RootHash == 0u || !GdbRecords.Contains(RootHash))
    {
        return false;
    }

    OutDetails.bValid = true;
    OutDetails.RecordHash = RootHash;

    // Locate InventoryItemComponent (or RootHash itself if caller resolved directly to the component)
    uint32 InvHash = 0u;
    {
        FGdbFieldVal InvVal;
        if (FindInherited(RootHash, HashInvComp, InvVal) && InvVal.Raw != 0u)
        {
            InvHash = ResolveAlias(InvVal.Raw);
        }
        if (InvHash == 0u || !GdbRecords.Contains(InvHash))
        {
            InvHash = RootHash;
        }
    }

    // Name, Description, Icon, Rating, Category
    {
        FGdbFieldVal TagVal;
        if (FindInherited(InvHash, HashNameTag, TagVal) && TagVal.Raw != 0u)
        {
            if (const FString* NameStr = GdbNames.Find(TagVal.Raw))
            {
                OutDetails.DisplayName = BabelTag(*NameStr);
            }
            if (OutDetails.DisplayName.IsEmpty())
            {
                OutDetails.DisplayName = ResolveBabelHashRaw(TagVal.Raw);
            }
        }
        if (FindInherited(InvHash, HashDescTag, TagVal) && TagVal.Raw != 0u)
        {
            if (const FString* DescStr = GdbNames.Find(TagVal.Raw))
            {
                OutDetails.Description = BabelTag(*DescStr);
            }
            if (OutDetails.Description.IsEmpty())
            {
                OutDetails.Description = ResolveBabelHashRaw(TagVal.Raw);
            }
        }
        if (FindInherited(InvHash, HashIcon, TagVal) && TagVal.Raw != 0u)
        {
            if (const FString* IconStr = GdbNames.Find(TagVal.Raw))
            {
                FString Path = *IconStr;
                Path.ReplaceInline(TEXT("\\"), TEXT("/"));
                int32 DotIdx = INDEX_NONE;
                if (Path.FindLastChar(TEXT('.'), DotIdx) && DotIdx > 0)
                {
                    Path = Path.Left(DotIdx);
                }
                if (!Path.IsEmpty())
                {
                    OutDetails.IconTexPath = Path + TEXT(".tex");
                }
            }
        }
        OutDetails.Rating = ReadInt(InvHash, TEXT("Rating"), 0);
        OutDetails.bUsable = ReadBool(InvHash, TEXT("UsableFromInventory"));
        OutDetails.Category = ReadInt(InvHash, TEXT("Category"), 0);

        // Stock 3D menu preview model & artist offsets (Engine_ItemDetails.cs:159-163, 642, 791-815)
        constexpr uint32 HashGuiMesh    = 0x0EE6E0A5u; // GUIScreenMesh
        constexpr uint32 HashGuiTrans   = 0x304AE802u; // GUIScreenTranslationOffset
        constexpr uint32 HashGuiRot     = 0x6C8C3F5Du; // GUIScreenRotationOffset
        constexpr uint32 HashGuiScale   = 0xA1AB8D29u; // GUIScreenScaleMultiplier
        constexpr uint32 HashGuiAxis    = 0xD8A21E7Fu; // GUIScreenRotationAxis
        constexpr uint32 HashModelFile  = 0x0C17DB4Eu; // ModelFile

        auto FindInvOrRoot = [&](uint32 KeyHash, FGdbFieldVal& OutV) -> bool
        {
            if (FindInherited(InvHash, KeyHash, OutV)) return true;
            if (RootHash != InvHash && FindInherited(RootHash, KeyHash, OutV)) return true;
            return false;
        };

        FGdbFieldVal PreviewVal;
        if (FindInvOrRoot(HashGuiMesh, PreviewVal) && PreviewVal.Raw != 0u && PreviewVal.Raw != HashNullGdb)
        {
            OutDetails.PreviewMeshHash = PreviewVal.Raw;
        }
        if (OutDetails.PreviewMeshHash == 0u)
        {
            uint32 StaticMeshComp = 0u;
            if (TryRef(RootHash, TEXT("GraphicAppearanceStaticMeshComponent"), StaticMeshComp))
            {
                FGdbFieldVal MF;
                if (FindInherited(StaticMeshComp, HashModelFile, MF) && MF.Raw != 0u && MF.Raw != HashNullGdb)
                {
                    OutDetails.PreviewMeshHash = MF.Raw;
                }
            }
        }
        if (OutDetails.PreviewMeshHash == 0u)
        {
            // Fallback for clothing / morphable items: GraphicAppearanceMorphableMeshComponent or AppearanceModifierComponent Mesh/MaleMesh
            uint32 MorphComp = 0u;
            if (TryRef(RootHash, TEXT("GraphicAppearanceMorphableMeshComponent"), MorphComp))
            {
                FGdbFieldVal MF;
                if (FindInherited(MorphComp, HashModelFile, MF) && MF.Raw != 0u && MF.Raw != HashNullGdb)
                {
                    OutDetails.PreviewMeshHash = MF.Raw;
                }
            }
            uint32 AppComp = 0u;
            if (OutDetails.PreviewMeshHash == 0u && TryRef(RootHash, TEXT("AppearanceModifierComponent"), AppComp))
            {
                static const TCHAR* kMeshProps[4] = {
                    TEXT("Mesh"), TEXT("MaleMesh"), TEXT("MeshAsset"), TEXT("DefaultMaleMesh")
                };
                for (const TCHAR* MP : kMeshProps)
                {
                    FGdbFieldVal MV;
                    if (FindInherited(AppComp, Fnv1Exact(MP), MV) && MV.Raw != 0u && MV.Raw != HashNullGdb)
                    {
                        OutDetails.PreviewMeshHash = MV.Raw;
                        break;
                    }
                }
                // For full outfits (Cat=25 SuitParts), fall back to first piece's GUIScreenMesh or ModelFile
                if (OutDetails.PreviewMeshHash == 0u && OutDetails.Category == 25)
                {
                    uint32 SuitPartsHash = 0u;
                    if (TryRef(AppComp, TEXT("SuitParts"), SuitPartsHash))
                    {
                        if (const TMap<uint32, FGdbFieldVal>* PartsRec = GdbRecords.Find(SuitPartsHash))
                        {
                            for (const TPair<uint32, FGdbFieldVal>& PKV : *PartsRec)
                            {
                                if (PKV.Key == HashParent || (PKV.Value.Type != 6 && PKV.Value.Type != 7)) continue;
                                const uint32 PieceHash = ResolveAlias(PKV.Value.Raw);
                                if (PieceHash == 0u || !GdbRecords.Contains(PieceHash)) continue;
                                FGdbFieldVal PM;
                                if (FindInherited(PieceHash, HashGuiMesh, PM) && PM.Raw != 0u && PM.Raw != HashNullGdb)
                                {
                                    OutDetails.PreviewMeshHash = PM.Raw;
                                    break;
                                }
                                uint32 PieceInv = 0u;
                                if (TryRef(PieceHash, TEXT("InventoryItemComponent"), PieceInv) &&
                                    FindInherited(PieceInv, HashGuiMesh, PM) && PM.Raw != 0u && PM.Raw != HashNullGdb)
                                {
                                    OutDetails.PreviewMeshHash = PM.Raw;
                                    break;
                                }
                                uint32 PieceGasm = 0u;
                                if (TryRef(PieceHash, TEXT("GraphicAppearanceStaticMeshComponent"), PieceGasm) &&
                                    FindInherited(PieceGasm, HashModelFile, PM) && PM.Raw != 0u && PM.Raw != HashNullGdb)
                                {
                                    OutDetails.PreviewMeshHash = PM.Raw;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        }
        if (FindInvOrRoot(HashGuiScale, PreviewVal) && PreviewVal.Type == 3)
        {
            float Sc = 0.0f;
            FMemory::Memcpy(&Sc, &PreviewVal.Raw, sizeof(float));
            if (FMath::IsFinite(Sc)) OutDetails.PreviewScale = Sc;
        }
        if (FindInvOrRoot(HashGuiAxis, PreviewVal))
        {
            OutDetails.PreviewRotationAxis = static_cast<int32>(PreviewVal.Raw);
        }
        auto ReadVecRef = [&](uint32 KeyHash) -> FVector3f
        {
            FGdbFieldVal RV;
            if (!FindInvOrRoot(KeyHash, RV) || RV.Raw == 0u || RV.Raw == HashNullGdb) return FVector3f::ZeroVector;
            const uint32 VecHash = ResolveAlias(RV.Raw);
            if (VecHash == 0u || !GdbRecords.Contains(VecHash)) return FVector3f::ZeroVector;
            return FVector3f(
                ReadFloat(VecHash, TEXT("X")),
                ReadFloat(VecHash, TEXT("Y")),
                ReadFloat(VecHash, TEXT("Z")));
        };
        OutDetails.PreviewTranslation = ReadVecRef(HashGuiTrans);
        OutDetails.PreviewRotation = ReadVecRef(HashGuiRot);
    }

    // BasePrice from ShopItemComponent
    uint32 ShopHash = 0u;
    if (TryRef(RootHash, TEXT("ShopItemComponent"), ShopHash) || TryRef(InvHash, TEXT("ShopItemComponent"), ShopHash))
    {
        OutDetails.BasePrice = ReadInt(ShopHash, TEXT("BasePrice"), -1);
    }

    auto AddStat = [&](const FString& Label, const FString& Value)
    {
        if (Label.IsEmpty() || Value.IsEmpty()) return;
        OutDetails.StatLines.Emplace(Label, Value);
        if (OutDetails.PrimaryStat.Key.IsEmpty())
        {
            OutDetails.PrimaryStat = TPair<FString, FString>(Label, Value);
        }
    };

    static const TCHAR* kAppearanceProps[21] = {
        TEXT("Attractiveness"), TEXT("Poshness"), TEXT("Friendliness"), TEXT("Politeness"), TEXT("Ridiculousness"),
        TEXT("Entertainment"), TEXT("Romance"), TEXT("Extroversion"), TEXT("Morality"), TEXT("Scariness"), TEXT("Crudeness"),
        TEXT("Raunchiness"), TEXT("Purity"), TEXT("Funny"), TEXT("Aggressiveness"), TEXT("Childishness"), TEXT("MoralityGood"),
        TEXT("MoralityEvil"), TEXT("Rudeness"), TEXT("Ugliness"), TEXT("Transvestism")
    };

    auto CollectEffects = [&](uint32 CompHash, const TCHAR* SubListName)
    {
        uint32 EffectsHash = 0u;
        if (!TryRef(CompHash, SubListName, EffectsHash)) return;
        float BestMag = 0.0f;
        for (int32 i = 0; i < 21; ++i)
        {
            const float Val = ReadFloat(EffectsHash, kAppearanceProps[i]);
            if (Val == 0.0f) continue;
            const FString Tag = FString(TEXT("GUI_SCREEN_APPEARANCE_")) + FString(kAppearanceProps[i]).ToUpper();
            const FString Lbl = BabelTag(Tag);
            const FString ValStr = FormatFloat(Val, true);
            if (!Lbl.IsEmpty())
            {
                OutDetails.StatLines.Emplace(Lbl, ValStr);
                if (FMath::Abs(Val) > BestMag)
                {
                    BestMag = FMath::Abs(Val);
                    OutDetails.PrimaryStat = TPair<FString, FString>(Lbl, ValStr);
                }
            }
        }
    };

    // Exact stock category dispatch from Engine_UiItemStats.cs (sub_824698D8)
    const int32 Cat = OutDetails.Category;
    if (Cat == 1)
    {
        uint32 WepHash = 0u;
        if (TryRef(RootHash, TEXT("WeaponComponent"), WepHash))
        {
            const float Dmg = ReadFloat(WepHash, TEXT("DamageMultiplier"));
            if (Dmg != 0.0f)
            {
                AddStat(BabelTag(TEXT("GUI_SCREEN_INVENTORY_WEAPON_DAMAGE")), FormatFloat(Dmg, true));
            }
            const float Spd = ReadFloat(WepHash, TEXT("AttackSpeedMultiplier"));
            if (Spd != 0.0f)
            {
                const TCHAR* BandTag = (FMath::Abs(Spd - 1.0f) < 0.003f)
                    ? TEXT("GUI_SCREEN_EQUIPMENT_NORMAL")
                    : (Spd > 1.0f ? TEXT("GUI_SCREEN_EQUIPMENT_FAST") : TEXT("GUI_SCREEN_EQUIPMENT_SLOW"));
                OutDetails.StatLines.Emplace(BabelTag(TEXT("GUI_SCREEN_INVENTORY_WEAPON_ATTACK_SPEED")), BabelTag(BandTag));
            }
        }
        uint32 FireHash = 0u;
        if (TryRef(RootHash, TEXT("FirearmComponent"), FireHash))
        {
            const int32 Ammo = ReadInt(FireHash, TEXT("BulletCapacity"), 0);
            if (Ammo != 0) AddStat(BabelTag(TEXT("GUI_SCREEN_INVENTORY_FIREARM_AMMO")), FString::FromInt(Ammo));
            const float Reload = ReadFloat(FireHash, TEXT("ReloadTime"));
            if (Reload != 0.0f) AddStat(BabelTag(TEXT("GUI_SCREEN_INVENTORY_FIREARM_RELOAD_TIME")), FormatFloat(Reload, true));
            const float Range = ReadFloat(FireHash, TEXT("Range"));
            if (Range != 0.0f) AddStat(BabelTag(TEXT("GUI_SCREEN_INVENTORY_FIREARM_RANGE")), FormatFloat(Range, true));
        }
        uint32 AugHash = 0u;
        if (TryRef(RootHash, TEXT("AugmentableComponent"), AugHash))
        {
            const int32 Slots = FMath::Clamp(ReadInt(AugHash, TEXT("NumberOfSlots"), 0), 0, 8);
            TArray<FString> SeededNames;
            uint32 InitListHash = 0u;
            if (TryRef(AugHash, TEXT("InitialAugmentations"), InitListHash))
            {
                for (int32 s = 1; s <= 8; ++s)
                {
                    uint32 EntryHash = 0u;
                    if (!TryRef(InitListHash, *FString::Printf(TEXT("Augmentation%d"), s), EntryHash)) break;
                    auto ReadAugTagPart = [&](const TCHAR* Prop) -> FString
                    {
                        FGdbFieldVal TV;
                        if (!FindInherited(EntryHash, Fnv1Exact(Prop), TV) || TV.Raw == 0u || TV.Raw == HashNullGdb) return FString();
                        FGdbFieldVal NT;
                        if (!FindInherited(TV.Raw, HashNameTag, NT) || NT.Raw == 0u) return FString();
                        const FString* S = GdbNames.Find(NT.Raw);
                        return (S && !S->IsEmpty()) ? (*S + TEXT("_")) : FString();
                    };
                    const FString P1 = ReadAugTagPart(TEXT("PrimaryType"));
                    if (!P1.IsEmpty())
                    {
                        const FString P2 = ReadAugTagPart(TEXT("SecondaryType"));
                        const FString Tag = TEXT("INV_ITEM_AUGMENTATION_") + P1 + P2 + TEXT("NAME");
                        FString AN = BabelTag(Tag);
                        if (AN.IsEmpty()) AN = Tag;
                        SeededNames.Add(AN);
                    }
                }
            }
            const FString EmptyLbl = BabelTag(TEXT("GUI_SCREEN_AUGMENT_EMPTY"));
            for (int32 s = 0; s < Slots; ++s)
            {
                OutDetails.Augments.Add(SeededNames.IsValidIndex(s) ? SeededNames[s] : (EmptyLbl.IsEmpty() ? TEXT("Empty") : EmptyLbl));
            }
        }
    }
    else if (Cat == 3)
    {
        uint32 GiftHash = 0u;
        if (TryRef(RootHash, TEXT("GiftComponent"), GiftHash) || TryRef(InvHash, TEXT("GiftComponent"), GiftHash))
        {
            CollectEffects(GiftHash, TEXT("Effects"));
        }
    }
    else if (Cat == 4)
    {
        uint32 TrophyHash = 0u, ExprHash = 0u;
        if ((TryRef(RootHash, TEXT("TrophyExpressionDataComponent"), TrophyHash) || TryRef(InvHash, TEXT("TrophyExpressionDataComponent"), TrophyHash)) &&
            TryRef(TrophyHash, TEXT("ExpressionData"), ExprHash))
        {
            const int32 Renown = ReadInt(ExprHash, TEXT("RenownBonus"), 0);
            if (Renown != 0) AddStat(BabelTag(TEXT("GUI_SCREEN_INVENTORY_RENOWN")), FString::FromInt(Renown));
        }
    }
    else if (Cat == 5 || Cat == 6)
    {
        uint32 BonusHash = 0u;
        if (TryRef(RootHash, TEXT("BonusEffects"), BonusHash) || TryRef(InvHash, TEXT("BonusEffects"), BonusHash))
        {
            static const struct { const TCHAR* Prop; const TCHAR* Tag; bool bFloat; } kBonuses[12] = {
                { TEXT("MaxHealthModifier"),   TEXT("GUI_SCREEN_INVENTORY_MAXHEALTH"),    false },
                { TEXT("HealthModifier"),      TEXT("GUI_SCREEN_INVENTORY_HEALTH"),       false },
                { TEXT("ManaModifier"),        TEXT("GUI_SCREEN_INVENTORY_MANA"),         false },
                { TEXT("GeneralExpModifier"),  TEXT("GUI_SCREEN_INVENTORY_EXP"),          false },
                { TEXT("StrengthExpModifier"), TEXT("GUI_SCREEN_INVENTORY_EXP_STRENGTH"), false },
                { TEXT("SkillExpModifier"),    TEXT("GUI_SCREEN_INVENTORY_EXP_SKILL"),    false },
                { TEXT("WillExpModifier"),     TEXT("GUI_SCREEN_INVENTORY_EXP_WILL"),     false },
                { TEXT("MoralityModifier"),    TEXT("GUI_SCREEN_INVENTORY_MORALITY"),     true  },
                { TEXT("PurityModifier"),      TEXT("GUI_SCREEN_INVENTORY_PURITY"),       true  },
                { TEXT("FatModifier"),         TEXT("GUI_SCREEN_INVENTORY_FAT"),          true  },
                { TEXT("AgeModifier"),         TEXT("GUI_SCREEN_INVENTORY_AGE"),          true  },
                { TEXT("AlcoholLevel"),        TEXT("GUI_SCREEN_INVENTORY_ALCOHOL"),      true  },
            };
            for (int32 i = 0; i < 12; ++i)
            {
                const FString Lbl = BabelTag(kBonuses[i].Tag);
                if (Lbl.IsEmpty()) continue;
                if (kBonuses[i].bFloat)
                {
                    const float FV = ReadFloat(BonusHash, kBonuses[i].Prop);
                    if (FV != 0.0f) AddStat(Lbl, FormatFloat(FV, true));
                }
                else
                {
                    const int32 IV = ReadInt(BonusHash, kBonuses[i].Prop, 0);
                    if (IV != 0) AddStat(Lbl, FString::FromInt(IV));
                }
            }
        }
    }
    else if (Cat == 15)
    {
        uint32 FurnHash = 0u;
        if (TryRef(RootHash, TEXT("FurnitureUnlockComponent"), FurnHash))
        {
            const int32 Lvl = ReadInt(FurnHash, TEXT("Level"), 0);
            if (Lvl != 0) AddStat(BabelTag(TEXT("GUI_SCREEN_INVENTORY_FURNITURE_UPGRADEPRICE")), FString::FromInt(Lvl));
        }
    }
    else if ((Cat >= 9 && Cat <= 13) || (Cat >= 17 && Cat <= 23))
    {
        uint32 AppHash = 0u;
        if (TryRef(RootHash, TEXT("AppearanceModifierComponent"), AppHash) || TryRef(InvHash, TEXT("AppearanceModifierComponent"), AppHash))
        {
            CollectEffects(AppHash, TEXT("DefaultMaleEffects"));
        }
    }
    else if (Cat == 25)
    {
        uint32 AppHash = 0u, PartsHash = 0u;
        if ((TryRef(RootHash, TEXT("AppearanceModifierComponent"), AppHash) || TryRef(InvHash, TEXT("AppearanceModifierComponent"), AppHash)) &&
            TryRef(AppHash, TEXT("SuitParts"), PartsHash))
        {
            TMap<int32, float> Totals;
            TSet<uint32> SeenParts;
            uint32 Cur = PartsHash;
            for (int32 Depth = 0; Depth < 16 && Cur != 0u; ++Depth)
            {
                const TMap<uint32, FGdbFieldVal>* Rec = GdbRecords.Find(Cur);
                if (!Rec) break;
                for (const TPair<uint32, FGdbFieldVal>& FKV : *Rec)
                {
                    if (FKV.Key == HashParent || (FKV.Value.Type != 6 && FKV.Value.Type != 7)) continue;
                    const uint32 PartHash = ResolveAlias(FKV.Value.Raw);
                    if (PartHash == 0u || SeenParts.Contains(PartHash)) continue;
                    SeenParts.Add(PartHash);
                    uint32 PartApp = 0u, PartEff = 0u;
                    if (TryRef(PartHash, TEXT("AppearanceModifierComponent"), PartApp) &&
                        TryRef(PartApp, TEXT("DefaultMaleEffects"), PartEff))
                    {
                        for (int32 i = 0; i < 21; ++i)
                        {
                            const float V = ReadFloat(PartEff, kAppearanceProps[i]);
                            if (V != 0.0f) Totals.FindOrAdd(i) += V;
                        }
                    }
                }
                const FGdbFieldVal* Parent = Rec->Find(HashParent);
                if (!Parent || Parent->Raw == 0u || Parent->Raw == Cur) break;
                Cur = ResolveAlias(Parent->Raw);
            }
            float BestMag = 0.0f;
            for (int32 i = 0; i < 21; ++i)
            {
                const float* ValPtr = Totals.Find(i);
                if (!ValPtr || *ValPtr == 0.0f) continue;
                const FString Tag = FString(TEXT("GUI_SCREEN_APPEARANCE_")) + FString(kAppearanceProps[i]).ToUpper();
                const FString Lbl = BabelTag(Tag);
                const FString ValStr = FormatFloat(*ValPtr, true);
                if (!Lbl.IsEmpty())
                {
                    OutDetails.StatLines.Emplace(Lbl, ValStr);
                    if (FMath::Abs(*ValPtr) > BestMag)
                    {
                        BestMag = FMath::Abs(*ValPtr);
                        OutDetails.PrimaryStat = TPair<FString, FString>(Lbl, ValStr);
                    }
                }
            }
        }
    }

    return true;
}

bool FAlbionModHost::ResolveRealEstateDetails(
    uint32 BuildingRecord,
    uint32 BonusesRecord,
    uint32 TitleRecord,
    FAlbionRealEstateGdbDetails& OutDetails) const
{
    OutDetails = FAlbionRealEstateGdbDetails{};
    if (!bGlobalsGdbLoaded) return false;

    constexpr uint32 HashParent  = 0x5F6317D5u;
    constexpr uint32 HashNullGdb = 0x811C9DC5u; // FNV-1("")

    auto ResolveAlias = [&](uint32 H) -> uint32
    {
        if (H == 0u || H == HashNullGdb) return 0u;
        if (GdbRecords.Contains(H)) return H;
        if (const uint32* Aliased = GdbAliases.Find(H)) return *Aliased;
        return H;
    };

    auto FindInherited = [&](uint32 StartHash, uint32 KeyHash, FGdbFieldVal& OutVal) -> bool
    {
        uint32 Cur = ResolveAlias(StartHash);
        for (int32 Depth = 0; Depth < 32 && Cur != 0u; ++Depth)
        {
            const TMap<uint32, FGdbFieldVal>* Rec = GdbRecords.Find(Cur);
            if (!Rec) break;
            if (const FGdbFieldVal* Found = Rec->Find(KeyHash))
            {
                OutVal = *Found;
                return true;
            }
            const FGdbFieldVal* Parent = Rec->Find(HashParent);
            if (!Parent || Parent->Raw == 0u || Parent->Raw == Cur) break;
            Cur = ResolveAlias(Parent->Raw);
        }
        return false;
    };

    auto ReadTagBabel = [&](uint32 RecHash, uint32 FieldHash) -> FString
    {
        if (RecHash == 0u) return FString();
        FGdbFieldVal V;
        if (!FindInherited(RecHash, FieldHash, V) || V.Raw == 0u || V.Raw == HashNullGdb) return FString();
        if (const FString* TagName = GdbNames.Find(V.Raw))
        {
            if (!TagName->IsEmpty())
            {
                FString Resolved;
                if (LookupSingleKey(*TagName, Resolved) && !Resolved.IsEmpty())
                {
                    return Resolved;
                }
                const FString Direct = ResolveBabelHashRaw(Fnv1Exact(*TagName));
                if (!Direct.IsEmpty()) return Direct;
                return *TagName;
            }
        }
        return ResolveBabelHashRaw(V.Raw);
    };

    static const uint32 HashBuildingName = Fnv1Exact(TEXT("BuildingName"));
    static const uint32 HashBuildingAddr = Fnv1Exact(TEXT("BuildingAddress"));
    static const uint32 HashBuildingAnec = Fnv1Exact(TEXT("BuildingAnecdotes"));
    static const uint32 HashCanSell      = Fnv1Exact(TEXT("CanSellOncePurchased"));
    static const uint32 HashHeroTitleCmp = Fnv1Exact(TEXT("HeroTitleComponent"));
    static const uint32 HashTextTag      = Fnv1Exact(TEXT("TextTag"));
    static const uint32 HashBonuses      = Fnv1Exact(TEXT("Bonuses"));
    static const uint32 HashShortNameTag = Fnv1Exact(TEXT("ShortNameTextTag"));

    const uint32 Bldg = ResolveAlias(BuildingRecord);
    if (Bldg != 0u && GdbRecords.Contains(Bldg))
    {
        OutDetails.bValid = true;
        OutDetails.BuildingName = ReadTagBabel(Bldg, HashBuildingName);
        OutDetails.Address      = ReadTagBabel(Bldg, HashBuildingAddr);
        OutDetails.Anecdotes    = ReadTagBabel(Bldg, HashBuildingAnec);
        FGdbFieldVal SellVal;
        if (FindInherited(Bldg, HashCanSell, SellVal))
        {
            OutDetails.bCanSell = (SellVal.Raw != 0u);
        }
    }

    const uint32 Title = ResolveAlias(TitleRecord);
    if (Title != 0u && GdbRecords.Contains(Title))
    {
        FGdbFieldVal CompVal;
        if (FindInherited(Title, HashHeroTitleCmp, CompVal) && (CompVal.Type == 6 || CompVal.Type == 7))
        {
            const uint32 CompHash = ResolveAlias(CompVal.Raw);
            if (CompHash != 0u)
            {
                OutDetails.HeroTitle = ReadTagBabel(CompHash, HashTextTag);
            }
        }
    }

    // Two-level GDB Bonuses walk (Engine_UiRealEstatePage.cs:322-349, sub_82917F60):
    // BonusesRecord -> inherited type-6 Ref 'Bonuses' -> Group record -> enumerate Group's inherited
    // fields (root-most first, child shadowing ancestor, 'parent' excluded) and resolve each type-6
    // bonus record's 'ShortNameTextTag' through Babel.
    const uint32 BonusOwner = ResolveAlias(BonusesRecord != 0u ? BonusesRecord : BuildingRecord);
    if (BonusOwner != 0u && GdbRecords.Contains(BonusOwner))
    {
        FGdbFieldVal GroupVal;
        if (FindInherited(BonusOwner, HashBonuses, GroupVal) && (GroupVal.Type == 6 || GroupVal.Type == 7))
        {
            const uint32 GroupHash = ResolveAlias(GroupVal.Raw);
            if (GroupHash != 0u && GdbRecords.Contains(GroupHash))
            {
                // Build inheritance chain [child, ..., root], then walk root -> child
                TArray<uint32> Chain;
                uint32 Cur = GroupHash;
                for (int32 Depth = 0; Depth < 32 && Cur != 0u; ++Depth)
                {
                    if (Chain.Contains(Cur)) break;
                    const TMap<uint32, FGdbFieldVal>* Rec = GdbRecords.Find(Cur);
                    if (!Rec) break;
                    Chain.Add(Cur);
                    const FGdbFieldVal* Parent = Rec->Find(HashParent);
                    if (!Parent || Parent->Raw == 0u || Parent->Raw == Cur) break;
                    Cur = ResolveAlias(Parent->Raw);
                }

                // Preserve ordered keys (root-most first) while allowing child fields to shadow ancestor fields
                TArray<uint32> OrderedKeys;
                TMap<uint32, FGdbFieldVal> EffectiveFields;
                for (int32 ci = Chain.Num() - 1; ci >= 0; --ci)
                {
                    const TMap<uint32, FGdbFieldVal>* Rec = GdbRecords.Find(Chain[ci]);
                    if (!Rec) continue;
                    for (const TPair<uint32, FGdbFieldVal>& KV : *Rec)
                    {
                        if (KV.Key == HashParent) continue;
                        if (!EffectiveFields.Contains(KV.Key))
                        {
                            OrderedKeys.Add(KV.Key);
                        }
                        EffectiveFields.Add(KV.Key, KV.Value);
                    }
                }

                for (uint32 Key : OrderedKeys)
                {
                    const FGdbFieldVal* FV = EffectiveFields.Find(Key);
                    if (!FV || (FV->Type != 6 && FV->Type != 7) || FV->Raw == 0u || FV->Raw == HashNullGdb) continue;
                    const uint32 BonusRec = ResolveAlias(FV->Raw);
                    if (BonusRec == 0u) continue;
                    const FString Caption = ReadTagBabel(BonusRec, HashShortNameTag);
                    if (!Caption.IsEmpty())
                    {
                        OutDetails.Bonuses.Add(Caption);
                    }
                }
                if (OutDetails.Bonuses.Num() > 0)
                {
                    OutDetails.bValid = true;
                }
            }
        }
    }

    return OutDetails.bValid;
}

bool FAlbionModHost::ResolveAbilityDetails(
    const FString& RowName,
    const FString& FallbackLabel,
    const int32* AbilityLevels15,
    const float* Wallet4,
    const float* SpellDamage6,
    FAlbionAbilityDetailsResult& OutDetails) const
{
    OutDetails = FAlbionAbilityDetailsResult{};
    if (!bGlobalsGdbLoaded || RowName.IsEmpty()) return false;

    constexpr uint32 HashParent  = 0x5F6317D5u;
    constexpr uint32 HashNullGdb = 0x811C9DC5u;

    auto ResolveAlias = [&](uint32 H) -> uint32
    {
        if (H == 0u || H == HashNullGdb) return 0u;
        if (GdbRecords.Contains(H)) return H;
        if (const uint32* Aliased = GdbAliases.Find(H)) return *Aliased;
        return H;
    };

    auto FindInherited = [&](uint32 StartHash, uint32 KeyHash, FGdbFieldVal& OutVal) -> bool
    {
        uint32 Cur = ResolveAlias(StartHash);
        for (int32 Depth = 0; Depth < 32 && Cur != 0u; ++Depth)
        {
            const TMap<uint32, FGdbFieldVal>* Rec = GdbRecords.Find(Cur);
            if (!Rec) break;
            if (const FGdbFieldVal* Found = Rec->Find(KeyHash))
            {
                OutVal = *Found;
                return true;
            }
            const FGdbFieldVal* Parent = Rec->Find(HashParent);
            if (!Parent || Parent->Raw == 0u || Parent->Raw == Cur) break;
            Cur = ResolveAlias(Parent->Raw);
        }
        return false;
    };

    auto TryLookupName = [&](const FString& Name, uint32& OutHash) -> bool
    {
        OutHash = ResolveAlias(Fnv1Exact(Name));
        return OutHash != 0u && GdbRecords.Contains(OutHash);
    };

    auto TryRef = [&](uint32 OwnerHash, const TCHAR* PropName, uint32& OutTarget) -> bool
    {
        OutTarget = 0u;
        FGdbFieldVal V;
        if (!FindInherited(OwnerHash, Fnv1Exact(PropName), V)) return false;
        if (V.Type != 6 && V.Type != 7) return false;
        const uint32 Target = ResolveAlias(V.Raw);
        if (Target == 0u || !GdbRecords.Contains(Target)) return false;
        OutTarget = Target;
        return true;
    };

    auto TryIntOrEnum = [&](uint32 OwnerHash, const TCHAR* PropName, int32& OutVal) -> bool
    {
        FGdbFieldVal V;
        if (!FindInherited(OwnerHash, Fnv1Exact(PropName), V)) return false;
        if (V.Type != 1 && V.Type != 5) return false;
        OutVal = static_cast<int32>(V.Raw);
        return true;
    };

    auto TryFloat = [&](uint32 OwnerHash, const TCHAR* PropName, float& OutVal) -> bool
    {
        FGdbFieldVal V;
        if (!FindInherited(OwnerHash, Fnv1Exact(PropName), V)) return false;
        if (V.Type == 3)
        {
            FMemory::Memcpy(&OutVal, &V.Raw, sizeof(float));
            return FMath::IsFinite(OutVal);
        }
        if (V.Type == 1)
        {
            OutVal = static_cast<float>(static_cast<int32>(V.Raw));
            return true;
        }
        return false;
    };

    auto ReadFloatOr0 = [&](uint32 OwnerHash, const TCHAR* PropName) -> float
    {
        float V = 0.0f;
        return TryFloat(OwnerHash, PropName, V) ? V : 0.0f;
    };

    auto ReadIntOr0 = [&](uint32 OwnerHash, const TCHAR* PropName) -> int32
    {
        int32 V = 0;
        return TryIntOrEnum(OwnerHash, PropName, V) ? V : 0;
    };

    auto ReadBool = [&](uint32 OwnerHash, const TCHAR* PropName) -> bool
    {
        FGdbFieldVal V;
        return FindInherited(OwnerHash, Fnv1Exact(PropName), V) && V.Raw != 0u;
    };

    auto ReadStr = [&](uint32 OwnerHash, const TCHAR* PropName) -> FString
    {
        FGdbFieldVal V;
        if (!FindInherited(OwnerHash, Fnv1Exact(PropName), V) || V.Raw == 0u || V.Raw == HashNullGdb) return FString();
        if (const FString* S = GdbNames.Find(V.Raw)) return *S;
        return FString();
    };

    auto BabelTag = [&](const FString& Tag) -> FString
    {
        if (Tag.IsEmpty()) return FString();
        FString Val;
        if (LookupSingleKey(Tag, Val)) return Val;
        return FString();
    };

    // Exact sub_823B0900: %.2f, strip trailing '0', if ends with '.' append '0' (2.50->"2.5", 3.00->"3.0", 1.25->"1.25")
    auto FormatStat = [](float V) -> FString
    {
        FString S = FString::Printf(TEXT("%.2f"), V);
        while (S.EndsWith(TEXT("0"))) S.LeftChopInline(1);
        if (S.EndsWith(TEXT("."))) S += TEXT("0");
        if (S == TEXT("-0.0") || S == TEXT("-0")) S = TEXT("0.0");
        return S;
    };

    auto TryLevelRec = [&](uint32 BaseHash, int32 LevelIdx, uint32& OutLevelHash) -> bool
    {
        OutLevelHash = 0u;
        if (LevelIdx < 1) return false;
        uint32 GroupHash = 0u;
        if (!TryRef(BaseHash, TEXT("AbilityGroupRecords"), GroupHash)) return false;
        const FString Key = FString::Printf(TEXT("Record%d"), LevelIdx);
        return TryRef(GroupHash, *Key, OutLevelHash);
    };

    // Resolve RowName -> BaseRecord hash (also maps common short/display names if guest passed non-Base name)
    FString BaseName = RowName;
    uint32 BaseHash = 0u;
    if (!TryLookupName(BaseName, BaseHash))
    {
        static const struct { const TCHAR* ShortOrLabel; const TCHAR* Base; } kFallbacks[] = {
            { TEXT("Brutal Styles"),    TEXT("AbilityHeavyWeaponsBase") },
            { TEXT("Physique"),         TEXT("AbilityPhysiqueBase") },
            { TEXT("Toughness"),        TEXT("AbilityToughnessBase") },
            { TEXT("Dextrous Styles"),  TEXT("AbilityRangedWeaponsBase") },
            { TEXT("Accuracy"),         TEXT("AbilityAccuracyBase") },
            { TEXT("Speed"),            TEXT("AbilitySpeedBase") },
            { TEXT("Shock"),            TEXT("AbilityLightningBase") },
            { TEXT("Inferno"),          TEXT("AbilityFireballBase") },
            { TEXT("Time Control"),     TEXT("AbilitySlowTimeBase") },
            { TEXT("Blades"),           TEXT("AbilitySwordsBase") },
            { TEXT("Vortex"),           TEXT("AbilityVortexBase") },
            { TEXT("Chaos"),            TEXT("AbilityChaosBase") },
            { TEXT("Force Push"),       TEXT("AbilityForcePushBase") },
            { TEXT("Raise Dead"),       TEXT("AbilityDeadRisingBase") },
        };
        for (const auto& E : kFallbacks)
        {
            if (RowName.Equals(E.ShortOrLabel, ESearchCase::IgnoreCase) ||
                FallbackLabel.Equals(E.ShortOrLabel, ESearchCase::IgnoreCase))
            {
                if (TryLookupName(E.Base, BaseHash))
                {
                    BaseName = E.Base;
                    break;
                }
            }
        }
    }
    if (BaseHash == 0u) return false;

    uint32 Level1Hash = BaseHash;
    TryLevelRec(BaseHash, 1, Level1Hash);

    int32 Type = 0;
    if (!TryIntOrEnum(Level1Hash, TEXT("Type"), Type) || Type <= 0)
    {
        if (!TryIntOrEnum(BaseHash, TEXT("Type"), Type) || Type <= 0)
        {
            return false;
        }
    }

    // Count AbilityGroupRecords Record1..RecordN (Engine_AbilityRecords.MaxLevel, sub_824E2D40)
    int32 MaxLevel = 0;
    {
        uint32 GroupHash = 0u;
        if (TryRef(BaseHash, TEXT("AbilityGroupRecords"), GroupHash))
        {
            for (int32 lv = 1; lv <= 16; ++lv)
            {
                uint32 Dummy = 0u;
                if (!TryRef(GroupHash, *FString::Printf(TEXT("Record%d"), lv), Dummy)) break;
                MaxLevel = lv;
            }
        }
    }

    const int32 Level = (AbilityLevels15 && Type >= 1 && Type <= 14) ? FMath::Max(0, AbilityLevels15[Type]) : 0;

    auto RecordNameForLevel = [&](int32 Lv) -> FString
    {
        if (!BaseName.EndsWith(TEXT("Base"), ESearchCase::CaseSensitive)) return FString();
        if (Lv <= 0) return BaseName;
        return BaseName.Left(BaseName.Len() - 4) + FString::Printf(TEXT("Level%d"), Lv);
    };

    const FString NextRecordName = RecordNameForLevel(Level + 1);
    uint32 NextRecordHash = 0u;
    const bool bNextRecordExists = !NextRecordName.IsEmpty() && TryLookupName(NextRecordName, NextRecordHash);
    const bool bMaxed = (MaxLevel > 0) ? (Level >= MaxLevel) : !bNextRecordExists;

    const int32 Offered = (MaxLevel > 0 && Level >= MaxLevel) ? MaxLevel : (Level + 1);
    uint32 OfferedHash = BaseHash;
    if (!TryLevelRec(BaseHash, Offered, OfferedHash) &&
        !(Level > 0 && TryLevelRec(BaseHash, Level, OfferedHash)) &&
        !TryLevelRec(BaseHash, 1, OfferedHash))
    {
        OfferedHash = BaseHash;
    }

    // Read NameTextTag & DescriptionTextTag from offered level record, falling back to base
    const FString LevelNameTag = ReadStr(OfferedHash, TEXT("NameTextTag"));
    const FString BaseNameTag  = ReadStr(BaseHash, TEXT("NameTextTag"));
    const FString LevelDescTag = ReadStr(OfferedHash, TEXT("DescriptionTextTag"));
    const FString BaseDescTag  = ReadStr(BaseHash, TEXT("DescriptionTextTag"));

    FString NameText = BabelTag(LevelNameTag);
    if (NameText.IsEmpty()) NameText = BabelTag(BaseNameTag);
    if (NameText.IsEmpty()) NameText = FallbackLabel;

    // Maxed Styles (Brutal / Dextrous): use the shipped "..._06" maxed description tag if present in book.babel
    // so a maximised Style does not contradict itself with "Next Ability: Brutal Style 4" (Engine_UiAbilitySource.cs:25).
    FString DescText;
    if (bMaxed && (Type == 1 || Type == 4) && LevelDescTag.Len() >= 2 && LevelDescTag.EndsWith(TEXT("04")))
    {
        const FString MaxedDescTag = LevelDescTag.Left(LevelDescTag.Len() - 1) + TEXT("6");
        DescText = BabelTag(MaxedDescTag);
    }
    if (DescText.IsEmpty()) DescText = BabelTag(LevelDescTag);
    if (DescText.IsEmpty()) DescText = BabelTag(BaseDescTag);

    const FString SuffixTag = bMaxed
        ? TEXT("GUI_SCREEN_ABILITIES_ABILITY_MAXIMISED")
        : FString::Printf(TEXT("GUI_SCREEN_ABILITIES_LEVEL_%d"), Level + 1);
    const FString Suffix = BabelTag(SuffixTag);

    OutDetails.bValid = true;
    OutDetails.Type = Type;
    OutDetails.Level = Level;
    OutDetails.MaxLevel = MaxLevel;
    OutDetails.bMaxed = bMaxed;
    OutDetails.BaseRecord = BaseName;
    OutDetails.Title = Suffix.IsEmpty() ? NameText : FString::Printf(TEXT("%s %s"), *NameText, *Suffix);

    // Tarot card texture: ImageFilePathAndName + ".tex" (Engine_UiAbilityPage.cs:859-884)
    FString ImgPath = ReadStr(Level1Hash, TEXT("ImageFilePathAndName"));
    if (ImgPath.IsEmpty()) ImgPath = ReadStr(BaseHash, TEXT("ImageFilePathAndName"));
    if (!ImgPath.IsEmpty())
    {
        ImgPath.ReplaceInline(TEXT("\\"), TEXT("/"));
        if (!ImgPath.EndsWith(TEXT(".tex"), ESearchCase::IgnoreCase))
        {
            ImgPath += TEXT(".tex");
        }
        OutDetails.TarotTexPath = ImgPath;
    }

    // Discipline & TotalXP (Engine_UiAbilityPage.cs:504-530)
    const int32 Discipline = (Type >= 1 && Type <= 3) ? 1 : (Type >= 4 && Type <= 6) ? 2 : (Type >= 7 && Type <= 14) ? 3 : 0;
    if (Discipline > 0 && Wallet4)
    {
        static const TCHAR* kTotalXpTags[4] = {
            TEXT(""),
            TEXT("GUI_SCREEN_ABILITIES_STRENGTH_TOTAL_XP"),
            TEXT("GUI_SCREEN_ABILITIES_SKILL_TOTAL_XP"),
            TEXT("GUI_SCREEN_ABILITIES_WILL_TOTAL_XP")
        };
        const FString Heading = BabelTag(kTotalXpTags[Discipline]);
        const int32 Total = static_cast<int32>(Wallet4[0]) + static_cast<int32>(Wallet4[Discipline]);
        OutDetails.TotalXp = Heading.IsEmpty() ? FString::FromInt(Total) : FString::Printf(TEXT("%s %d"), *Heading, Total);
    }

    // Experience orb highlight slides (Engine_UiAbilityPage.cs:928-1000): 3 = lit, 1 = plain; all 1 when maxed
    for (int32 p = 0; p < 4; ++p) OutDetails.OrbSlides[p] = 1;
    if (!bMaxed && Wallet4)
    {
        if (Discipline > 0 && Discipline < 4) OutDetails.OrbSlides[Discipline] = 3;
        if (static_cast<int32>(Wallet4[0]) > 0) OutDetails.OrbSlides[0] = 3;
    }

    // Stat fragment for Physical abilities (Types 2, 3, 5, 6)
    auto GetStatProp = [](int32 T) -> const TCHAR*
    {
        switch (T)
        {
            case 2: return TEXT("MeleeDamageMultiplier");
            case 3: return TEXT("MaxHealthModifier");
            case 5: return TEXT("RangedDamageMultiplier");
            case 6: return TEXT("MeleeAttackSpeedMultiplier");
            default: return nullptr;
        }
    };
    auto GetStatRowTag = [](int32 T) -> const TCHAR*
    {
        switch (T)
        {
            case 2: return TEXT("GUI_SPELLS_STATS_DAMAGE");
            case 3: return TEXT("GUI_SPELLS_STATS_LIFE");
            case 5: return TEXT("GUI_SPELLS_STATS_DAMAGE");
            case 6: return TEXT("GUI_SPELLS_STATS_SPEED");
            default: return nullptr;
        }
    };

    auto BuildStatFragment = [&]() -> FString
    {
        const TCHAR* Prop = GetStatProp(Type);
        float NextVal = 0.0f;
        if (!Prop || !bNextRecordExists || !TryFloat(NextRecordHash, Prop, NextVal)) return FString();
        if (Type == 3) // Toughness: delta in whole points
        {
            uint32 CurHash = BaseHash;
            const FString CurName = RecordNameForLevel(Level);
            if (!CurName.IsEmpty()) TryLookupName(CurName, CurHash);
            float CurVal = 0.0f;
            TryFloat(CurHash, Prop, CurVal);
            return FString::Printf(TEXT("+ %d"), static_cast<int32>(NextVal) - static_cast<int32>(CurVal));
        }
        const FString Num = FormatStat(NextVal);
        const FString Sign = BabelTag(TEXT("GUI_SCREEN_ABILITIES_TIMES_SIGN"));
        return Sign.IsEmpty() ? Num : FString::Printf(TEXT("%s %s"), *Sign, *Num);
    };

    const FString Fragment = bMaxed ? FString() : BuildStatFragment();
    DescText.ReplaceInline(TEXT("%1"), *Fragment, ESearchCase::CaseSensitive);
    OutDetails.Description = DescText;

    // Page 1 Target/TargetValue line under tarot card (Engine_UiAbilityPage.cs:466-496)
    if (Type == 1 || Type == 4)
    {
        const int32 ShownLv = FMath::Clamp(bMaxed ? Level : (Level + 1), 1, 4);
        const FString StyleTag = FString::Printf(TEXT("%s%d"),
            (Type == 1) ? TEXT("GUI_SCREEN_ABILITIES_LEVELS_BRUTAL_STYLES_0") : TEXT("GUI_SCREEN_ABILITIES_LEVELS_SKILL_STYLES_0"),
            ShownLv);
        OutDetails.Page1Target = BabelTag(StyleTag);
    }
    else if (!bMaxed)
    {
        const TCHAR* RowTag = GetStatRowTag(Type);
        const TCHAR* Prop = GetStatProp(Type);
        float NextVal = 0.0f;
        if (RowTag && Prop && bNextRecordExists && TryFloat(NextRecordHash, Prop, NextVal))
        {
            OutDetails.Page1Target = BabelTag(RowTag);
            OutDetails.Page1TargetValue = (Type == 3)
                ? FormatStat(static_cast<float>(static_cast<int32>(NextVal)))
                : FormatStat(NextVal);
        }
    }

    // Cost, Learn, and Discard labels (Engine_UiAbilityPage.cs:310-324)
    auto TryCostForLevel = [&](int32 TargetLv, int32& OutCost) -> bool
    {
        OutCost = 0;
        uint32 LvHash = 0u;
        if (TryLevelRec(BaseHash, TargetLv, LvHash) && TryIntOrEnum(LvHash, TEXT("ExperienceCost"), OutCost))
        {
            return true;
        }
        return TryIntOrEnum(BaseHash, TEXT("ExperienceCost"), OutCost);
    };

    int32 NextCost = 0;
    const bool bPriced = !bMaxed && TryCostForLevel(Level + 1, NextCost);
    if (bPriced)
    {
        FString LearnFmt = BabelTag(TEXT("GUI_SCREEN_ABILITIES_LEARN_WITH_PARAMETERS"));
        LearnFmt.ReplaceInline(TEXT("%1"), *FString::FromInt(Level + 1), ESearchCase::CaseSensitive);
        LearnFmt.ReplaceInline(TEXT("%2"), *FString::FromInt(NextCost), ESearchCase::CaseSensitive);
        OutDetails.LearnLabel = LearnFmt;

        FString CostFmt = BabelTag(TEXT("GUI_SCREEN_ABLITY_EXPERIENCE_COST"));
        CostFmt.ReplaceInline(TEXT("%1"), *FString::FromInt(NextCost), ESearchCase::CaseSensitive);
        OutDetails.AbilityCost = CostFmt;
    }
    else
    {
        OutDetails.LearnLabel = BabelTag(TEXT("GUI_SCREEN_ABILITIES_LEARN"));
    }

    int32 HeldCost = 0;
    const bool bHasRefund = (Level > 0) && TryCostForLevel(Level, HeldCost);
    if (bHasRefund)
    {
        FString DiscFmt = BabelTag(TEXT("GUI_SCREEN_ABILITIES_DISCARD_WITH_PARAMETERS"));
        DiscFmt.ReplaceInline(TEXT("%1"), *FString::FromInt(Level), ESearchCase::CaseSensitive);
        DiscFmt.ReplaceInline(TEXT("%2"), *FString::FromInt(HeldCost / 2), ESearchCase::CaseSensitive);
        OutDetails.UnlearnLabel = DiscFmt;
    }
    else
    {
        OutDetails.UnlearnLabel = BabelTag(TEXT("GUI_SCREEN_ABILITIES_DISCARD"));
    }

    // Page 2 Stats block (Engine_UiAbilityPage.cs:615-843) — hidden at level 5 or for Styles
    const bool bIsSpell = (Type >= 7 && Type <= 14);
    const bool bIsPhysical = (GetStatRowTag(Type) != nullptr);
    if (Level < 5 && (bIsSpell || bIsPhysical))
    {
        OutDetails.StatsHeading = BabelTag(bIsSpell ? TEXT("GUI_SPELLS_STATS_TARGETED_STATS") : TEXT("GUI_ABILITY_STATS"));
        if (bIsPhysical && !Fragment.IsEmpty())
        {
            OutDetails.TargetedStats.Add(TPair<FString, FString>(BabelTag(GetStatRowTag(Type)), Fragment));
        }
        else if (bIsSpell)
        {
            static const TCHAR* kSpellFamilies[8] = {
                TEXT("Lightning"), TEXT("Fireball"), TEXT("SlowTime"), TEXT("Swords"),
                TEXT("Vortex"), TEXT("Chaos"), TEXT("ForcePush"), TEXT("DeadRising")
            };
            const int32 Family = Type - 7;
            const float DmgMult = (SpellDamage6 && Level >= 0 && Level < 6 && SpellDamage6[Level] > 0.0f) ? SpellDamage6[Level] : 1.0f;
            const FString SecUnit = BabelTag(TEXT("GUI_SPELLS_STATS_SECONDS"));
            const FString MetUnit = BabelTag(TEXT("GUI_SPELLS_STATS_METRES"));

            auto WithUnit = [&](float V, const FString& U) -> FString
            {
                const FString N = FormatStat(V);
                return U.IsEmpty() ? N : FString::Printf(TEXT("%s %s"), *N, *U);
            };

            auto FillSpellHalf = [&](bool bArea, TArray<TPair<FString, FString>>& OutRows)
            {
                uint32 MagicRoot = 0u, SpellHash = 0u, HalfHash = 0u, PowerHash = 0u;
                if (!TryLookupName(TEXT("HeroMagicDef"), MagicRoot)) return;
                if (!TryRef(MagicRoot, kSpellFamilies[Family], SpellHash)) return;
                const FString HalfProp = FString(kSpellFamilies[Family]) + (bArea ? TEXT("Area") : TEXT("Targeted"));
                if (!TryRef(SpellHash, *HalfProp, HalfHash)) return;
                if (!TryRef(HalfHash, *FString::Printf(TEXT("Power%d"), Level), PowerHash)) return;

                auto AddRow = [&](const TCHAR* Tag, const FString& Val)
                {
                    OutRows.Add(TPair<FString, FString>(BabelTag(Tag), Val));
                };

                switch (Family)
                {
                    case 0: // Lightning
                        AddRow(TEXT("GUI_SPELLS_STATS_LIGHTNING_DURATION"), WithUnit(ReadFloatOr0(PowerHash, TEXT("ElectrifyDuration")), SecUnit));
                        AddRow(TEXT("GUI_SPELLS_STATS_DAMAGE"), FormatStat(ReadFloatOr0(PowerHash, TEXT("TotalDamage")) * DmgMult));
                        if (bArea) AddRow(TEXT("GUI_SPELLS_STATS_NUMBER_OF_TARGETS"), FString::FromInt(ReadIntOr0(PowerHash, TEXT("MaxNumVictimsToAffect"))));
                        break;
                    case 1: // Fireball
                        AddRow(TEXT("GUI_SPELLS_STATS_DAMAGE"), FormatStat((ReadFloatOr0(PowerHash, TEXT("CreatureDamage")) + ReadFloatOr0(PowerHash, TEXT("CreatureImpactDamage"))) * DmgMult));
                        break;
                    case 2: // SlowTime
                        if (bArea)
                        {
                            AddRow(TEXT("GUI_SPELLS_STATS_DURATION"), WithUnit(ReadFloatOr0(PowerHash, TEXT("Duration")), SecUnit));
                            break;
                        }
                        if (ReadFloatOr0(PowerHash, TEXT("DamageAmount")) > 0.0f)
                        {
                            AddRow(TEXT("GUI_SPELLS_STATS_DAMAGE"), FormatStat(ReadFloatOr0(PowerHash, TEXT("DamageAmount"))));
                        }
                        AddRow(TEXT("GUI_SPELLS_STATS_SLOWTIME_DISTANCE"), WithUnit(ReadFloatOr0(PowerHash, TEXT("MaxTargetTravelDistance")), MetUnit));
                        AddRow(TEXT("GUI_SPELLS_STATS_SLOWTIME_DAMAGE_MULTIPLIER"), FormatStat(ReadFloatOr0(PowerHash, TEXT("WeaponDamageMultiplier"))));
                        AddRow(TEXT("GUI_SPELLS_STATS_SLOWTIME_DAMAGE_DURATION"), WithUnit(ReadFloatOr0(PowerHash, TEXT("WeaponDamageDuration")), SecUnit));
                        if (ReadBool(PowerHash, TEXT("AppearBehindTarget")))
                        {
                            AddRow(TEXT("GUI_SPELLS_STATS_SLOWTIME_APPEAR"), FString());
                        }
                        if (static_cast<int32>(ReadFloatOr0(PowerHash, TEXT("TargetKnockdownKinetcisFactor"))) > 0)
                        {
                            AddRow(TEXT("GUI_SPELLS_STATS_SLOWTIME_KNOCKDOWN"), FormatStat(static_cast<float>(static_cast<int32>(ReadFloatOr0(PowerHash, TEXT("TargetKnockdownKinetcisFactor"))))));
                        }
                        AddRow(TEXT("GUI_SPELLS_STATS_STUN_TIME"), WithUnit(ReadFloatOr0(PowerHash, TEXT("TargetStunnedTime")), SecUnit));
                        break;
                    case 3: // Swords
                        AddRow(TEXT("GUI_SPELLS_STATS_BLADES_NUMBER"), FString::FromInt(ReadIntOr0(PowerHash, TEXT("NumSwords"))));
                        if (bArea) AddRow(TEXT("GUI_SPELLS_STATS_BLADES_DAMAGE_PER_SWORD"), FormatStat(ReadFloatOr0(PowerHash, TEXT("DamagePerSword")) * DmgMult));
                        else       AddRow(TEXT("GUI_SPELLS_STATS_TOTAL_DAMAGE"), FormatStat(ReadFloatOr0(PowerHash, TEXT("TotalDamage")) * DmgMult));
                        break;
                    case 4: // Vortex
                        AddRow(TEXT("GUI_SPELLS_STATS_DURATION"), WithUnit(ReadFloatOr0(PowerHash, TEXT("Duration")), SecUnit));
                        AddRow(TEXT("GUI_SPELLS_STATS_TOTAL_DAMAGE"), FormatStat(ReadFloatOr0(PowerHash, TEXT("TotalDamage")) * DmgMult));
                        AddRow(TEXT("GUI_SPELLS_STATS_NUMBER_OF_TARGETS"), FString::FromInt(ReadIntOr0(PowerHash, TEXT("MaxNumCreatures"))));
                        break;
                    case 5: // Chaos
                        AddRow(TEXT("GUI_SPELLS_STATS_DURATION"), WithUnit(ReadFloatOr0(PowerHash, TEXT("Duration")), SecUnit));
                        break;
                    case 6: // ForcePush
                        AddRow(TEXT("GUI_SPELLS_STATS_DAMAGE"), FormatStat(ReadFloatOr0(PowerHash, TEXT("DamageAmount")) * DmgMult));
                        AddRow(TEXT("GUI_SPELLS_STATS_FORCE_PUSH_COLLISION"), FormatStat(bArea ? ReadFloatOr0(PowerHash, TEXT("CollisionDamageAmount")) : (ReadFloatOr0(PowerHash, TEXT("CollisionDamageAmount")) * DmgMult)));
                        if (static_cast<int32>(ReadFloatOr0(PowerHash, TEXT("StunnedTime"))) > 0)
                        {
                            AddRow(TEXT("GUI_SPELLS_STATS_STUN_TIME"), FString::FromInt(static_cast<int32>(ReadFloatOr0(PowerHash, TEXT("StunnedTime")))));
                        }
                        break;
                    case 7: // DeadRising
                        AddRow(TEXT("GUI_SPELLS_STATS_DEAD_RISING_NUMBER"), FString::FromInt(ReadIntOr0(PowerHash, TEXT("NumToRise"))));
                        AddRow(TEXT("GUI_SPELLS_STATS_DURATION"), WithUnit(ReadFloatOr0(PowerHash, TEXT("Duration")), SecUnit));
                        if (ReadBool(PowerHash, bArea ? TEXT("InvulnerableNonFlourish") : TEXT("Invulnerable")))
                        {
                            AddRow(TEXT("GUI_SPELLS_STATS_DEAD_RISING_INVULNERABLE"), TEXT(" "));
                        }
                        if (ReadBool(PowerHash, bArea ? TEXT("Invulnerable") : TEXT("InvulnerableNonFlourish")))
                        {
                            AddRow(TEXT("GUI_SPELLS_STATS_DEAD_RISING_INVULNERABLE_FLOURISH"), TEXT(" "));
                        }
                        break;
                    default: break;
                }
            };

            FillSpellHalf(false, OutDetails.TargetedStats);
            FillSpellHalf(true, OutDetails.AreaStats);
        }
    }

    return true;
}

FString FAlbionModHost::ResolveHeroTitle(const FString& TitleHandleHex) const
{
    if (!bGlobalsGdbLoaded || TitleHandleHex.IsEmpty()) return FString();
    const uint32 RawHash = FParse::HexNumber(*TitleHandleHex);
    if (RawHash == 0u) return FString();

    constexpr uint32 HashParent  = 0x5F6317D5u;
    constexpr uint32 HashNullGdb = 0x811C9DC5u;
    auto ResolveAlias = [&](uint32 H) -> uint32
    {
        if (H == 0u || H == HashNullGdb) return 0u;
        if (GdbRecords.Contains(H)) return H;
        if (const uint32* Aliased = GdbAliases.Find(H)) return *Aliased;
        return H;
    };
    auto FindInherited = [&](uint32 StartHash, uint32 KeyHash, FGdbFieldVal& OutVal) -> bool
    {
        uint32 Cur = ResolveAlias(StartHash);
        for (int32 Depth = 0; Depth < 32 && Cur != 0u; ++Depth)
        {
            const TMap<uint32, FGdbFieldVal>* Rec = GdbRecords.Find(Cur);
            if (!Rec) break;
            if (const FGdbFieldVal* Found = Rec->Find(KeyHash)) { OutVal = *Found; return true; }
            const FGdbFieldVal* Parent = Rec->Find(HashParent);
            if (!Parent || Parent->Raw == 0u || Parent->Raw == Cur) break;
            Cur = ResolveAlias(Parent->Raw);
        }
        return false;
    };

    FGdbFieldVal CompVal;
    if (!FindInherited(RawHash, Fnv1Exact(TEXT("HeroTitleComponent")), CompVal) || (CompVal.Type != 6 && CompVal.Type != 7))
    {
        return FString();
    }
    FGdbFieldVal TagVal;
    if (!FindInherited(CompVal.Raw, Fnv1Exact(TEXT("TextTag")), TagVal) || TagVal.Raw == 0u) return FString();
    if (const FString* TagStr = GdbNames.Find(TagVal.Raw))
    {
        FString Val;
        if (LookupSingleKey(*TagStr, Val)) return Val;
    }
    return ResolveBabelHashRaw(TagVal.Raw);
}

FString FAlbionModHost::ResolveRenownRankLabel(int32 Renown) const
{
    if (!bGlobalsGdbLoaded) return FString();
    constexpr uint32 HashParent = 0x5F6317D5u;
    const uint32 RootHash = GdbRecords.Contains(Fnv1Exact(TEXT("RegionRenownBands")))
        ? Fnv1Exact(TEXT("RegionRenownBands"))
        : (GdbAliases.Contains(Fnv1Exact(TEXT("RegionRenownBands"))) ? GdbAliases[Fnv1Exact(TEXT("RegionRenownBands"))] : 0u);
    if (RootHash == 0u) return FString();

    TArray<float> Bands;
    uint32 Cur = RootHash;
    TSet<uint32> SeenKeys;
    for (int32 Depth = 0; Depth < 16 && Cur != 0u; ++Depth)
    {
        const TMap<uint32, FGdbFieldVal>* Rec = GdbRecords.Find(Cur);
        if (!Rec) break;
        for (const TPair<uint32, FGdbFieldVal>& KV : *Rec)
        {
            if (KV.Key == HashParent || SeenKeys.Contains(KV.Key)) continue;
            SeenKeys.Add(KV.Key);
            if (KV.Value.Type == 3)
            {
                float F = 0.0f;
                FMemory::Memcpy(&F, &KV.Value.Raw, sizeof(float));
                if (FMath::IsFinite(F)) Bands.Add(F);
            }
            else if (KV.Value.Type == 1)
            {
                Bands.Add(static_cast<float>(static_cast<int32>(KV.Value.Raw)));
            }
        }
        const FGdbFieldVal* Parent = Rec->Find(HashParent);
        if (!Parent || Parent->Raw == 0u || Parent->Raw == Cur) break;
        Cur = GdbRecords.Contains(Parent->Raw) ? Parent->Raw : (GdbAliases.Contains(Parent->Raw) ? GdbAliases[Parent->Raw] : 0u);
    }
    if (Bands.Num() == 0) return FString();
    Bands.Sort();
    int32 Idx = 0;
    for (float B : Bands)
    {
        if (static_cast<float>(Renown) > B) ++Idx;
    }
    if (Idx >= Bands.Num()) return FString();
    FString Out;
    LookupSingleKey(FString::Printf(TEXT("GUI_SCREEN_PERSONALITY_RENOWN_LEVEL_%d"), Idx), Out);
    return Out;
}

bool FAlbionModHost::ResolveLogbookExpressionDetails(
    uint32 RecordHash,
    const FString& FallbackName,
    const FString& FallbackLabel,
    FAlbionExpressionDetailsResult& OutDetails) const
{
    OutDetails = FAlbionExpressionDetailsResult{};
    if (!bGlobalsGdbLoaded) return false;

    constexpr uint32 HashParent  = 0x5F6317D5u;
    constexpr uint32 HashNullGdb = 0x811C9DC5u;
    auto ResolveAlias = [&](uint32 H) -> uint32
    {
        if (H == 0u || H == HashNullGdb) return 0u;
        if (GdbRecords.Contains(H)) return H;
        if (const uint32* Aliased = GdbAliases.Find(H)) return *Aliased;
        return H;
    };
    auto FindInherited = [&](uint32 StartHash, uint32 KeyHash, FGdbFieldVal& OutVal) -> bool
    {
        uint32 Cur = ResolveAlias(StartHash);
        for (int32 Depth = 0; Depth < 32 && Cur != 0u; ++Depth)
        {
            const TMap<uint32, FGdbFieldVal>* Rec = GdbRecords.Find(Cur);
            if (!Rec) break;
            if (const FGdbFieldVal* Found = Rec->Find(KeyHash)) { OutVal = *Found; return true; }
            const FGdbFieldVal* Parent = Rec->Find(HashParent);
            if (!Parent || Parent->Raw == 0u || Parent->Raw == Cur) break;
            Cur = ResolveAlias(Parent->Raw);
        }
        return false;
    };
    auto ReadStr = [&](uint32 OwnerHash, const TCHAR* Prop) -> FString
    {
        FGdbFieldVal V;
        if (!FindInherited(OwnerHash, Fnv1Exact(Prop), V) || V.Raw == 0u || V.Raw == HashNullGdb) return FString();
        if (const FString* S = GdbNames.Find(V.Raw)) return *S;
        return FString();
    };
    auto BabelTag = [&](const FString& Tag) -> FString
    {
        if (Tag.IsEmpty()) return FString();
        FString Val;
        if (LookupSingleKey(Tag, Val)) return Val;
        return FString();
    };

    uint32 RecHash = ResolveAlias(RecordHash);
    if ((RecHash == 0u || !GdbRecords.Contains(RecHash)) && !FallbackName.IsEmpty())
    {
        RecHash = ResolveAlias(Fnv1Exact(FallbackName));
    }
    if (RecHash == 0u || !GdbRecords.Contains(RecHash)) return false;

    OutDetails.bValid = true;
    OutDetails.Title = BabelTag(ReadStr(RecHash, TEXT("NameTag")));
    if (OutDetails.Title.IsEmpty()) OutDetails.Title = FallbackLabel;
    OutDetails.Description = BabelTag(ReadStr(RecHash, TEXT("ExpressionDescriptionTextTag")));

    FString Icon = ReadStr(RecHash, TEXT("IconGraphic"));
    if (!Icon.IsEmpty())
    {
        Icon.ReplaceInline(TEXT("\\"), TEXT("/"));
        int32 DotIdx = INDEX_NONE;
        if (Icon.FindLastChar(TEXT('.'), DotIdx) && DotIdx > 0) Icon = Icon.Left(DotIdx);
        OutDetails.IconTexPath = Icon + TEXT(".tex");
    }

    FGdbFieldVal EffLink;
    if (FindInherited(RecHash, Fnv1Exact(TEXT("Effects")), EffLink) && (EffLink.Type == 6 || EffLink.Type == 7))
    {
        const uint32 CompHash = ResolveAlias(EffLink.Raw);
        if (CompHash != 0u && GdbRecords.Contains(CompHash))
        {
            static const struct { const TCHAR* Field; const TCHAR* Tag; } kOpinionFields[21] = {
                { TEXT("Attractiveness"), TEXT("GUI_SCREEN_APPEARANCE_ATTRACTIVENESS") },
                { TEXT("Poshness"),       TEXT("GUI_SCREEN_APPEARANCE_POSHNESS") },
                { TEXT("Friendliness"),   TEXT("GUI_SCREEN_APPEARANCE_FRIENDLINESS") },
                { TEXT("Politeness"),     TEXT("GUI_SCREEN_APPEARANCE_POLITENESS") },
                { TEXT("Ridiculousness"), TEXT("GUI_SCREEN_APPEARANCE_RIDICULOUSNESS") },
                { TEXT("Entertainment"),  TEXT("GUI_SCREEN_APPEARANCE_ENTERTAINMENT") },
                { TEXT("Romance"),        TEXT("GUI_SCREEN_APPEARANCE_ROMANCE") },
                { TEXT("Extroversion"),   TEXT("GUI_SCREEN_APPEARANCE_EXTROVERSION") },
                { TEXT("Morality"),       TEXT("GUI_SCREEN_APPEARANCE_MORALITY") },
                { TEXT("Scariness"),      TEXT("GUI_SCREEN_APPEARANCE_SCARINESS") },
                { TEXT("Crudeness"),      TEXT("GUI_SCREEN_APPEARANCE_CRUDENESS") },
                { TEXT("Raunchiness"),    TEXT("GUI_SCREEN_APPEARANCE_RAUNCHINESS") },
                { TEXT("Purity"),         TEXT("GUI_SCREEN_APPEARANCE_PURITY") },
                { TEXT("Funny"),          TEXT("GUI_SCREEN_APPEARANCE_FUNNY") },
                { TEXT("Aggressiveness"), TEXT("GUI_SCREEN_APPEARANCE_AGGRESSIVENESS") },
                { TEXT("Childishness"),   TEXT("GUI_SCREEN_APPEARANCE_CHILDISHNESS") },
                { TEXT("MoralityGood"),   TEXT("GUI_SCREEN_APPEARANCE_MORALITYGOOD") },
                { TEXT("MoralityEvil"),   TEXT("GUI_SCREEN_APPEARANCE_MORALITYEVIL") },
                { TEXT("Rudeness"),       TEXT("GUI_SCREEN_APPEARANCE_RUDENESS") },
                { TEXT("Ugliness"),       TEXT("GUI_SCREEN_APPEARANCE_UGLINESS") },
                { TEXT("Transvestism"),   TEXT("GUI_SCREEN_APPEARANCE_TRANSVESTISM") },
            };
            for (const auto& F : kOpinionFields)
            {
                FGdbFieldVal FV;
                if (FindInherited(CompHash, Fnv1Exact(F.Field), FV) && FV.Type == 3)
                {
                    float Val = 0.0f;
                    FMemory::Memcpy(&Val, &FV.Raw, sizeof(float));
                    if (FMath::IsFinite(Val) && Val != 0.0f)
                    {
                        OutDetails.Effects.Add(TPair<FString, FString>(
                            BabelTag(F.Tag),
                            FString::Printf(TEXT("%d%%"), static_cast<int32>(Val * 100.0f))));
                        if (OutDetails.Effects.Num() >= 4) break;
                    }
                }
            }
        }
    }
    return true;
}

bool FAlbionModHost::ResolveCompletedQuestDetails(
    uint32 QuestRecordHash,
    int32 Money,
    int32 Renown,
    const FString& ConclusionTag,
    FString& OutTitle,
    FString& OutDescription,
    int32& OutPriority) const
{
    OutTitle.Reset();
    OutDescription.Reset();
    OutPriority = 0;
    if (!bGlobalsGdbLoaded || QuestRecordHash == 0u) return false;

    constexpr uint32 HashParent  = 0x5F6317D5u;
    constexpr uint32 HashNullGdb = 0x811C9DC5u;
    auto ResolveAlias = [&](uint32 H) -> uint32
    {
        if (H == 0u || H == HashNullGdb) return 0u;
        if (GdbRecords.Contains(H)) return H;
        if (const uint32* Aliased = GdbAliases.Find(H)) return *Aliased;
        return H;
    };
    auto FindInherited = [&](uint32 StartHash, uint32 KeyHash, FGdbFieldVal& OutVal) -> bool
    {
        uint32 Cur = ResolveAlias(StartHash);
        for (int32 Depth = 0; Depth < 32 && Cur != 0u; ++Depth)
        {
            const TMap<uint32, FGdbFieldVal>* Rec = GdbRecords.Find(Cur);
            if (!Rec) break;
            if (const FGdbFieldVal* Found = Rec->Find(KeyHash)) { OutVal = *Found; return true; }
            const FGdbFieldVal* Parent = Rec->Find(HashParent);
            if (!Parent || Parent->Raw == 0u || Parent->Raw == Cur) break;
            Cur = ResolveAlias(Parent->Raw);
        }
        return false;
    };
    auto BabelTag = [&](const FString& Tag) -> FString
    {
        if (Tag.IsEmpty()) return FString();
        FString Val;
        if (LookupSingleKey(Tag, Val)) return Val;
        return FString();
    };
    auto ReadTagBabel = [&](uint32 Owner, const TCHAR* Prop) -> FString
    {
        FGdbFieldVal V;
        if (!FindInherited(Owner, Fnv1Exact(Prop), V) || V.Raw == 0u || V.Raw == HashNullGdb) return FString();
        if (const FString* S = GdbNames.Find(V.Raw)) return BabelTag(*S);
        return ResolveBabelHashRaw(V.Raw);
    };

    const uint32 QHash = ResolveAlias(QuestRecordHash);
    if (QHash == 0u || !GdbRecords.Contains(QHash)) return false;

    FGdbFieldVal PrioVal;
    if (FindInherited(QHash, Fnv1Exact(TEXT("DisplayPriority")), PrioVal) && PrioVal.Type == 1)
    {
        OutPriority = static_cast<int32>(PrioVal.Raw);
    }
    OutTitle = ReadTagBabel(QHash, TEXT("NameTag"));

    TArray<FString> RewardItems;
    FGdbFieldVal RewardsRef;
    if (FindInherited(QHash, Fnv1Exact(TEXT("RewardItems")), RewardsRef) && (RewardsRef.Type == 6 || RewardsRef.Type == 7))
    {
        const uint32 RHash = ResolveAlias(RewardsRef.Raw);
        if (const TMap<uint32, FGdbFieldVal>* Rec = GdbRecords.Find(RHash))
        {
            for (const TPair<uint32, FGdbFieldVal>& KV : *Rec)
            {
                if (KV.Key == HashParent || KV.Value.Raw == 0u) continue;
                const uint32 ItemHash = ResolveAlias(KV.Value.Raw);
                FGdbFieldVal InvRef;
                if (FindInherited(ItemHash, Fnv1Exact(TEXT("InventoryItemComponent")), InvRef) && (InvRef.Type == 6 || InvRef.Type == 7))
                {
                    const FString ItemName = ReadTagBabel(InvRef.Raw, TEXT("NameTag"));
                    if (!ItemName.IsEmpty()) RewardItems.Add(ItemName);
                }
            }
        }
    }

    FString Body;
    if (RewardItems.Num() > 0 || Money > 0 || Renown > 0)
    {
        Body += FString::Printf(TEXT("<s1>%s</s1><br>"), *BabelTag(TEXT("GUI_SCREEN_WORLD_MAP_QUESTS_PAGE_REWARDS")));
        if (RewardItems.Num() > 0)
        {
            for (const FString& N : RewardItems) Body += FString::Printf(TEXT("<bullet.img> %s<br>"), *N);
            Body += TEXT("<br>");
        }
        if (Money > 0)
        {
            Body += FString::Printf(TEXT("<gold_img> %s %d<br><br>"), *BabelTag(TEXT("GUI_SCREEN_WORLD_MAP_QUESTS_PAGE_MONEY")), Money);
        }
        if (Renown > 0)
        {
            Body += FString::Printf(TEXT("<bullet.img> %s %d<br><br>"), *BabelTag(TEXT("GUI_SCREEN_WORLD_MAP_QUESTS_PAGE_RENOWN")), Renown);
        }
    }
    Body += FString::Printf(TEXT("<s1>%s</s1><br>%s<br><br>"),
        *BabelTag(TEXT("GUI_SCREEN_WORLD_MAP_QUESTS_PAGE_DESCRIPTION")),
        *ReadTagBabel(QHash, TEXT("DescriptionTag")));
    if (!ConclusionTag.IsEmpty())
    {
        Body += FString::Printf(TEXT("<s1>%s</s1><br>%s<br><br>"),
            *BabelTag(TEXT("GUI_SCREEN_LOGBOOK_COMPLETED_QUESTS_CONCLUSION")),
            *BabelTag(ConclusionTag));
    }
    OutDescription = Body;
    return true;
}
