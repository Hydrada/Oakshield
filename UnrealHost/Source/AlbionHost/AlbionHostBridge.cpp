#include "AlbionHostBridge.h"
#include "AlbionBnkFileSystem.h"
#include "AlbionModHost.h"
#include "HAL/CriticalSection.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include <string_view>

#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
#include <libloaderapi.h>
#include "Windows/HideWindowsPlatformTypes.h"
#endif

DEFINE_LOG_CATEGORY(LogAlbionHost);

namespace
{
    FCriticalSection GAssetCallbackLock;
    TSharedPtr<FAlbionBnkFileSystem> GAssetCallbackFs;
    FCriticalSection GModTextCallbackLock;
    TSharedPtr<FAlbionModHost> GModTextCallbackHost;
    TAtomic<int32> GWillLaunchOverride{-1};

    int32 WillChargeVerdict(int32 Kind, const uint8* Fields, SIZE_T Length, uint8* Out, SIZE_T Capacity)
    {
        const int32 Override = GWillLaunchOverride.Load();
        if (Override < 0 || !Fields || !Out || Capacity < 9) return 0;
        const std::string_view Event(reinterpret_cast<const char*>(Fields), Length);
        if (Event.find(",player=1,") == std::string_view::npos) return 0;

        if (Kind == 17) // spell_launch
        {
            FMemory::Memcpy(Out, "type=", 5);
            Out[5] = static_cast<uint8>('0' + (Override & 7));
            Out[6] = 0;
            return 6;
        }
        if (Kind == 16) // spell_charge_level
        {
            const SIZE_T LevelPos = Event.find(",level=");
            const char MaxLevel = static_cast<char>('0' + (Override >> 3));
            if (LevelPos != std::string_view::npos && LevelPos + 7 < Event.size() && Event[LevelPos + 7] > MaxLevel)
            {
                FMemory::Memcpy(Out, "level=", 6);
                Out[6] = static_cast<uint8>(MaxLevel);
                Out[7] = 0;
                return 7;
            }
        }
        return 0;
    }

    int32 GuestModTextLookupCallback(const char* Text, uint32 Length, char* Buffer, uint32 Capacity)
    {
        if (!Text || !Buffer || Capacity == 0u)
        {
            return -1;
        }
        TSharedPtr<FAlbionModHost> Host;
        {
            FScopeLock Lock(&GModTextCallbackLock);
            Host = GModTextCallbackHost;
        }
        if (!Host.IsValid())
        {
            return -1;
        }
        const uint32 SafeLen = FMath::Min(Length, 4096u);
        FUTF8ToTCHAR Conv(Text, static_cast<int32>(SafeLen));
        const FString Asked(Conv.Length(), Conv.Get());
        const FString Resolved = Host->ResolveText(Asked);
        FTCHARToUTF8 Utf8(*Resolved);
        int32 Written = FMath::Min<int32>(Utf8.Length(), static_cast<int32>(Capacity - 1u));
        const uint8* SrcBytes = reinterpret_cast<const uint8*>(Utf8.Get());
        // Never split a UTF-8 multi-byte sequence
        while (Written > 0 && Written < Utf8.Length() && (SrcBytes[Written] & 0xC0u) == 0x80u)
        {
            --Written;
        }
        if (Written > 0)
        {
            FMemory::Memcpy(Buffer, SrcBytes, Written);
        }
        Buffer[Written] = '\0';
        return Written;
    }

    int32 GuestAssetReaderCallback(const char* Path, uint8* Buffer, uint32 Capacity, uint32* OutSize)
    {
        if (OutSize)
        {
            *OutSize = 0;
        }
        if (!Path || !Path[0])
        {
            return 0;
        }

        TSharedPtr<FAlbionBnkFileSystem> Fs;
        {
            FScopeLock Lock(&GAssetCallbackLock);
            Fs = GAssetCallbackFs;
        }
        if (!Fs.IsValid() || !Fs->IsMounted())
        {
            return 0;
        }

        const FString VirtualPath(UTF8_TO_TCHAR(Path));
        if (!Buffer || Capacity == 0u)
        {
            const int64 Size = Fs->GetFileSize(VirtualPath);
            if (Size < 0)
            {
                return 0;
            }
            if (OutSize)
            {
                *OutSize = static_cast<uint32>(FMath::Min<int64>(Size, static_cast<int64>(MAX_uint32)));
            }
            return 1;
        }

        const int32 Written = Fs->ReadFileInto(
            VirtualPath,
            Buffer,
            static_cast<int32>(FMath::Min<uint32>(Capacity, static_cast<uint32>(MAX_int32))));
        if (Written < 0)
        {
            return 0;
        }
        if (OutSize)
        {
            *OutSize = static_cast<uint32>(Written);
        }
        return 1;
    }

    int32 GuestAssetOverrideCallback(const char* Path, size_t Length)
    {
        // Isolated host runs vanilla read-only game data with zero mod overlays.
        (void)Path;
        (void)Length;
        return 0;
    }

    uint32 GuestAssetNameResolverCallback(uint32 Hash, char* Buffer, uint32 Capacity)
    {
        if (!Buffer || Capacity == 0u)
        {
            return 0u;
        }

        TSharedPtr<FAlbionBnkFileSystem> Fs;
        {
            FScopeLock Lock(&GAssetCallbackLock);
            Fs = GAssetCallbackFs;
        }
        if (!Fs.IsValid() || !Fs->IsMounted())
        {
            return 0u;
        }

        FString VirtualPath;
        if (!Fs->ResolveHash(Hash, VirtualPath) || VirtualPath.IsEmpty())
        {
            return 0u;
        }

        FTCHARToUTF8 Utf8(*VirtualPath);
        const uint32 Len = static_cast<uint32>(Utf8.Length());
        if (Len == 0u || Len >= Capacity)
        {
            return 0u;
        }

        FMemory::Memcpy(Buffer, Utf8.Get(), Len);
        Buffer[Len] = '\0';
        return Len;
    }
    FString NormalizeComparePath(const FString& InPath)
    {
        FString Full = FPaths::ConvertRelativePathToFull(InPath);
        FPaths::NormalizeDirectoryName(Full);
        Full.ReplaceInline(TEXT("\\"), TEXT("/"));
        while (Full.EndsWith(TEXT("/")))
        {
            Full.LeftChopInline(1);
        }
        return Full.ToLower();
    }

    FString DecodeUtf8CString(const TArray<char>& Buf)
    {
        int32 Len = 0;
        while (Len < Buf.Num() && Buf[Len] != '\0')
        {
            ++Len;
        }
        if (Len == 0)
        {
            return FString();
        }
        FUTF8ToTCHAR Conv(Buf.GetData(), Len);
        return FString(Conv.Length(), Conv.Get());
    }

    FString ToTomlPath(const FString& InPath)
    {
        FString Out = FPaths::ConvertRelativePathToFull(InPath);
        Out.ReplaceInline(TEXT("\\"), TEXT("/"));
        return Out;
    }

    template <typename T>
    T LoadSymbol(void* Module, const TCHAR* Name)
    {
        return Module ? reinterpret_cast<T>(FPlatformProcess::GetDllExport(Module, Name)) : nullptr;
    }
}

FAlbionHostBridge& FAlbionHostBridge::Get()
{
    static FAlbionHostBridge Instance;
    return Instance;
}

FAlbionHostBridge::~FAlbionHostBridge()
{
    if (bGuestInitialized)
    {
        FString Msg;
        ShutdownGuest(Msg);
    }
    UnloadLibraries();
}

bool FAlbionHostBridge::IsPathUnderRoot(const FString& CandidatePath, const FString& RootPath)
{
    const FString NormCand = NormalizeComparePath(CandidatePath);
    const FString NormRoot = NormalizeComparePath(RootPath);
    if (NormCand.IsEmpty() || NormRoot.IsEmpty())
    {
        return false;
    }
    return NormCand == NormRoot || NormCand.StartsWith(NormRoot + TEXT("/"));
}

bool FAlbionHostBridge::BuildIsolationConfig(
    const FString& InstallRootIn,
    const FString& IsolatedRootIn,
    FAlbionIsolationConfig& OutConfig,
    FString& OutError)
{
    OutConfig = FAlbionIsolationConfig{};

    FString Install = InstallRootIn;
    if (Install.IsEmpty())
    {
        // No -Install= on the command line: fall back to the OAKSHIELD_INSTALL environment variable.
        Install = FPlatformMisc::GetEnvironmentVariable(TEXT("OAKSHIELD_INSTALL")).TrimStartAndEnd();
    }
    if (Install.IsEmpty())
    {
        OutError = TEXT("No Fable 2: Return to Albion installation given. Pass -Install=<installation folder> "
                        "or set the OAKSHIELD_INSTALL environment variable.");
        return false;
    }
    Install = FPaths::ConvertRelativePathToFull(Install);
    FPaths::NormalizeDirectoryName(Install);

    FString Iso = IsolatedRootIn;
    if (Iso.IsEmpty())
    {
        Iso = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("AlbionIsolated"), TEXT("Fable2"));
    }
    Iso = FPaths::ConvertRelativePathToFull(Iso);
    FPaths::NormalizeDirectoryName(Iso);

    if (IsPathUnderRoot(Iso, Install))
    {
        OutError = FString::Printf(
            TEXT("Refusing unsafe isolation root '%s' inside game install root '%s'."),
            *Iso, *Install);
        return false;
    }

    OutConfig.InstallRoot = Install;
    OutConfig.CommonBinDir = FPaths::Combine(Install, TEXT("bin"));
    OutConfig.TitleBinDir = FPaths::Combine(OutConfig.CommonBinDir, TEXT("Fable2"));
    OutConfig.GameDirectory = FPaths::Combine(Install, TEXT("assets"), TEXT("Fable2"), TEXT("game"));
    OutConfig.BridgeDllPath = FPaths::Combine(OutConfig.TitleBinDir, TEXT("refii_hostbridge.dll"));
    OutConfig.GeneratedDllPath = FPaths::Combine(OutConfig.TitleBinDir, TEXT("refii_generated.dll"));
    OutConfig.DefaultXexPath = FPaths::Combine(OutConfig.GameDirectory, TEXT("default.xex"));

    OutConfig.IsolatedRoot = Iso;
    OutConfig.IsolatedConfigPath = FPaths::Combine(Iso, TEXT("Config"), TEXT("refii.toml"));
    OutConfig.IsolatedSaveRoot = FPaths::Combine(Iso, TEXT("Saves"), TEXT("Default"));
    OutConfig.IsolatedCacheRoot = FPaths::Combine(Iso, TEXT("Cache"));
    OutConfig.IsolatedLogDir = FPaths::Combine(Iso, TEXT("Logs"), TEXT("Fable2"));

    IPlatformFile& Files = FPlatformFileManager::Get().GetPlatformFile();
    for (const FString& Required : { OutConfig.BridgeDllPath, OutConfig.GeneratedDllPath, OutConfig.DefaultXexPath })
    {
        if (!Files.FileExists(*Required))
        {
            OutError = FString::Printf(TEXT("Missing required Fable II file: %s"), *Required);
            return false;
        }
    }

    return true;
}

bool FAlbionHostBridge::PrepareIsolatedDirectoriesAndConfig(
    const FAlbionIsolationConfig& Config,
    FString& OutError)
{
    if (IsPathUnderRoot(Config.IsolatedRoot, Config.InstallRoot) ||
        IsPathUnderRoot(Config.IsolatedSaveRoot, Config.InstallRoot) ||
        IsPathUnderRoot(Config.IsolatedConfigPath, Config.InstallRoot) ||
        IsPathUnderRoot(Config.IsolatedLogDir, Config.InstallRoot))
    {
        OutError = TEXT("Isolation guard rejected path pointing into install root.");
        return false;
    }

    IPlatformFile& Files = FPlatformFileManager::Get().GetPlatformFile();
    const TArray<FString> Dirs = {
        Config.IsolatedRoot,
        FPaths::GetPath(Config.IsolatedConfigPath),
        Config.IsolatedSaveRoot,
        FPaths::Combine(Config.IsolatedSaveRoot, TEXT("Fable 2"), TEXT("00000001")),
        FPaths::Combine(Config.IsolatedSaveRoot, TEXT("Fable 2"), TEXT("Headers"), TEXT("00000001")),
        FPaths::Combine(Config.IsolatedSaveRoot, TEXT("Fable 2"), TEXT("profile")),
        FPaths::Combine(Config.IsolatedSaveRoot, TEXT("rexnet")),
        Config.IsolatedCacheRoot,
        Config.IsolatedLogDir,
    };

    for (const FString& Dir : Dirs)
    {
        if (!Files.CreateDirectoryTree(*Dir))
        {
            OutError = FString::Printf(TEXT("Failed to create isolated directory: %s"), *Dir);
            return false;
        }
    }

    const FString AssetsRootToml = ToTomlPath(FPaths::Combine(Config.InstallRoot, TEXT("assets")));
    const FString SaveRootToml = ToTomlPath(Config.IsolatedSaveRoot);
    const FString CacheRootToml = ToTomlPath(Config.IsolatedCacheRoot);

    FString ConfigContent;
    ConfigContent += TEXT("# Isolated UnrealHost Fable II runtime configuration.\n");
    ConfigContent += TEXT("# Keeps saves, cache, logs, and config strictly separate from the primary install.\n\n");
    ConfigContent += TEXT("log_level = \"info\"\n");
    ConfigContent += TEXT("log_file = \"\"\n");
    ConfigContent += TEXT("log_verbose = false\n");
    ConfigContent += TEXT("log_noisy = false\n");
    ConfigContent += TEXT("log_max_file_size_mb = 5\n");
    ConfigContent += TEXT("log_max_files = 10\n\n");
    ConfigContent += FString::Printf(TEXT("game_data_root = \"%s\"\n"), *AssetsRootToml);
    ConfigContent += FString::Printf(TEXT("user_data_root = \"%s\"\n"), *SaveRootToml);
    ConfigContent += TEXT("update_data_root = \"\"\n");
    ConfigContent += FString::Printf(TEXT("cache_path = \"%s\"\n\n"), *CacheRootToml);
    ConfigContent += TEXT("allow_game_relative_writes = false\n");
    ConfigContent += TEXT("headless = false\n");
    ConfigContent += TEXT("ignore_thread_priorities = true\n");
    ConfigContent += TEXT("ignore_thread_affinities = true\n");
    ConfigContent += TEXT("user_language = 1\n");
    ConfigContent += TEXT("user_country = 103\n");
    ConfigContent += FString::Printf(TEXT("rexnet = %s\n"), Config.bDisableRexNet ? TEXT("false") : TEXT("true"));
    ConfigContent += TEXT("rexnet_bootstrap = \"none\"\n");
    ConfigContent += TEXT("protect_zero = true\n");
    ConfigContent += TEXT("writable_executable_memory = true\n");
    ConfigContent += TEXT("rexcrt_heap_size_mb = 256\n");

    if (!FFileHelper::SaveStringToFile(ConfigContent, *Config.IsolatedConfigPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
    {
        OutError = FString::Printf(TEXT("Failed to write isolated config: %s"), *Config.IsolatedConfigPath);
        return false;
    }

    return true;
}

bool FAlbionHostBridge::LoadLibraries(const FAlbionIsolationConfig& Config, FString& OutError)
{
    if (BridgeHandle != nullptr)
    {
        return RawAbiVersion == ExpectedAbiVersion;
    }

#if PLATFORM_WINDOWS
    // Add DLL search directories so transitive DLLs from bin/ and bin/Fable2/ resolve cleanly
    // when refii_hostbridge.dll and refii_generated.dll load.
    ::SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | LOAD_LIBRARY_SEARCH_USER_DIRS);
    ::AddDllDirectory(*Config.CommonBinDir);
    ::AddDllDirectory(*Config.TitleBinDir);
#endif

    FPlatformProcess::PushDllDirectory(*Config.CommonBinDir);
    FPlatformProcess::PushDllDirectory(*Config.TitleBinDir);
    BridgeHandle = FPlatformProcess::GetDllHandle(*Config.BridgeDllPath);
    const FString RuntimePath = FPaths::Combine(Config.CommonBinDir, TEXT("refii_runtime.dll"));
    RuntimeHandle = FPlatformProcess::GetDllHandle(*RuntimePath);
    const FString BinkPath = FPaths::Combine(Config.CommonBinDir, TEXT("refii_binkdecode.dll"));
    BinkHandle = FPlatformProcess::GetDllHandle(*BinkPath);
    FPlatformProcess::PopDllDirectory(*Config.TitleBinDir);
    FPlatformProcess::PopDllDirectory(*Config.CommonBinDir);

    if (!BridgeHandle)
    {
        OutError = FString::Printf(TEXT("Could not load %s and its dependencies."), *Config.BridgeDllPath);
        return false;
    }

    FnAbiVersion            = LoadSymbol<decltype(FnAbiVersion)>(BridgeHandle, TEXT("RefiiHostBridgeAbiVersion"));
    FnProbeGuestMemory      = LoadSymbol<decltype(FnProbeGuestMemory)>(BridgeHandle, TEXT("RefiiHostProbeGuestMemory"));
    FnStart                 = LoadSymbol<decltype(FnStart)>(BridgeHandle, TEXT("RefiiHostStart"));
    FnInitialize            = LoadSymbol<decltype(FnInitialize)>(BridgeHandle, TEXT("RefiiHostInitialize"));
    FnStep                  = LoadSymbol<decltype(FnStep)>(BridgeHandle, TEXT("RefiiHostStep"));
    FnShutdown              = LoadSymbol<decltype(FnShutdown)>(BridgeHandle, TEXT("RefiiHostShutdown"));
    FnIsGuestUp             = LoadSymbol<decltype(FnIsGuestUp)>(BridgeHandle, TEXT("RefiiHostIsGuestUp"));
    FnIsRunning             = LoadSymbol<decltype(FnIsRunning)>(BridgeHandle, TEXT("RefiiHostIsRunning"));
    FnHostedStatus          = LoadSymbol<decltype(FnHostedStatus)>(BridgeHandle, TEXT("RefiiHostHostedStatus"));
    FnGetSaveRoot           = LoadSymbol<decltype(FnGetSaveRoot)>(BridgeHandle, TEXT("RefiiHostGetSaveRoot"));
    FnSetAppRoot            = LoadSymbol<decltype(FnSetAppRoot)>(BridgeHandle, TEXT("RefiiHostSetAppRoot"));
    FnSetConfigPath         = LoadSymbol<decltype(FnSetConfigPath)>(BridgeHandle, TEXT("RefiiHostSetConfigPath"));
    FnSetLogDirectory       = LoadSymbol<decltype(FnSetLogDirectory)>(BridgeHandle, TEXT("RefiiHostSetLogDirectory"));
    FnFrameMark             = LoadSymbol<decltype(FnFrameMark)>(BridgeHandle, TEXT("RefiiHostFrameMark"));
    FnNoteEngineState       = LoadSymbol<decltype(FnNoteEngineState)>(BridgeHandle, TEXT("RefiiHostNoteEngineState"));
    FnSetWorldBuildPending  = LoadSymbol<decltype(FnSetWorldBuildPending)>(BridgeHandle, TEXT("RefiiHostSetWorldBuildPending"));

    FnIsInGame              = LoadSymbol<decltype(FnIsInGame)>(BridgeHandle, TEXT("RefiiHostIsInGame"));
    FnWorldIsActive         = LoadSymbol<decltype(FnWorldIsActive)>(BridgeHandle, TEXT("RefiiHostWorldIsActive"));
    FnWorldIsReady          = LoadSymbol<decltype(FnWorldIsReady)>(BridgeHandle, TEXT("RefiiHostWorldIsReady"));
    FnFrontEndGuiIsUp       = LoadSymbol<decltype(FnFrontEndGuiIsUp)>(BridgeHandle, TEXT("RefiiHostFrontEndGuiIsUp"));

    FnGetSimClock           = LoadSymbol<decltype(FnGetSimClock)>(BridgeHandle, TEXT("RefiiHostGetSimClock"));
    FnSetTimeBaseMode       = LoadSymbol<decltype(FnSetTimeBaseMode)>(BridgeHandle, TEXT("RefiiHostSetTimeBaseMode"));
    FnAdvanceTimeBase       = LoadSymbol<decltype(FnAdvanceTimeBase)>(BridgeHandle, TEXT("RefiiHostAdvanceTimeBase"));
    FnSetTimeBaseFrozen     = LoadSymbol<decltype(FnSetTimeBaseFrozen)>(BridgeHandle, TEXT("RefiiHostSetTimeBaseFrozen"));
    FnGetGuestFrame         = LoadSymbol<decltype(FnGetGuestFrame)>(BridgeHandle, TEXT("RefiiHostGetGuestFrame"));

    FnGetCurrentLevel       = LoadSymbol<decltype(FnGetCurrentLevel)>(BridgeHandle, TEXT("RefiiHostGetCurrentLevel"));
    FnGetLevelChange        = LoadSymbol<decltype(FnGetLevelChange)>(BridgeHandle, TEXT("RefiiHostGetLevelChange"));
    FnGetActiveScenario     = LoadSymbol<decltype(FnGetActiveScenario)>(BridgeHandle, TEXT("RefiiHostGetActiveScenario"));
    FnGetStartScenario      = LoadSymbol<decltype(FnGetStartScenario)>(BridgeHandle, TEXT("RefiiHostGetStartScenario"));

    FnGetCamera             = LoadSymbol<decltype(FnGetCamera)>(BridgeHandle, TEXT("RefiiHostGetCamera"));
    FnGetCameraPair         = LoadSymbol<decltype(FnGetCameraPair)>(BridgeHandle, TEXT("RefiiHostGetCameraPair"));
    FnGetEntities           = LoadSymbol<decltype(FnGetEntities)>(BridgeHandle, TEXT("RefiiHostGetEntities"));
    FnGetAttachments        = LoadSymbol<decltype(FnGetAttachments)>(BridgeHandle, TEXT("RefiiHostGetAttachments"));
    FnGetMinimapLive        = LoadSymbol<decltype(FnGetMinimapLive)>(BridgeHandle, TEXT("RefiiHostGetMinimapLive"));
    FnGetEntityMorphParts   = LoadSymbol<decltype(FnGetEntityMorphParts)>(BridgeHandle, TEXT("RefiiHostGetEntityMorphParts"));
    FnGetEntityPartHides    = LoadSymbol<decltype(FnGetEntityPartHides)>(BridgeHandle, TEXT("RefiiHostGetEntityPartHides"));
    FnGetEntityMeshParts    = LoadSymbol<decltype(FnGetEntityMeshParts)>(BridgeHandle, TEXT("RefiiHostGetEntityMeshParts"));
    FnGetEntityPose         = LoadSymbol<decltype(FnGetEntityPose)>(BridgeHandle, TEXT("RefiiHostGetEntityPose"));
    FnGetEntityBoneNames    = LoadSymbol<decltype(FnGetEntityBoneNames)>(BridgeHandle, TEXT("RefiiHostGetEntityBoneNames"));
    FnGetHeroVitals         = LoadSymbol<decltype(FnGetHeroVitals)>(BridgeHandle, TEXT("RefiiHostGetHeroVitals"));
    FnGetTimeOfDay          = LoadSymbol<decltype(FnGetTimeOfDay)>(BridgeHandle, TEXT("RefiiHostGetTimeOfDay"));

    FnSetControllerState    = LoadSymbol<decltype(FnSetControllerState)>(BridgeHandle, TEXT("RefiiHostSetControllerState"));
    FnPostMouseLook         = LoadSymbol<decltype(FnPostMouseLook)>(BridgeHandle, TEXT("RefiiHostPostMouseLook"));
    FnSetMouseLookDevice    = LoadSymbol<decltype(FnSetMouseLookDevice)>(BridgeHandle, TEXT("RefiiHostSetMouseLookDevice"));

    FnGetFrontEnd           = LoadSymbol<decltype(FnGetFrontEnd)>(BridgeHandle, TEXT("RefiiHostGetFrontEnd"));
    FnPostFrontEndAction    = LoadSymbol<decltype(FnPostFrontEndAction)>(BridgeHandle, TEXT("RefiiHostPostFrontEndAction"));
    FnGetAchievementUnlocks = LoadSymbol<decltype(FnGetAchievementUnlocks)>(BridgeHandle, TEXT("RefiiHostGetAchievementUnlocks"));
    FnPostModCommand        = LoadSymbol<decltype(FnPostModCommand)>(BridgeHandle, TEXT("RefiiHostPostModCommand"));
    FnDrainModEvents        = LoadSymbol<decltype(FnDrainModEvents)>(BridgeHandle, TEXT("RefiiHostDrainModEvents"));
    FnDrainModErrors        = LoadSymbol<decltype(FnDrainModErrors)>(BridgeHandle, TEXT("RefiiHostDrainModErrors"));
    FnSetModEventMask       = LoadSymbol<decltype(FnSetModEventMask)>(BridgeHandle, TEXT("RefiiHostSetModEventMask"));
    FnSetModEventMaskHigh   = LoadSymbol<decltype(FnSetModEventMaskHigh)>(BridgeHandle, TEXT("RefiiHostSetModEventMaskHigh"));
    FnSetModVerdictHandler  = LoadSymbol<decltype(FnSetModVerdictHandler)>(BridgeHandle, TEXT("RefiiHostSetModVerdictHandler"));
    FnSetModVerdictMask     = LoadSymbol<decltype(FnSetModVerdictMask)>(BridgeHandle, TEXT("RefiiHostSetModVerdictMask"));
    FnGetSaveCards          = LoadSymbol<decltype(FnGetSaveCards)>(BridgeHandle, TEXT("RefiiHostGetSaveCards"));
    FnGetSaveCardNames      = LoadSymbol<decltype(FnGetSaveCardNames)>(BridgeHandle, TEXT("RefiiHostGetSaveCardNames"));
    FnGetShopFront          = LoadSymbol<decltype(FnGetShopFront)>(BridgeHandle, TEXT("RefiiHostGetShopFront"));
    FnSetShopPrice          = LoadSymbol<decltype(FnSetShopPrice)>(BridgeHandle, TEXT("RefiiHostSetShopPrice"));
    FnGetShopPrice          = LoadSymbol<decltype(FnGetShopPrice)>(BridgeHandle, TEXT("RefiiHostGetShopPrice"));
    FnGetItemCount          = LoadSymbol<decltype(FnGetItemCount)>(BridgeHandle, TEXT("RefiiHostGetItemCount"));
    FnGetCrimeScreen        = LoadSymbol<decltype(FnGetCrimeScreen)>(BridgeHandle, TEXT("RefiiHostGetCrimeScreen"));
    FnGetRealEstate         = LoadSymbol<decltype(FnGetRealEstate)>(BridgeHandle, TEXT("RefiiHostGetRealEstate"));
    FnGetLoadingScreen      = LoadSymbol<decltype(FnGetLoadingScreen)>(BridgeHandle, TEXT("RefiiHostGetLoadingScreen"));
    FnGetLoadingScreenArt   = LoadSymbol<decltype(FnGetLoadingScreenArt)>(BridgeHandle, TEXT("RefiiHostGetLoadingScreenArt"));
    FnGetLoadingScreenLayout = LoadSymbol<decltype(FnGetLoadingScreenLayout)>(BridgeHandle, TEXT("RefiiHostGetLoadingScreenLayout"));
    FnGetLoadingScreenText  = LoadSymbol<decltype(FnGetLoadingScreenText)>(BridgeHandle, TEXT("RefiiHostGetLoadingScreenText"));
    FnGetInGameScreen       = LoadSymbol<decltype(FnGetInGameScreen)>(BridgeHandle, TEXT("RefiiHostGetInGameScreen"));
    FnGetPauseState         = LoadSymbol<decltype(FnGetPauseState)>(BridgeHandle, TEXT("RefiiHostGetPauseState"));
    FnPauseTabsAvailable    = LoadSymbol<decltype(FnPauseTabsAvailable)>(BridgeHandle, TEXT("RefiiHostPauseTabsAvailable"));
    FnPauseTabSelect        = LoadSymbol<decltype(FnPauseTabSelect)>(BridgeHandle, TEXT("RefiiHostPauseTabSelect"));
    FnGetMenuBox            = LoadSymbol<decltype(FnGetMenuBox)>(BridgeHandle, TEXT("RefiiHostGetMenuBox"));
    FnGetMenuRow            = LoadSymbol<decltype(FnGetMenuRow)>(BridgeHandle, TEXT("RefiiHostGetMenuRow"));
    FnGetMenuRowLabel       = LoadSymbol<decltype(FnGetMenuRowLabel)>(BridgeHandle, TEXT("RefiiHostGetMenuRowLabel"));
    FnGetMenuScreenId       = LoadSymbol<decltype(FnGetMenuScreenId)>(BridgeHandle, TEXT("RefiiHostGetMenuScreenId"));
    FnSetHighlightedRow     = LoadSymbol<decltype(FnSetHighlightedRow)>(BridgeHandle, TEXT("RefiiHostSetHighlightedRow"));
    FnSetListFoldDepth      = LoadSymbol<decltype(FnSetListFoldDepth)>(BridgeHandle, TEXT("RefiiHostSetListFoldDepth"));
    FnGetOptionsSliders     = LoadSymbol<decltype(FnGetOptionsSliders)>(BridgeHandle, TEXT("RefiiHostGetOptionsSliders"));
    FnGetOptions            = LoadSymbol<decltype(FnGetOptions)>(BridgeHandle, TEXT("RefiiHostGetOptions"));
    FnGetOptionsPage        = LoadSymbol<decltype(FnGetOptionsPage)>(BridgeHandle, TEXT("RefiiHostGetOptionsPage"));
    FnTakeGuiNativeCalls    = LoadSymbol<decltype(FnTakeGuiNativeCalls)>(BridgeHandle, TEXT("RefiiHostTakeGuiNativeCalls"));
    FnFrontEndPresentation  = LoadSymbol<decltype(FnFrontEndPresentation)>(BridgeHandle, TEXT("RefiiHostFrontEndPresentation"));
    FnTakeToldStatements    = LoadSymbol<decltype(FnTakeToldStatements)>(BridgeHandle, TEXT("RefiiHostTakeToldStatements"));
    FnTakeToldTexts         = LoadSymbol<decltype(FnTakeToldTexts)>(BridgeHandle, TEXT("RefiiHostTakeToldTexts"));
    FnToldHeadlessFile      = LoadSymbol<decltype(FnToldHeadlessFile)>(BridgeHandle, TEXT("RefiiHostToldHeadlessFile"));
    FnToldHeadlessElement   = LoadSymbol<decltype(FnToldHeadlessElement)>(BridgeHandle, TEXT("RefiiHostToldHeadlessElement"));
    FnGetSubtitles          = LoadSymbol<decltype(FnGetSubtitles)>(BridgeHandle, TEXT("RefiiHostGetSubtitles"));
    FnGetMapMarkers         = LoadSymbol<decltype(FnGetMapMarkers)>(BridgeHandle, TEXT("RefiiHostGetMapMarkers"));
    FnGetWorldMapRegion     = LoadSymbol<decltype(FnGetWorldMapRegion)>(BridgeHandle, TEXT("RefiiHostGetWorldMapRegion"));
    FnSetWorldMapRegion     = LoadSymbol<decltype(FnSetWorldMapRegion)>(BridgeHandle, TEXT("RefiiHostSetWorldMapRegion"));
    FnGetSaveState          = LoadSymbol<decltype(FnGetSaveState)>(BridgeHandle, TEXT("RefiiHostGetSaveState"));
    FnRefreshSaveState      = LoadSymbol<decltype(FnRefreshSaveState)>(BridgeHandle, TEXT("RefiiHostRefreshSaveState"));
    FnGetClassicFrame       = LoadSymbol<decltype(FnGetClassicFrame)>(BridgeHandle, TEXT("RefiiHostGetClassicFrame"));
    FnGetClassicLights      = LoadSymbol<decltype(FnGetClassicLights)>(BridgeHandle, TEXT("RefiiHostGetClassicLights"));
    FnGetClassicMists       = LoadSymbol<decltype(FnGetClassicMists)>(BridgeHandle, TEXT("RefiiHostGetClassicMists"));
    FnGetClassicParticles   = LoadSymbol<decltype(FnGetClassicParticles)>(BridgeHandle, TEXT("RefiiHostGetClassicParticles"));
    FnGetFxMeshes           = LoadSymbol<decltype(FnGetFxMeshes)>(BridgeHandle, TEXT("RefiiHostGetFxMeshes"));
    FnGetHudTexts           = LoadSymbol<decltype(FnGetHudTexts)>(BridgeHandle, TEXT("RefiiHostGetHudTexts"));
    FnGetHudScriptTexts     = LoadSymbol<decltype(FnGetHudScriptTexts)>(BridgeHandle, TEXT("RefiiHostGetHudScriptTexts"));
    FnGetHudMeters          = LoadSymbol<decltype(FnGetHudMeters)>(BridgeHandle, TEXT("RefiiHostGetHudMeters"));
    FnGetUiPreviewObject    = LoadSymbol<decltype(FnGetUiPreviewObject)>(BridgeHandle, TEXT("RefiiHostGetUiPreviewObject"));
    FnGetScreenFade         = LoadSymbol<decltype(FnGetScreenFade)>(BridgeHandle, TEXT("RefiiHostGetScreenFade"));
    FnGetWorldSprites       = LoadSymbol<decltype(FnGetWorldSprites)>(BridgeHandle, TEXT("RefiiHostGetWorldSprites"));
    FnGetTopBoxFront        = LoadSymbol<decltype(FnGetTopBoxFront)>(BridgeHandle, TEXT("RefiiHostGetTopBoxFront"));
    FnGetTopBoxBody         = LoadSymbol<decltype(FnGetTopBoxBody)>(BridgeHandle, TEXT("RefiiHostGetTopBoxBody"));
    FnGetExpressionMeter    = LoadSymbol<decltype(FnGetExpressionMeter)>(BridgeHandle, TEXT("RefiiHostGetExpressionMeter"));
    FnGetAbilitiesMode      = LoadSymbol<decltype(FnGetAbilitiesMode)>(BridgeHandle, TEXT("RefiiHostGetAbilitiesMode"));
    FnGetSpellAssign        = LoadSymbol<decltype(FnGetSpellAssign)>(BridgeHandle, TEXT("RefiiHostGetSpellAssign"));
    FnGetSpellWheel         = LoadSymbol<decltype(FnGetSpellWheel)>(BridgeHandle, TEXT("RefiiHostGetSpellWheel"));
    FnGetSpellBlade         = LoadSymbol<decltype(FnGetSpellBlade)>(BridgeHandle, TEXT("RefiiHostGetSpellBlade"));
    FnGetDisplayBox         = LoadSymbol<decltype(FnGetDisplayBox)>(BridgeHandle, TEXT("RefiiHostGetDisplayBox"));
    FnGetTargetedQuery      = LoadSymbol<decltype(FnGetTargetedQuery)>(BridgeHandle, TEXT("RefiiHostGetTargetedQuery"));
    FnGetHeroWeapons        = LoadSymbol<decltype(FnGetHeroWeapons)>(BridgeHandle, TEXT("RefiiHostGetHeroWeapons"));
    FnGetHeroDerived        = LoadSymbol<decltype(FnGetHeroDerived)>(BridgeHandle, TEXT("RefiiHostGetHeroDerived"));
    FnGetCompletedQuests    = LoadSymbol<decltype(FnGetCompletedQuests)>(BridgeHandle, TEXT("RefiiHostGetCompletedQuests"));
    FnGetEntityGender       = LoadSymbol<decltype(FnGetEntityGender)>(BridgeHandle, TEXT("RefiiHostGetEntityGender"));
    FnGetMouseLook          = LoadSymbol<decltype(FnGetMouseLook)>(BridgeHandle, TEXT("RefiiHostGetMouseLook"));
    FnPeek                  = LoadSymbol<decltype(FnPeek)>(BridgeHandle, TEXT("RefiiHostPeek"));
    FnGuestAddress          = LoadSymbol<decltype(FnGuestAddress)>(BridgeHandle, TEXT("RefiiHostGuestAddress"));
    FnGuestAddressToTu1     = LoadSymbol<decltype(FnGuestAddressToTu1)>(BridgeHandle, TEXT("RefiiHostGuestAddressToTu1"));

    FnGetRequestedVideoName = LoadSymbol<decltype(FnGetRequestedVideoName)>(BridgeHandle, TEXT("RefiiHostGetRequestedVideoName"));
    FnGetRequestedVideo     = LoadSymbol<decltype(FnGetRequestedVideo)>(BridgeHandle, TEXT("RefiiHostGetRequestedVideo"));
    FnMovieState            = LoadSymbol<decltype(FnMovieState)>(BridgeHandle, TEXT("RefiiHostMovieState"));
    FnFinishMovie           = LoadSymbol<decltype(FnFinishMovie)>(BridgeHandle, TEXT("RefiiHostFinishMovie"));
    FnGetMovieRect          = LoadSymbol<decltype(FnGetMovieRect)>(BridgeHandle, TEXT("RefiiHostGetMovieRect"));

    FnAudioSampleRate       = LoadSymbol<decltype(FnAudioSampleRate)>(BridgeHandle, TEXT("RefiiHostAudioSampleRate"));
    FnAudioSamplesPerFrame  = LoadSymbol<decltype(FnAudioSamplesPerFrame)>(BridgeHandle, TEXT("RefiiHostAudioSamplesPerFrame"));
    FnAudioStats            = LoadSymbol<decltype(FnAudioStats)>(BridgeHandle, TEXT("RefiiHostAudioStats"));
    FnSetAssetReader        = LoadSymbol<decltype(FnSetAssetReader)>(BridgeHandle, TEXT("RefiiHostSetAssetReader"));
    FnSetAssetOverrideQuery = LoadSymbol<decltype(FnSetAssetOverrideQuery)>(BridgeHandle, TEXT("RefiiHostSetAssetOverrideQuery"));
    FnSetAssetNameResolver  = LoadSymbol<decltype(FnSetAssetNameResolver)>(BridgeHandle, TEXT("RefiiHostSetAssetNameResolver"));
    FnSetModTextLookup      = LoadSymbol<decltype(FnSetModTextLookup)>(BridgeHandle, TEXT("RefiiHostSetModTextLookup"));

    if (RuntimeHandle)
    {
        FnSetHostAudioConsumerAttached = LoadSymbol<decltype(FnSetHostAudioConsumerAttached)>(
            RuntimeHandle, TEXT("?SetHostAudioConsumerAttached@vfs@refii@@YAX_N@Z"));
        FnPopHostAudioFrames = LoadSymbol<decltype(FnPopHostAudioFrames)>(
            RuntimeHandle, TEXT("?PopHostAudioFrames@vfs@refii@@YAIPEAMI@Z"));
        FnRexRuntimeInstance = LoadSymbol<decltype(FnRexRuntimeInstance)>(
            RuntimeHandle, TEXT("refii_bridge_rex_runtime_instance"));
    }

    if (BinkHandle)
    {
        FnBinkOpen            = LoadSymbol<decltype(FnBinkOpen)>(BinkHandle, TEXT("RefiiBinkOpen"));
        FnBinkInfo            = LoadSymbol<decltype(FnBinkInfo)>(BinkHandle, TEXT("RefiiBinkInfo"));
        FnBinkNextFrame       = LoadSymbol<decltype(FnBinkNextFrame)>(BinkHandle, TEXT("RefiiBinkNextFrame"));
        FnBinkClose           = LoadSymbol<decltype(FnBinkClose)>(BinkHandle, TEXT("RefiiBinkClose"));
        FnBinkAudioTrackCount = LoadSymbol<decltype(FnBinkAudioTrackCount)>(BinkHandle, TEXT("RefiiBinkAudioTrackCount"));
        FnBinkAudioTrackInfo  = LoadSymbol<decltype(FnBinkAudioTrackInfo)>(BinkHandle, TEXT("RefiiBinkAudioTrackInfo"));
        FnBinkSelectAudio     = LoadSymbol<decltype(FnBinkSelectAudio)>(BinkHandle, TEXT("RefiiBinkSelectAudio"));
        FnBinkAudioRate       = LoadSymbol<decltype(FnBinkAudioRate)>(BinkHandle, TEXT("RefiiBinkAudioRate"));
        FnBinkTakeAudio       = LoadSymbol<decltype(FnBinkTakeAudio)>(BinkHandle, TEXT("RefiiBinkTakeAudio"));
    }

    RawAbiVersion = FnAbiVersion ? FnAbiVersion() : -1;
    if (RawAbiVersion != ExpectedAbiVersion || !FnInitialize || !FnStart)
    {
        OutError = FString::Printf(
            TEXT("Bridge ABI %d (expected %d), RefiiHostStart=%s, RefiiHostInitialize=%s"),
            RawAbiVersion, ExpectedAbiVersion,
            FnStart ? TEXT("present") : TEXT("missing"),
            FnInitialize ? TEXT("present") : TEXT("missing"));
        UnloadLibraries();
        return false;
    }

    UE_LOG(LogAlbionHost, Display, TEXT("Loaded Fable II host bridge ABI %d (audioRing=%s, bink=%s)"),
        RawAbiVersion,
        HasRuntimeAudioRing() ? TEXT("yes") : TEXT("no"),
        HasBinkDecoder() ? TEXT("yes") : TEXT("no"));
    return true;
}

void FAlbionHostBridge::UnloadLibraries()
{
    // If the recompiled guest runtime has been initialized in this process, leave DLL unmapping
    // to OS process teardown after RefiiHostShutdown so native TLS/atexit hooks never dangle.
    if (bGuestEverInitialized)
    {
        return;
    }

    if (BinkHandle)
    {
        FPlatformProcess::FreeDllHandle(BinkHandle);
        BinkHandle = nullptr;
    }
    if (RuntimeHandle)
    {
        FPlatformProcess::FreeDllHandle(RuntimeHandle);
        RuntimeHandle = nullptr;
    }
    if (BridgeHandle)
    {
        FPlatformProcess::FreeDllHandle(BridgeHandle);
        BridgeHandle = nullptr;
    }
    RawAbiVersion = -1;
}

bool FAlbionHostBridge::ProbeGuestMemory(FString& OutMessage) const
{
    if (!FnProbeGuestMemory)
    {
        OutMessage = TEXT("RefiiHostProbeGuestMemory missing");
        return false;
    }
    TArray<char> Buf;
    Buf.SetNumZeroed(512);
    const int32 Ok = FnProbeGuestMemory(Buf.GetData(), Buf.Num());
    OutMessage = DecodeUtf8CString(Buf);
    return Ok == 1;
}

bool FAlbionHostBridge::InitializeGuestIsolated(
    const FAlbionIsolationConfig& Config,
    FString& OutMessage,
    FString& OutVerifiedSaveRoot)
{
    if (!IsLoaded() || !FnInitialize || !FnSetAppRoot || !FnSetConfigPath || !FnSetLogDirectory)
    {
        OutMessage = TEXT("Host bridge is not loaded or missing lifecycle exports.");
        return false;
    }

    FString PrepErr;
    if (!PrepareIsolatedDirectoriesAndConfig(Config, PrepErr))
    {
        OutMessage = PrepErr;
        return false;
    }

    // Set app root to install root (read-only bin/ and assets/), while explicitly redirecting
    // config, logs, user_data_root, and cache_root to the isolated root.
    FnSetAppRoot(TCHAR_TO_UTF8(*Config.InstallRoot));
    FnSetConfigPath(TCHAR_TO_UTF8(*Config.IsolatedConfigPath));
    FnSetLogDirectory(TCHAR_TO_UTF8(*Config.IsolatedLogDir));

    const FString PackedArgs = FString::Printf(
        TEXT("--user_data_root=%s\n--content_title_folders=4D5307F1=Fable 2\n--cache_root=%s"),
        *Config.IsolatedSaveRoot,
        *Config.IsolatedCacheRoot);

    TArray<char> MsgBuf;
    MsgBuf.SetNumZeroed(1024);

    UE_LOG(LogAlbionHost, Display, TEXT("Initializing Fable II guest with isolated save root: %s"), *Config.IsolatedSaveRoot);
    const int32 Ok = FnInitialize(
        TCHAR_TO_UTF8(*Config.GameDirectory),
        TCHAR_TO_UTF8(*PackedArgs),
        MsgBuf.GetData(),
        MsgBuf.Num());

    OutMessage = DecodeUtf8CString(MsgBuf);
    if (Ok != 1)
    {
        UE_LOG(LogAlbionHost, Error, TEXT("RefiiHostInitialize failed: %s"), *OutMessage);
        return false;
    }

    bGuestInitialized = true;
    bGuestEverInitialized = true;
    LastTimeBaseFrozen = -1;

    // Work around upstream cross-ABI layout mismatch between refii_runtime.dll (MSVC STL)
    // and refii_generated.dll (Clang/libc++) in installed_cultures.h::InstalledLanguageCultures().
    ApplyInstalledCulturesAbiWorkaround(Config);

    // Post-boot isolation verification: confirm the guest's resolved save root is inside IsolatedRoot.
    OutVerifiedSaveRoot = GetSaveRoot();
    if (!OutVerifiedSaveRoot.IsEmpty() && !IsPathUnderRoot(OutVerifiedSaveRoot, Config.IsolatedRoot))
    {
        UE_LOG(LogAlbionHost, Error,
            TEXT("ISOLATION VIOLATION: Guest reported save root '%s' outside isolated root '%s'! Shutting down immediately."),
            *OutVerifiedSaveRoot, *Config.IsolatedRoot);
        FString ShutdownMsg;
        ShutdownGuest(ShutdownMsg);
        OutMessage = FString::Printf(TEXT("Isolation violation: save root '%s' escaped '%s'"), *OutVerifiedSaveRoot, *Config.IsolatedRoot);
        return false;
    }

    UE_LOG(LogAlbionHost, Display, TEXT("Fable II guest initialized: %s | verified save root: %s"),
        *OutMessage,
        OutVerifiedSaveRoot.IsEmpty() ? TEXT("<deferred>") : *OutVerifiedSaveRoot);
    return true;
}

void FAlbionHostBridge::ApplyInstalledCulturesAbiWorkaround(const FAlbionIsolationConfig& Config) const
{
#if PLATFORM_WINDOWS
    // Upstream refii_generated.dll (compiled with Clang/libc++) reads rex::Runtime::instance()->game_data_root()
    // directly across the DLL boundary from refii_runtime.dll (compiled with MSVC STL).
    // At offset +0x00 of rex::Runtime sits MSVC std::wstring game_data_root_:
    //   [+0x00] wchar_t* _Ptr   (heap-allocated when len >= 8; 16-byte aligned, so bit 0 is 0)
    //   [+0x10] size_t   _Mysize
    //   [+0x18] size_t   _Myres
    // libc++ checks (byte[0] & 1) == 0 and misinterprets _Ptr's low byte as a short-string length
    // (byte[0] >> 1). Whenever (byte[0] >= 0x20), path::operator/= in LanguageRoot() suffers an
    // unsigned capacity underflow (10 - len) and overwrites saved RBP / return address with UTF-16LE
    // L"\\data\\language" / L"\\game\\data\\language".
    // Keeping _Ptr 256-byte aligned (byte[0] == 0x00) preserves the exact MSVC std::wstring intact
    // for refii_runtime.dll while making libc++ observe empty() == true and skip ReadInstalledCultures().
    if (!FnRexRuntimeInstance)
    {
        return;
    }

    struct FMsvcWstringLayout
    {
        wchar_t* Ptr;
        uint64   Unused;
        uint64   Mysize;
        uint64   Myres;
    };

    void* RuntimePtr = FnRexRuntimeInstance();
    if (!RuntimePtr)
    {
        return;
    }

    FMsvcWstringLayout* Layout = reinterpret_cast<FMsvcWstringLayout*>(RuntimePtr);
    if (Layout->Myres < 8 || Layout->Myres >= 2047 || Layout->Mysize == 0 || Layout->Mysize > Layout->Myres || !Layout->Ptr)
    {
        return;
    }
    if (Layout->Ptr[Layout->Mysize] != L'\0')
    {
        return;
    }

    const FString CurrentPath(static_cast<int32>(Layout->Mysize), Layout->Ptr);
    const FString AssetsRoot = FPaths::Combine(Config.InstallRoot, TEXT("assets"));
    if (!IsPathUnderRoot(CurrentPath, Config.InstallRoot) && NormalizeComparePath(CurrentPath) != NormalizeComparePath(AssetsRoot))
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[ABI] Runtime::game_data_root_ unexpected value '%s'; skipping alignment guard."), *CurrentPath);
        return;
    }

    const uintptr_t RawAddr = reinterpret_cast<uintptr_t>(Layout->Ptr);
    if ((RawAddr & 0xFFu) == 0x00u)
    {
        UE_LOG(LogAlbionHost, Display, TEXT("[ABI] Runtime::game_data_root_ buffer %p already 256-byte aligned (len=%llu)."),
            Layout->Ptr, static_cast<unsigned long long>(Layout->Mysize));
        return;
    }

    using FMallocFn = void* (*)(size_t);
    using FFreeFn = void (*)(void*);
    HMODULE Ucrt = ::GetModuleHandleW(L"ucrtbase.dll");
    FMallocFn UcrtMalloc = Ucrt ? reinterpret_cast<FMallocFn>(reinterpret_cast<void*>(::GetProcAddress(Ucrt, "malloc"))) : nullptr;
    FFreeFn UcrtFree = Ucrt ? reinterpret_cast<FFreeFn>(reinterpret_cast<void*>(::GetProcAddress(Ucrt, "free"))) : nullptr;
    if (!UcrtMalloc || !UcrtFree)
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[ABI] Could not resolve ucrtbase malloc/free; skipping alignment guard."));
        return;
    }

    const size_t AllocBytes = static_cast<size_t>(Layout->Myres + 1) * sizeof(wchar_t);
    TArray<void*> Rejected;
    Rejected.Reserve(256);
    void* Chosen = nullptr;
    void* Fallback10 = nullptr;

    for (int32 Attempt = 0; Attempt < 256; ++Attempt)
    {
        void* Candidate = UcrtMalloc(AllocBytes);
        if (!Candidate)
        {
            break;
        }
        const uint8 LowByte = static_cast<uint8>(reinterpret_cast<uintptr_t>(Candidate) & 0xFFu);
        if (LowByte == 0x00u)
        {
            Chosen = Candidate;
            break;
        }
        if (LowByte == 0x10u && !Fallback10)
        {
            Fallback10 = Candidate;
            continue;
        }
        Rejected.Add(Candidate);
    }

    if (!Chosen && Fallback10)
    {
        Chosen = Fallback10;
        Fallback10 = nullptr;
    }
    if (Fallback10)
    {
        Rejected.Add(Fallback10);
    }
    for (void* Ptr : Rejected)
    {
        UcrtFree(Ptr);
    }

    if (!Chosen)
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[ABI] Failed to obtain 256-byte aligned buffer for Runtime::game_data_root_."));
        return;
    }

    FMemory::Memcpy(Chosen, Layout->Ptr, static_cast<size_t>(Layout->Mysize + 1) * sizeof(wchar_t));
    void* OldPtr = Layout->Ptr;
    Layout->Ptr = static_cast<wchar_t*>(Chosen);
    UcrtFree(OldPtr);

    UE_LOG(LogAlbionHost, Display,
        TEXT("[ABI] Realigned Runtime::game_data_root_ buffer %p -> %p (len=%llu, cap=%llu) for InstalledLanguageCultures cross-ABI safety."),
        OldPtr, Chosen,
        static_cast<unsigned long long>(Layout->Mysize),
        static_cast<unsigned long long>(Layout->Myres));
#else
    (void)Config;
#endif
}

bool FAlbionHostBridge::StepGuest()
{
    if (!bGuestInitialized || !FnStep)
    {
        return false;
    }
    return FnStep() == 1;
}

void FAlbionHostBridge::BindAssetFileSystem(TSharedPtr<FAlbionBnkFileSystem> InFs)
{
    {
        FScopeLock Lock(&GAssetCallbackLock);
        GAssetCallbackFs = MoveTemp(InFs);
    }

    if (!IsLoaded())
    {
        return;
    }

    const bool bBind = GAssetCallbackFs.IsValid() && GAssetCallbackFs->IsMounted();
    if (FnSetAssetReader)
    {
        FnSetAssetReader(bBind ? reinterpret_cast<void*>(&GuestAssetReaderCallback) : nullptr);
    }
    if (FnSetAssetOverrideQuery)
    {
        FnSetAssetOverrideQuery(bBind ? reinterpret_cast<void*>(&GuestAssetOverrideCallback) : nullptr);
    }
    if (FnSetAssetNameResolver)
    {
        FnSetAssetNameResolver(bBind ? reinterpret_cast<void*>(&GuestAssetNameResolverCallback) : nullptr);
    }

    UE_LOG(LogAlbionHost, Display, TEXT("Host asset callbacks %s (reader=%s, override=%s, resolver=%s)"),
        bBind ? TEXT("bound") : TEXT("unbound"),
        FnSetAssetReader ? TEXT("yes") : TEXT("no"),
        FnSetAssetOverrideQuery ? TEXT("yes") : TEXT("no"),
        FnSetAssetNameResolver ? TEXT("yes") : TEXT("no"));
}

void FAlbionHostBridge::BindModTextHost(TSharedPtr<FAlbionModHost> InModHost)
{
    {
        FScopeLock Lock(&GModTextCallbackLock);
        GModTextCallbackHost = MoveTemp(InModHost);
    }
    if (!IsLoaded() || !FnSetModTextLookup)
    {
        return;
    }
    const bool bBind = GModTextCallbackHost.IsValid();
    FnSetModTextLookup(bBind ? reinterpret_cast<void*>(&GuestModTextLookupCallback) : nullptr);
    UE_LOG(LogAlbionHost, Display, TEXT("Host mod text lookup callback %s"), bBind ? TEXT("bound") : TEXT("unbound"));
}

bool FAlbionHostBridge::ShutdownGuest(FString& OutMessage)
{
    SetWillLaunchOverride(-1);
    if (!bGuestInitialized || !FnShutdown)
    {
        BindModTextHost(nullptr);
        BindAssetFileSystem(nullptr);
        OutMessage = TEXT("Guest not initialized");
        return true;
    }
    SetAudioConsumerAttached(false);
    TArray<char> MsgBuf;
    MsgBuf.SetNumZeroed(512);
    const int32 Ok = FnShutdown(MsgBuf.GetData(), MsgBuf.Num());
    bGuestInitialized = false;
    BindModTextHost(nullptr);
    BindAssetFileSystem(nullptr);
    OutMessage = DecodeUtf8CString(MsgBuf);
    UE_LOG(LogAlbionHost, Display, TEXT("Fable II guest shutdown (ok=%d): %s"), Ok, *OutMessage);
    return Ok == 1;
}

bool FAlbionHostBridge::IsGuestUp() const
{
    if (!IsLoaded()) return false;
    if (FnIsGuestUp) return FnIsGuestUp() == 1;
    return FnIsRunning && FnIsRunning() == 1;
}

bool FAlbionHostBridge::IsInGame() const
{
    return IsGuestUp() && FnIsInGame && FnIsInGame() != 0;
}

bool FAlbionHostBridge::WorldIsActive() const
{
    return IsGuestUp() && FnWorldIsActive && FnWorldIsActive() != 0;
}

bool FAlbionHostBridge::WorldIsReady() const
{
    return IsGuestUp() && FnWorldIsReady && FnWorldIsReady() != 0;
}

bool FAlbionHostBridge::FrontEndGuiIsUp() const
{
    return IsGuestUp() && FnFrontEndGuiIsUp && FnFrontEndGuiIsUp() != 0;
}

FString FAlbionHostBridge::GetHostedStatus() const
{
    if (!FnHostedStatus) return FString();
    TArray<char> Buf;
    Buf.SetNumZeroed(512);
    FnHostedStatus(Buf.GetData(), Buf.Num());
    return DecodeUtf8CString(Buf);
}

FString FAlbionHostBridge::GetSaveRoot() const
{
    if (!FnGetSaveRoot || !IsGuestUp()) return FString();
    TArray<char> Buf;
    Buf.SetNumZeroed(4096);
    if (FnGetSaveRoot(Buf.GetData(), static_cast<uint32>(Buf.Num())) == 0)
    {
        return FString();
    }
    return DecodeUtf8CString(Buf);
}

void FAlbionHostBridge::FrameMark() const
{
    if (FnFrameMark && IsLoaded()) FnFrameMark();
}

void FAlbionHostBridge::NoteEngineState(const FString& State) const
{
    if (FnNoteEngineState && IsLoaded()) FnNoteEngineState(TCHAR_TO_UTF8(*State));
}

void FAlbionHostBridge::SetWorldBuildPending(bool bPending) const
{
    if (FnSetWorldBuildPending && IsLoaded()) FnSetWorldBuildPending(bPending ? 1u : 0u);
}

bool FAlbionHostBridge::TryGetSimClock(double& OutSeconds, uint32& OutTick) const
{
    OutSeconds = 0.0;
    OutTick = 0;
    return FnGetSimClock && IsGuestUp() && FnGetSimClock(&OutSeconds, &OutTick) != 0;
}

FString FAlbionHostBridge::DescribeGuestProgress() const
{
    if (!IsGuestUp()) return TEXT("guest unavailable");

    double SimSeconds = 0.0;
    uint32 SimTick = 0;
    const bool bHasSimClock = TryGetSimClock(SimSeconds, SimTick);
    uint64 Capped = 0, Granted = 0, Watchdog = 0;
    const int32 TimeBaseMode = FnSetTimeBaseMode
        ? FnSetTimeBaseMode(-1, &Capped, &Granted, &Watchdog)
        : -1;

    uint64 PumpTicks = 0, PumpDrained = 0;
    uint32 PumpQueued = 0;
    using FPumpStats = void (*)(uint64*, uint64*, uint32*);
    const FPumpStats GetPumpStats = LoadSymbol<FPumpStats>(BridgeHandle, TEXT("RefiiHostGuestTickPump"));
    if (GetPumpStats) GetPumpStats(&PumpTicks, &PumpDrained, &PumpQueued);

    uint32 PacerWords[11] = {};
    double PacerValues[5] = {};
    using FPacerStats = uint32 (*)(uint32*, uint32, double*, uint32);
    const FPacerStats GetPacer = LoadSymbol<FPacerStats>(BridgeHandle, TEXT("RefiiHostGetGameLoopPacer"));
    const uint32 Game = GetPacer ? GetPacer(PacerWords, UE_ARRAY_COUNT(PacerWords), PacerValues, UE_ARRAY_COUNT(PacerValues)) : 0u;

    return FString::Printf(
        TEXT("frame=%u clock=%d tick=%u sim=%.6f mode=%d cappedRaw=%llu grantedRaw=%llu pending=%llu inFlight=%d lapses=%llu ")
        TEXT("pump=%d ticks=%llu drained=%llu queued=%u game=0x%X simGate=%u worldGate=%u presented=%u completed=%u sync=%u readerLock=%u loopTime=%.6f"),
        GetGuestFrame(), bHasSimClock ? 1 : 0, SimTick, SimSeconds, TimeBaseMode, Capped, Granted,
        (Watchdog >> 32) & 0x7FFFFFFFULL, (Watchdog & (1ULL << 63)) != 0 ? 1 : 0, Watchdog & 0xFFFFFFFFULL,
        GetPumpStats ? 1 : 0, PumpTicks, PumpDrained, PumpQueued, Game, PacerWords[1], PacerWords[2],
        PacerWords[3], PacerWords[5], PacerWords[4], PacerWords[6], PacerValues[0]);
}

TArray<FString> FAlbionHostBridge::DescribeGuestThreads() const
{
    using FGetThreads = uint32 (*)(uint32*, uint32*, int32*, uint32*, uint32*, uint32*, uint8*, uint32, uint32);
    using FGetBacktrace = uint32 (*)(uint32, uint32*, uint32);
    if (!IsGuestUp()) return { TEXT("guest unavailable") };
    const FGetThreads GetThreads = LoadSymbol<FGetThreads>(BridgeHandle, TEXT("RefiiHostGetGuestThreads"));
    const FGetBacktrace GetBacktrace = LoadSymbol<FGetBacktrace>(BridgeHandle, TEXT("RefiiHostGuestBacktrace"));
    if (!GetThreads || !GetBacktrace) return { TEXT("thread diagnostics unavailable") };

    constexpr uint32 Capacity = 128;
    constexpr uint32 NameStride = 96;
    constexpr uint32 GuestThread = 1;
    constexpr uint32 MainOrRunning = 2 | 4;
    uint32 Id[Capacity] = {}, Flags[Capacity] = {}, Cpu[Capacity] = {};
    uint32 Stack[Capacity] = {}, Link[Capacity] = {};
    int32 Priority[Capacity] = {};
    uint8 Names[Capacity][NameStride] = {};
    const uint32 Count = FMath::Min(Capacity,
        GetThreads(Id, Flags, Priority, Cpu, Stack, Link, &Names[0][0], NameStride, Capacity));

    TArray<FString> Rows;
    Rows.Add(FString::Printf(TEXT("thread count=%u (live contexts are sampled without suspending them)"), Count));
    for (uint32 Index = 0; Index < Count; ++Index)
    {
        if ((Flags[Index] & GuestThread) == 0) continue;
        Names[Index][NameStride - 1] = 0;
        FString Row = FString::Printf(TEXT("id=%u flags=%u priority=%d cpu=%u sp=0x%08X lr=0x%08X name=%s"),
            Id[Index], Flags[Index], Priority[Index], Cpu[Index], Stack[Index], GuestAddressToTu1(Link[Index]),
            UTF8_TO_TCHAR(reinterpret_cast<const char*>(Names[Index])));
        if ((Flags[Index] & MainOrRunning) != 0)
        {
            uint32 Frames[12] = {};
            const uint32 FrameCount = FMath::Min(static_cast<uint32>(UE_ARRAY_COUNT(Frames)),
                GetBacktrace(Id[Index], Frames, UE_ARRAY_COUNT(Frames)));
            Row += TEXT(" frames=");
            for (uint32 Frame = 0; Frame < FrameCount; ++Frame)
            {
                Row += FString::Printf(TEXT(" %08X"), GuestAddressToTu1(Frames[Frame]));
            }
        }
        Rows.Add(MoveTemp(Row));
    }
    return Rows;
}

bool FAlbionHostBridge::TryGetUnconsumedTimeBaseSteps(uint64& OutUnconsumedSteps, bool& bOutStepInFlight) const
{
    OutUnconsumedSteps = 0;
    bOutStepInFlight = false;
    if (!FnSetTimeBaseMode || !IsLoaded()) return false;
    uint64 Capped = 0, Granted = 0, Watchdog = 0;
    const int32 Mode = FnSetTimeBaseMode(-1, &Capped, &Granted, &Watchdog);
    constexpr int32 DrivenTimeBaseMode = 2;
    if (Mode != DrivenTimeBaseMode)
    {
        return false;
    }
    OutUnconsumedSteps = (Watchdog >> 32) & 0x7FFFFFFFULL;
    bOutStepInFlight = (Watchdog & (1ULL << 63)) != 0ULL;
    return true;
}

void FAlbionHostBridge::AdvanceTimeBase(uint32 Steps) const
{
    if (FnAdvanceTimeBase && IsLoaded()) FnAdvanceTimeBase(Steps);
}

void FAlbionHostBridge::EndTimeBaseReadWindow() const
{
    if (!FnSetTimeBaseMode || !IsLoaded()) return;
    uint64 Capped = 0, Granted = 0, Watchdog = 0;
    FnSetTimeBaseMode(-3, &Capped, &Granted, &Watchdog);
}

void FAlbionHostBridge::SetTimeBaseFrozen(bool bFrozen)
{
    const int32 Wanted = bFrozen ? 1 : 0;
    if (LastTimeBaseFrozen == Wanted || !FnSetTimeBaseFrozen || !IsLoaded()) return;
    FnSetTimeBaseFrozen(static_cast<uint32>(Wanted));
    LastTimeBaseFrozen = Wanted;
}

uint32 FAlbionHostBridge::GetGuestFrame() const
{
    return (FnGetGuestFrame && IsGuestUp()) ? FnGetGuestFrame() : 0u;
}

bool FAlbionHostBridge::TryGetCurrentLevel(FAlbionLevelInfo& OutInfo) const
{
    if (!FnGetCurrentLevel || !IsGuestUp()) return false;
    TArray<char> World, Level, Entrance;
    World.SetNumZeroed(128);
    Level.SetNumZeroed(128);
    Entrance.SetNumZeroed(128);
    uint32 Key = 0;
    if (FnGetCurrentLevel(World.GetData(), Level.GetData(), Entrance.GetData(), 128u, &Key) == 0)
    {
        return false;
    }
    OutInfo.World = DecodeUtf8CString(World);
    OutInfo.Level = DecodeUtf8CString(Level);
    OutInfo.Entrance = DecodeUtf8CString(Entrance);
    OutInfo.Key = Key;
    return true;
}

bool FAlbionHostBridge::TryGetLevelChange(FAlbionLevelChangeInfo& OutInfo) const
{
    if (!FnGetLevelChange || !IsGuestUp()) return false;
    TArray<char> World, Level, Entrance;
    World.SetNumZeroed(128);
    Level.SetNumZeroed(128);
    Entrance.SetNumZeroed(128);
    uint32 State = 0, Travel = 0, FullLoad = 0;
    if (FnGetLevelChange(World.GetData(), Level.GetData(), Entrance.GetData(), 128u, &State, &Travel, &FullLoad) == 0)
    {
        return false;
    }
    OutInfo.World = DecodeUtf8CString(World);
    OutInfo.Level = DecodeUtf8CString(Level);
    OutInfo.Entrance = DecodeUtf8CString(Entrance);
    OutInfo.State = State;
    OutInfo.TravelType = Travel;
    OutInfo.bFullLoad = FullLoad != 0;
    return true;
}

FString FAlbionHostBridge::GetActiveScenario() const
{
    if (!FnGetActiveScenario || !IsGuestUp()) return FString();
    TArray<char> Buf;
    Buf.SetNumZeroed(128);
    if (FnGetActiveScenario(Buf.GetData(), 128u) == 0) return FString();
    return DecodeUtf8CString(Buf);
}

FString FAlbionHostBridge::GetStartScenario() const
{
    if (!FnGetStartScenario || !IsGuestUp()) return FString();
    TArray<char> Buf;
    Buf.SetNumZeroed(128);
    if (FnGetStartScenario(Buf.GetData(), 128u) == 0) return FString();
    return DecodeUtf8CString(Buf);
}

bool FAlbionHostBridge::TryGetCamera(FAlbionGuestCamera& OutCamera) const
{
    if (!FnGetCamera || !IsGuestUp()) return false;
    float V[11] = {};
    if (FnGetCamera(V) == 0) return false;
    OutCamera.Position = FVector(V[0], V[1], V[2]);
    OutCamera.Up = FVector(V[3], V[4], V[5]);
    OutCamera.Forward = FVector(V[6], V[7], V[8]);
    OutCamera.HorizontalFovRad = V[9];
    OutCamera.bFlag = V[10] != 0.0f;
    return true;
}

bool FAlbionHostBridge::TryGetCameraPair(FAlbionGuestCamera& OutPrev, FAlbionGuestCamera& OutLive) const
{
    if (!FnGetCameraPair || !IsGuestUp()) return false;
    float V[22] = {};
    if (FnGetCameraPair(V) == 0) return false;
    auto Fill = [](const float* P, FAlbionGuestCamera& C)
    {
        C.Position = FVector(P[0], P[1], P[2]);
        C.Up = FVector(P[3], P[4], P[5]);
        C.Forward = FVector(P[6], P[7], P[8]);
        C.HorizontalFovRad = P[9];
        C.bFlag = P[10] != 0.0f;
    };
    Fill(V + 0, OutLive);
    Fill(V + 11, OutPrev);
    return true;
}

uint32 FAlbionHostBridge::GetEntities(TArray<FAlbionGuestEntity>& OutEntities, uint32& OutUnknown) const
{
    OutEntities.Reset();
    OutUnknown = 0;
    if (!FnGetEntities || !IsGuestUp()) return 0;

    static constexpr uint32 MaxEntities = 32768;
    static constexpr uint32 Stride = 29;
    static constexpr uint32 MaxUnknownVtables = 32;

    if (EntityScratchWords.Num() < static_cast<int32>(MaxEntities * Stride))
    {
        EntityScratchWords.SetNumZeroed(MaxEntities * Stride);
    }
    if (UnknownVtableScratch.Num() < static_cast<int32>(MaxUnknownVtables * 2))
    {
        UnknownVtableScratch.SetNumZeroed(MaxUnknownVtables * 2);
    }

    uint32 Distinct = 0;
    const uint32 Count = FnGetEntities(
        EntityScratchWords.GetData(), MaxEntities, &OutUnknown,
        UnknownVtableScratch.GetData(), MaxUnknownVtables, &Distinct);

    OutEntities.Reserve(Count);
    auto ToFloat = [](uint32 Bits) -> float
    {
        float F;
        FMemory::Memcpy(&F, &Bits, sizeof(float));
        return F;
    };

    for (uint32 i = 0; i < Count; ++i)
    {
        const uint32* W = EntityScratchWords.GetData() + (i * Stride);
        FAlbionGuestEntity E;
        E.Position = FVector(ToFloat(W[0]), ToFloat(W[1]), ToFloat(W[2]));
        E.Rotation = FQuat(ToFloat(W[3]), ToFloat(W[4]), ToFloat(W[5]), ToFloat(W[6]));
        E.ModelHash = W[7];
        E.Address = W[8];
        E.UniqueId = (static_cast<uint64>(W[9]) << 32) | static_cast<uint64>(W[10]);
        E.Flags = W[11];
        E.Alpha = ToFloat(W[21]);
        E.CameraAlpha = ToFloat(W[22]);
        E.Scale = ToFloat(W[23]);
        E.AppearanceFlags = W[28];
        OutEntities.Add(E);
    }

    return Count;
}

int32 FAlbionHostBridge::GetAttachments(TArray<FAlbionGuestAttachment>& OutAttachments) const
{
    OutAttachments.Reset();
    if (!FnGetAttachments || !IsGuestUp()) return 0;
    // Layout from the bridge ABI: 4 words per record (child, parent, index, ticket) and a 64-byte dummy name.
    static constexpr uint32 MaxAttachments = 512;
    static constexpr uint32 Words = 4;
    static constexpr uint32 NameBytes = 64;
    static TArray<uint32> AttachWords;
    static TArray<uint8> AttachNames;
    if (AttachWords.Num() < static_cast<int32>(MaxAttachments * Words)) AttachWords.SetNumZeroed(MaxAttachments * Words);
    if (AttachNames.Num() < static_cast<int32>(MaxAttachments * NameBytes)) AttachNames.SetNumZeroed(MaxAttachments * NameBytes);
    const uint32 Count = FMath::Min(FnGetAttachments(AttachWords.GetData(), MaxAttachments, AttachNames.GetData()), MaxAttachments);
    OutAttachments.Reserve(Count);
    for (uint32 i = 0; i < Count; ++i)
    {
        const uint32* W = AttachWords.GetData() + i * Words;
        FAlbionGuestAttachment& A = OutAttachments.AddDefaulted_GetRef();
        A.Child = W[0];
        A.Parent = W[1];
        A.Index = static_cast<int32>(W[2]);
        A.Ticket = W[3];
    }
    return OutAttachments.Num();
}

uint32 FAlbionHostBridge::GetCompanionDog() const
{
    if (!FnGetMinimapLive || !IsGuestUp()) return 0;
    uint32 Words[13 + 32] = {};
    if (FnGetMinimapLive(Words, UE_ARRAY_COUNT(Words)) == 0u) return 0;
    return Words[5];
}

void FAlbionHostBridge::GetEntityHiddenRegions(uint32 EntityAddress, TMap<uint32, TSet<FString>>& OutRegions) const
{
    OutRegions.Reset();
    if (!FnGetEntityPartHides || !IsGuestUp() || EntityAddress == 0u) return;
    uint8 Text[8192] = {};
    if (!FnGetEntityPartHides(EntityAddress, Text, UE_ARRAY_COUNT(Text))) return;
    Text[UE_ARRAY_COUNT(Text) - 1] = 0;

    struct FPart
    {
        uint32 Hash;
        int32 Layer;
        TArray<FString> Covers;
    };
    TArray<FPart> Parts;
    TArray<FString> Lines;
    FString(UTF8_TO_TCHAR(reinterpret_cast<const ANSICHAR*>(Text))).ParseIntoArrayLines(Lines);
    for (const FString& Line : Lines)
    {
        TArray<FString> Fields;
        Line.ParseIntoArrayWS(Fields);
        if (Fields.Num() < 3) continue;
        const uint32 Hash = static_cast<uint32>(FCString::Strtoui64(*Fields[0], nullptr, 16));
        FPart& Part = Parts.Add_GetRef({Hash, FCString::Atoi(*Fields[1]), {}});
        if (Fields.Num() > 3)
        {
            Fields[3].ToLower().ParseIntoArray(Part.Covers, TEXT(";"), true);
        }
    }
    for (const FPart& Part : Parts)
    {
        for (const FPart& Other : Parts)
        {
            if (Other.Layer <= Part.Layer || Other.Hash == Part.Hash) continue;
            for (const FString& Region : Other.Covers)
            {
                OutRegions.FindOrAdd(Part.Hash).Add(Region);
            }
        }
    }
}

uint32 FAlbionHostBridge::GetEntityMorphParts(uint32 EntityAddress, TArray<uint32>& OutHashes, uint32& OutBuilt) const
{
    OutHashes.Reset();
    OutBuilt = 0;
    if (!FnGetEntityMorphParts || !IsGuestUp() || EntityAddress == 0u) return 0;
    uint32 Buf[64] = {};
    const uint32 Written = FnGetEntityMorphParts(EntityAddress, Buf, 64u, &OutBuilt);
    if (Written > 0)
    {
        const uint32 Clamped = FMath::Min(Written, 64u);
        OutHashes.Append(Buf, Clamped);
    }
    return static_cast<uint32>(OutHashes.Num());
}

uint32 FAlbionHostBridge::GetEntityMeshParts(uint32 EntityAddress, TArray<uint32>& OutHashes, uint32& OutTotal) const
{
    OutHashes.Reset();
    OutTotal = 0;
    if (!FnGetEntityMeshParts || !IsGuestUp() || EntityAddress == 0u) return 0;
    uint32 Buf[64] = {};
    const uint32 Written = FnGetEntityMeshParts(EntityAddress, Buf, 64u, &OutTotal);
    if (Written > 0)
    {
        const uint32 Clamped = FMath::Min(Written, 64u);
        OutHashes.Append(Buf, Clamped);
    }
    return static_cast<uint32>(OutHashes.Num());
}

bool FAlbionHostBridge::GetEntityBoneNames(uint32 EntityAddress, TArray<FString>& OutNames) const
{
    OutNames.Reset();
    if (!FnGetEntityBoneNames || !IsGuestUp() || EntityAddress == 0u) return false;
    static constexpr uint32 MaxBones = 256u;
    static constexpr uint32 Stride = 64u;
    TArray<uint8> Buf;
    Buf.SetNumZeroed(MaxBones * Stride);
    const uint32 Count = FMath::Min(FnGetEntityBoneNames(EntityAddress, Buf.GetData(), Stride, MaxBones), MaxBones);
    if (Count == 0u) return false;
    OutNames.Reserve(Count);
    for (uint32 i = 0; i < Count; ++i)
    {
        const uint8* P = Buf.GetData() + i * Stride;
        int32 Len = 0;
        while (Len < static_cast<int32>(Stride) && P[Len] != 0) ++Len;
        FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(P), Len);
        OutNames.Emplace(Conv.Length(), Conv.Get());
    }
    return true;
}

bool FAlbionHostBridge::GetEntityPose(uint32 EntityAddress, TArray<float>& OutTransforms12, TArray<int32>& OutParents, uint32& OutSpace, bool& bOutTorn) const
{
    OutSpace = 0;
    bOutTorn = false;
    if (!FnGetEntityPose || !IsGuestUp() || EntityAddress == 0u) return false;
    static constexpr uint32 MaxBones = 256u;
    if (OutTransforms12.Num() < static_cast<int32>(MaxBones * 12u))
    {
        OutTransforms12.SetNumZeroed(MaxBones * 12u);
    }
    if (OutParents.Num() < static_cast<int32>(MaxBones))
    {
        OutParents.SetNumZeroed(MaxBones);
    }
    uint32 TornInt = 0;
    const uint32 Count = FMath::Min(
        FnGetEntityPose(EntityAddress, OutTransforms12.GetData(), OutParents.GetData(), MaxBones, &OutSpace, &TornInt),
        MaxBones);
    bOutTorn = TornInt != 0u;
    if (Count == 0u) return false;
    OutTransforms12.SetNum(Count * 12u, EAllowShrinking::No);
    OutParents.SetNum(Count, EAllowShrinking::No);
    return true;
}

bool FAlbionHostBridge::TryGetTimeOfDay(float& OutFraction, int32& OutDayCount, bool& bOutFrozen, int32& OutMoonPhase) const
{
    OutFraction = 0.5f;
    OutDayCount = 0;
    bOutFrozen = false;
    OutMoonPhase = 0;
    if (!FnGetTimeOfDay || !IsGuestUp()) return false;
    int32 FrozenInt = 0;
    if (FnGetTimeOfDay(&OutFraction, &OutDayCount, &FrozenInt, &OutMoonPhase) == 0)
    {
        return false;
    }
    bOutFrozen = FrozenInt != 0;
    return FMath::IsFinite(OutFraction);
}

bool FAlbionHostBridge::TryGetHeroVitals(FAlbionHeroVitals& OutVitals) const
{
    OutVitals = FAlbionHeroVitals{};
    if (!FnGetHeroVitals || !IsGuestUp()) return false;
    uint32 Words[17] = {};
    float Values[20] = {};
    const uint32 Hero = FnGetHeroVitals(Words, 17u, Values, 20u);
    if (Hero == 0) return false;
    OutVitals.Hero = Hero;
    OutVitals.Gold = static_cast<int32>(Words[0]);
    OutVitals.Renown = static_cast<int32>(Words[1]);
    OutVitals.bInvulnerable = (Words[2] & 1u) != 0u;
    OutVitals.bCantDie = (Words[2] & 2u) != 0u;
    OutVitals.Health = Values[0];
    OutVitals.BaseHealth = Values[1];
    OutVitals.MaxHealth = Values[2];
    OutVitals.Morality = Values[3];
    OutVitals.Purity = Values[4];
    OutVitals.Strength = Values[9];
    OutVitals.Skill = Values[10];
    OutVitals.Will = Values[11];
    for (int32 Pool = 0; Pool < 4; ++Pool)
    {
        OutVitals.ExperienceAvailable[Pool] = FMath::IsFinite(Values[12 + Pool]) ? Values[12 + Pool] : 0.0f;
        OutVitals.ExperienceEarned[Pool]    = FMath::IsFinite(Values[16 + Pool]) ? Values[16 + Pool] : 0.0f;
    }
    for (int32 Id = 1; Id <= 14; ++Id)
    {
        OutVitals.AbilityLevels[Id] = static_cast<int32>(Words[2 + Id]);
    }
    return true;
}

bool FAlbionHostBridge::TryGetHeroDerived(FAlbionHeroDerived& OutDerived) const
{
    OutDerived = FAlbionHeroDerived{};
    if (!FnGetHeroDerived || !IsGuestUp()) return false;
    uint32 Words[12] = {};
    float Values[26] = {};
    TArray<char> TitleBuf;
    TitleBuf.SetNumZeroed(64);
    TArray<char> DogBuf;
    DogBuf.SetNumZeroed(64);
    int32 Stats[124] = {};
    uint32 Tricks[32] = {};
    const int32 Known = FnGetHeroDerived(
        Words, 12u, Values, 26u,
        TitleBuf.GetData(), 64u, DogBuf.GetData(), 64u,
        Stats, 124u, Tricks, 32u);
    if (Known == 0) return false;

    OutDerived.bKnown = true;
    OutDerived.Morality    = FMath::IsFinite(Values[0]) ? Values[0] : 0.0f;
    OutDerived.MoralityMin = FMath::IsFinite(Values[1]) ? Values[1] : -1000.0f;
    OutDerived.MoralityMax = FMath::IsFinite(Values[2]) ? Values[2] : 1000.0f;
    OutDerived.Purity      = FMath::IsFinite(Values[3]) ? Values[3] : 0.0f;
    OutDerived.PurityMin   = FMath::IsFinite(Values[4]) ? Values[4] : -1000.0f;
    OutDerived.PurityMax   = FMath::IsFinite(Values[5]) ? Values[5] : 1000.0f;
    OutDerived.Renown      = static_cast<int32>(Words[1]);
    OutDerived.TitleTag    = DecodeUtf8CString(TitleBuf);
    for (int32 i = 0; i < 11; ++i)
    {
        OutDerived.Attractiveness[i] = FMath::IsFinite(Values[6 + i]) ? Values[6 + i] : 0.0f;
    }
    OutDerived.AttractivenessFraction = FMath::IsFinite(Values[17]) ? FMath::Clamp(Values[17], 0.0f, 1.0f) : 0.5f;
    OutDerived.bDogKnown    = (Words[2] != 0u);
    OutDerived.DogState     = static_cast<int32>(Words[3]);
    OutDerived.DogCombat    = static_cast<int32>(Words[5]);
    OutDerived.DogSearching = static_cast<int32>(Words[6]);
    OutDerived.DogName      = DecodeUtf8CString(DogBuf);
    OutDerived.DogNameKey   = Words[9];
    OutDerived.bStatsKnown  = (Words[8] != 0u);
    FMemory::Memcpy(OutDerived.Stats, Stats, sizeof(Stats));
    for (int32 i = 0; i < 6; ++i)
    {
        OutDerived.SpellDamage[i] = (FMath::IsFinite(Values[20 + i]) && Values[20 + i] > 0.0f) ? Values[20 + i] : 1.0f;
    }
    return true;
}

uint32 FAlbionHostBridge::GetCompletedQuests(TArray<FAlbionCompletedQuest>& OutQuests) const
{
    OutQuests.Reset();
    if (!FnGetCompletedQuests || !IsGuestUp()) return 0u;
    uint32 DummyRec = 0u;
    int32 DummyMoney = 0, DummyRenown = 0;
    const uint32 Total = FnGetCompletedQuests(0u, &DummyRec, &DummyMoney, &DummyRenown, nullptr, 0u);
    if (Total == 0u) return 0u;
    const uint32 Clamped = FMath::Min(Total, 128u);
    OutQuests.Reserve(Clamped);
    TArray<char> Buf;
    Buf.SetNumZeroed(128);
    for (uint32 i = 0; i < Clamped; ++i)
    {
        FMemory::Memzero(Buf.GetData(), Buf.Num());
        FAlbionCompletedQuest Q;
        FnGetCompletedQuests(i, &Q.Record, &Q.Money, &Q.Renown, Buf.GetData(), static_cast<uint32>(Buf.Num()));
        Q.Conclusion = DecodeUtf8CString(Buf);
        OutQuests.Add(MoveTemp(Q));
    }
    return static_cast<uint32>(OutQuests.Num());
}

uint32 FAlbionHostBridge::GetEntityGender(uint32 EntityAddress) const
{
    if (!FnGetEntityGender || !IsGuestUp() || EntityAddress == 0u) return 0u;
    return FnGetEntityGender(EntityAddress);
}

void FAlbionHostBridge::SetControllerState(
    uint32 UserIndex, bool bConnected, uint32 Buttons,
    uint32 LeftTrigger, uint32 RightTrigger,
    int32 ThumbLx, int32 ThumbLy, int32 ThumbRx, int32 ThumbRy) const
{
    if (FnSetControllerState && IsGuestUp())
    {
        FnSetControllerState(
            UserIndex, bConnected ? 1 : 0, Buttons,
            LeftTrigger, RightTrigger,
            ThumbLx, ThumbLy, ThumbRx, ThumbRy);
    }
}

void FAlbionHostBridge::PostMouseLook(float YawDegrees, float PitchDegrees) const
{
    if (FnPostMouseLook && IsGuestUp()) FnPostMouseLook(YawDegrees, PitchDegrees);
}

void FAlbionHostBridge::SetMouseLookDevice(bool bMouse) const
{
    if (FnSetMouseLookDevice && IsGuestUp()) FnSetMouseLookDevice(bMouse ? 1 : 0);
}

bool FAlbionHostBridge::IsRangedMouseAimActive() const
{
    if (!FnGetMouseLook || !IsGuestUp()) return false;
    // ABI 248 mouse-look state stores camera mode and the active ranged aim object.
    double State[19] = {};
    FnGetMouseLook(State, UE_ARRAY_COUNT(State));
    constexpr double RangedAimMode = 3.0;
    return State[11] == RangedAimMode && State[14] != 0.0;
}

bool FAlbionHostBridge::TryGetFrontEnd(FAlbionFrontEndState& OutState) const
{
    OutState = FAlbionFrontEndState{};
    if (!FnGetFrontEnd || !IsGuestUp()) return false;
    uint32 W[10] = {};
    if (FnGetFrontEnd(W) == 0) return false;
    OutState.bValid = true;
    OutState.GuiObject = W[0];
    OutState.ActiveScreen = W[1];
    OutState.ScreenKind = W[2];
    OutState.State = W[3];
    OutState.bCanPressA = W[4] != 0u;
    OutState.Cursor = W[5];
    OutState.SceneSlide = static_cast<int32>(W[6]);
    OutState.SlideCount = static_cast<int32>(W[7]);
    return true;
}

bool FAlbionHostBridge::PostModCommand(const FString& Line) const
{
    if (!FnPostModCommand || !IsGuestUp() || Line.IsEmpty()) return false;
    FTCHARToUTF8 Utf8(*Line);
    FnPostModCommand(reinterpret_cast<const uint8*>(Utf8.Get()), static_cast<uint32>(Utf8.Length()));
    return true;
}

void FAlbionHostBridge::DrainModEvents(TArray<TPair<int32, FString>>& OutEvents) const
{
    OutEvents.Reset();
    if (!FnDrainModEvents || !IsGuestUp()) return;
    TArray<uint8> Buf;
    Buf.SetNumUninitialized(64 * 1024);
    for (int32 Round = 0; Round < 64; ++Round)
    {
        const uint32 Written = FnDrainModEvents(Buf.GetData(), static_cast<uint32>(Buf.Num()));
        if (Written == 0u) break;
        FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(Buf.GetData()), static_cast<int32>(Written));
        const FString Text(Conv.Length(), Conv.Get());
        TArray<FString> Lines;
        Text.ParseIntoArray(Lines, TEXT("\n"));
        for (const FString& L : Lines)
        {
            int32 Tab = INDEX_NONE;
            if (!L.FindChar(TEXT('\t'), Tab) || Tab <= 0) continue;
            OutEvents.Add(TPair<int32, FString>(FCString::Atoi(*L.Left(Tab)), L.Mid(Tab + 1)));
        }
    }
}

void FAlbionHostBridge::DrainModErrors(TArray<FString>& OutErrors) const
{
    OutErrors.Reset();
    if (!FnDrainModErrors || !IsGuestUp()) return;
    TArray<uint8> Buf;
    Buf.SetNumUninitialized(32 * 1024);
    for (int32 Round = 0; Round < 8; ++Round)
    {
        const uint32 Written = FnDrainModErrors(Buf.GetData(), static_cast<uint32>(Buf.Num()));
        if (Written == 0u) break;
        FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(Buf.GetData()), static_cast<int32>(Written));
        const FString Text(Conv.Length(), Conv.Get());
        TArray<FString> Lines;
        Text.ParseIntoArray(Lines, TEXT("\n"));
        OutErrors.Append(Lines);
    }
}

bool FAlbionHostBridge::TryGetAchievementUnlocks(uint64 AfterSequence, TArray<FAlbionAchievementUnlock>& OutUnlocks) const
{
    OutUnlocks.Reset();
    if (!FnGetAchievementUnlocks || !IsGuestUp())
    {
        return false;
    }

    constexpr uint32 Capacity = 128;
    uint32 Ids[Capacity] = {};
    uint32 Users[Capacity] = {};
    uint64 Sequences[Capacity] = {};
    const uint32 Reported = FnGetAchievementUnlocks(AfterSequence, Ids, Users, Sequences, Capacity);
    const uint32 Count = FMath::Min(Reported, Capacity);
    OutUnlocks.Reserve(static_cast<int32>(Count));
    for (uint32 Index = 0; Index < Count; ++Index)
    {
        OutUnlocks.Add(FAlbionAchievementUnlock{Ids[Index], Users[Index], Sequences[Index]});
    }
    return true;
}

void FAlbionHostBridge::SetModEventMaskAll() const
{
    if (FnSetModEventMask) FnSetModEventMask(~0ull);
    if (FnSetModEventMaskHigh) FnSetModEventMaskHigh(~0ull);
}

void FAlbionHostBridge::SetWillLaunchOverride(int32 Spell, int32 MaxTier) const
{
    GWillLaunchOverride.Store(Spell < 0 ? -1 : (FMath::Clamp(MaxTier, 0, 4) << 3) | (Spell & 7));
    if (!IsLoaded() || !FnSetModVerdictHandler || !FnSetModVerdictMask) return;
    if (Spell >= 0)
    {
        FnSetModVerdictHandler(&WillChargeVerdict);
        FnSetModVerdictMask((1ull << 16) | (1ull << 17));
    }
    else
    {
        FnSetModVerdictMask(0);
        FnSetModVerdictHandler(nullptr);
    }
}

uint32 FAlbionHostBridge::PostFrontEndAction(const FString& ActionName) const
{
    if (!FnPostFrontEndAction || !IsGuestUp()) return 0;
    return FnPostFrontEndAction(TCHAR_TO_UTF8(*ActionName));
}

void FAlbionHostBridge::GetSaveCards(TArray<FAlbionSaveCard>& OutCards, uint32& OutCursor) const
{
    OutCards.Reset();
    OutCursor = 0;
    if (!FnGetSaveCards || !IsGuestUp()) return;
    TArray<char> Buf;
    Buf.SetNumZeroed(4096);
    uint32 BaseSlot = 0;
    const uint32 Count = FnGetSaveCards(&OutCursor, &BaseSlot, Buf.GetData(), static_cast<uint32>(Buf.Num()));
    int32 Pos = 0;
    for (uint32 i = 0; i < Count && Pos < Buf.Num(); ++i)
    {
        int32 End = Pos;
        while (End < Buf.Num() && Buf[End] != '\0') ++End;
        FUTF8ToTCHAR Conv(Buf.GetData() + Pos, End - Pos);
        FAlbionSaveCard Card;
        Card.Index = static_cast<int32>(i);
        Card.Description = FString(Conv.Length(), Conv.Get());
        OutCards.Add(MoveTemp(Card));
        Pos = End + 1;
    }

    if (FnGetSaveCardNames && OutCards.Num() > 0)
    {
        TArray<char> NameBuf;
        NameBuf.SetNumZeroed(4096);
        const uint32 NameCount = FnGetSaveCardNames(NameBuf.GetData(), static_cast<uint32>(NameBuf.Num()));
        int32 NPos = 0;
        for (uint32 i = 0; i < NameCount && i < static_cast<uint32>(OutCards.Num()) && NPos < NameBuf.Num(); ++i)
        {
            int32 End = NPos;
            while (End < NameBuf.Num() && NameBuf[End] != '\0') ++End;
            FUTF8ToTCHAR Conv(NameBuf.GetData() + NPos, End - NPos);
            OutCards[static_cast<int32>(i)].FolderName = FString(Conv.Length(), Conv.Get());
            NPos = End + 1;
        }
    }
}

bool FAlbionHostBridge::TryGetShopFront(FAlbionShopFrontState& OutShop) const
{
    OutShop = FAlbionShopFrontState{};
    if (!FnGetShopFront || !IsGuestUp()) return false;
    uint32 Words[11] = {};
    char TextBuf[512] = {};
    if (FnGetShopFront(Words, 11u, TextBuf, static_cast<uint32>(sizeof(TextBuf))) == 0u)
    {
        return false;
    }
    auto BitsToFloat = [](uint32 B) -> float
    {
        float F = 0.0f;
        FMemory::Memcpy(&F, &B, sizeof(float));
        return FMath::IsFinite(F) ? F : 0.0f;
    };
    FString Pieces[4];
    int32 At = 0;
    for (int32 i = 0; i < 4 && At < static_cast<int32>(sizeof(TextBuf)); ++i)
    {
        int32 End = At;
        while (End < static_cast<int32>(sizeof(TextBuf)) && TextBuf[End] != '\0') ++End;
        FUTF8ToTCHAR Conv(TextBuf + At, End - At);
        Pieces[i] = FString(Conv.Length(), Conv.Get());
        At = End + 1;
    }
    const uint32 Flags = Words[1];
    OutShop.bKnown = true;
    OutShop.bTrader = (Flags & 1u) != 0u;
    OutShop.bCrier = (Flags & 2u) != 0u;
    OutShop.bHasKeeperName = (Flags & 4u) != 0u;
    OutShop.bOwner = (Flags & 8u) != 0u;
    OutShop.bSaleKnown = (Flags & 16u) != 0u;
    OutShop.Stars = BitsToFloat(Words[2]);
    OutShop.Wealth = BitsToFloat(Words[3]);
    OutShop.OwnerDiscount = BitsToFloat(Words[4]);
    OutShop.Love = BitsToFloat(Words[5]);
    OutShop.Hate = BitsToFloat(Words[6]);
    OutShop.Fear = BitsToFloat(Words[7]);
    OutShop.Special = BitsToFloat(Words[8]);
    OutShop.SaleFactor = BitsToFloat(Words[9]);
    OutShop.SaleDays = static_cast<int32>(Words[10]);
    OutShop.NameKey = MoveTemp(Pieces[0]);
    OutShop.AnecdoteKey = MoveTemp(Pieces[1]);
    OutShop.KeeperName = MoveTemp(Pieces[2]);
    OutShop.TitleKey = MoveTemp(Pieces[3]);
    return true;
}

void FAlbionHostBridge::SetShopPrice(uint32 Ticket, bool bSell) const
{
    if (!FnSetShopPrice || !IsGuestUp()) return;
    FnSetShopPrice(Ticket, bSell ? 1u : 0u);
}

bool FAlbionHostBridge::TryGetShopPrice(uint32& OutTicket, int32& OutPrice, uint32& OutRecord) const
{
    OutTicket = 0u;
    OutPrice = 0;
    OutRecord = 0u;
    if (!FnGetShopPrice || !IsGuestUp()) return false;
    return FnGetShopPrice(&OutTicket, &OutPrice, &OutRecord) != 0u;
}

int32 FAlbionHostBridge::GetItemCount(int32 Player, uint32 DefinitionHash) const
{
    if (!FnGetItemCount || !IsGuestUp() || DefinitionHash == 0u) return 0;
    return FnGetItemCount(Player, DefinitionHash);
}

bool FAlbionHostBridge::TryGetCrimeScreen(FAlbionCrimeScreenState& OutCrime) const
{
    OutCrime = FAlbionCrimeScreenState{};
    if (!FnGetCrimeScreen || !IsGuestUp()) return false;
    int32 Fine = 0;
    uint32 Flags = 0;
    char ChargeBuf[512] = {};
    char ServiceBuf[512] = {};
    if (FnGetCrimeScreen(&Fine, &Flags, ChargeBuf, static_cast<uint32>(sizeof(ChargeBuf)),
            ServiceBuf, static_cast<uint32>(sizeof(ServiceBuf))) == 0)
    {
        return false;
    }
    ChargeBuf[sizeof(ChargeBuf) - 1] = '\0';
    ServiceBuf[sizeof(ServiceBuf) - 1] = '\0';
    OutCrime.bKnown = true;
    OutCrime.Fine = Fine;
    OutCrime.bCanPay = (Flags & 1u) != 0u;
    OutCrime.bCanServe = (Flags & 2u) != 0u;
    OutCrime.Charge = UTF8_TO_TCHAR(ChargeBuf);
    OutCrime.Service = UTF8_TO_TCHAR(ServiceBuf);
    return true;
}

bool FAlbionHostBridge::TryGetRealEstate(FAlbionRealEstateState& OutEstate) const
{
    OutEstate = FAlbionRealEstateState{};
    if (!FnGetRealEstate || !IsGuestUp()) return false;
    uint32 Words[15] = {};
    char OccupantBuf[128] = {};
    if (FnGetRealEstate(Words, 15u, OccupantBuf, static_cast<uint32>(sizeof(OccupantBuf))) == 0u)
    {
        return false;
    }
    OccupantBuf[sizeof(OccupantBuf) - 1] = '\0';
    OutEstate.bKnown = true;
    OutEstate.Record = Words[0];
    OutEstate.TypeMask = Words[1];
    OutEstate.bOwned = (Words[2] != 0u);
    OutEstate.bHasTenant = (Words[3] != 0u);
    OutEstate.Value = static_cast<int32>(Words[4]);
    OutEstate.Economy = static_cast<int32>(Words[5]);
    OutEstate.Decoration = static_cast<int32>(Words[6]);
    OutEstate.Income = static_cast<int32>(Words[7]);
    OutEstate.SalePrice = static_cast<int32>(Words[8]);
    OutEstate.SellingFees = static_cast<int32>(Words[9]);
    OutEstate.NotVacant = static_cast<int32>(Words[10]);
    OutEstate.OwnerKilled = static_cast<int32>(Words[11]);
    OutEstate.HeroOpinion = static_cast<int32>(Words[12]);
    OutEstate.BonusesRecord = Words[13];
    OutEstate.Occupant = UTF8_TO_TCHAR(OccupantBuf);
    OutEstate.TitleRecord = Words[14];
    return true;
}

bool FAlbionHostBridge::TryGetLoadingScreen(FAlbionLoadingScreenInfo& OutInfo) const
{
    OutInfo = FAlbionLoadingScreenInfo{};
    if (!FnGetLoadingScreen || !IsGuestUp()) return false;
    uint32 Req = 0, Done = 0;
    if (FnGetLoadingScreen(&OutInfo.Manager, &OutInfo.Screen, &OutInfo.Fade, &Req, &Done) == 0)
    {
        return false;
    }
    OutInfo.bRequested = Req != 0;
    OutInfo.bDone = Done != 0;
    return true;
}

FString FAlbionHostBridge::GetLoadingScreenArtName() const
{
    if (!FnGetLoadingScreenArt || !IsGuestUp()) return FString();
    TArray<char> Buf;
    Buf.SetNumZeroed(128);
    uint32 Type = 0, Body = 0;
    const uint32 Ok = FnGetLoadingScreenArt(&Type, &Body, Buf.GetData(), 128u);
    if (Ok == 0 && Body == 0) return FString();
    return DecodeUtf8CString(Buf);
}

bool FAlbionHostBridge::TryGetLoadingScreenLayout(FAlbionLoadingScreenLayout& OutLayout) const
{
    OutLayout = FAlbionLoadingScreenLayout{};
    if (!FnGetLoadingScreenLayout || !IsGuestUp()) return false;
    uint32 W[8] = {};
    if (FnGetLoadingScreenLayout(W) == 0) return false;
    OutLayout.bFixedArt = W[0] != 0;
    OutLayout.bQuitFade = W[1] != 0;
    OutLayout.bNarrow = W[2] != 0;
    return true;
}

bool FAlbionHostBridge::TryGetLoadingScreenText(FAlbionLoadingScreenText& OutText) const
{
    OutText = FAlbionLoadingScreenText{};
    if (!FnGetLoadingScreenText || !IsGuestUp()) return false;
    uint32 W[8] = {};
    char Buf[512] = {};
    if (FnGetLoadingScreenText(W, Buf, 512u) == 0) return false;
    OutText.TipIndex = static_cast<int32>(W[0]);
    OutText.TipCount = static_cast<int32>(W[1]);
    OutText.TipKey = W[2];
    OutText.SpinnerFrame = W[3];
    OutText.bTipsEnabled = W[4] != 0;
    OutText.bBannerEnabled = W[5] != 0;
    Buf[511] = 0;
    const int32 LevelLen = static_cast<int32>(FCStringAnsi::Strlen(Buf));
    OutText.LevelName = UTF8_TO_TCHAR(Buf);
    if (LevelLen + 1 < 511)
    {
        OutText.Overlay = UTF8_TO_TCHAR(Buf + LevelLen + 1);
    }
    return true;
}

bool FAlbionHostBridge::TryGetInGameScreen(uint32& OutScreenId, uint32& OutCursor) const
{
    OutScreenId = 0;
    OutCursor = 0;
    if (!FnGetInGameScreen || !IsGuestUp()) return false;
    // HostBridge.cs allocates 36 uint32 words; use 64 for safety margin.
    uint32 W[64] = {};
    if (FnGetInGameScreen(W) == 0) return false;
    OutScreenId = W[2];
    OutCursor = W[5];
    return true;
}

bool FAlbionHostBridge::TryGetInGameScreens(FAlbionInGameScreens& OutScreens) const
{
    OutScreens = FAlbionInGameScreens{};
    if (!FnGetInGameScreen || !IsGuestUp()) return false;
    uint32 W[64] = {};
    if (FnGetInGameScreen(W) == 0) return false;
    OutScreens.ActiveScreenId = W[3];
    for (int32 Id = 0; Id < 30; ++Id)
    {
        if (W[4 + Id] != 0u)
        {
            OutScreens.PresentationToScreenId.Add(W[4 + Id], Id);
        }
    }
    if (W[35] != 0u)
    {
        OutScreens.PresentationToScreenId.Add(W[35], static_cast<int32>(W[34]));
    }
    return true;
}

uint32 FAlbionHostBridge::GetFrontEndPresentation() const
{
    return (FnFrontEndPresentation && IsGuestUp()) ? FnFrontEndPresentation() : 0u;
}

uint32 FAlbionHostBridge::TakeToldStatements(TArray<FAlbionToldStatement>& OutStatements) const
{
    OutStatements.Reset();
    if (!FnTakeToldStatements || !IsGuestUp()) return 0u;
    constexpr uint32 BufWords = 6u * 2048u;
    TArray<uint32> Buf;
    Buf.SetNumUninitialized(BufWords);
    for (int32 Round = 0; Round < 8; ++Round)
    {
        const uint32 Count = FnTakeToldStatements(Buf.GetData(), BufWords);
        if (Count == 0u) break;
        const uint32 SafeCount = FMath::Min(Count, BufWords / 6u);
        OutStatements.Reserve(OutStatements.Num() + static_cast<int32>(SafeCount));
        for (uint32 r = 0; r < SafeCount; ++r)
        {
            const uint32 At = r * 6u;
            FAlbionToldStatement S;
            S.Kind = Buf[At + 0];
            S.Presentation = Buf[At + 1];
            S.RootOrSerial = Buf[At + 2];
            S.OrdinalWord = Buf[At + 3];
            S.A = Buf[At + 4];
            S.B = Buf[At + 5];
            OutStatements.Add(S);
        }
        if (SafeCount * 6u < BufWords) break;
    }
    return static_cast<uint32>(OutStatements.Num());
}

uint32 FAlbionHostBridge::TakeToldTexts(TArray<FAlbionToldText>& OutTexts) const
{
    OutTexts.Reset();
    if (!FnTakeToldTexts || !IsGuestUp()) return 0u;
    constexpr uint32 WordsCap = 4u * 256u;
    constexpr uint32 UnitsCap = 64u * 1024u;
    TArray<uint32> Words;
    TArray<uint16> Units;
    Words.SetNumUninitialized(WordsCap);
    Units.SetNumUninitialized(UnitsCap);
    for (int32 Round = 0; Round < 8; ++Round)
    {
        const uint32 Count = FnTakeToldTexts(Words.GetData(), WordsCap, Units.GetData(), UnitsCap);
        if (Count == 0u) break;
        const uint32 SafeCount = FMath::Min(Count, WordsCap / 4u);
        uint32 UnitPos = 0u;
        OutTexts.Reserve(OutTexts.Num() + static_cast<int32>(SafeCount));
        for (uint32 r = 0; r < SafeCount; ++r)
        {
            const uint32 At = r * 4u;
            const uint32 Len = Words[At + 3];
            FAlbionToldText T;
            T.Presentation = Words[At + 0];
            T.RootOrSerial = Words[At + 1];
            T.OrdinalWord = Words[At + 2];
            if (Len > 0u && UnitPos + Len <= UnitsCap)
            {
                T.Text.Reserve(static_cast<int32>(Len));
                for (uint32 c = 0; c < Len; ++c)
                {
                    T.Text.AppendChar(static_cast<TCHAR>(Units[UnitPos + c]));
                }
            }
            UnitPos += Len;
            OutTexts.Add(MoveTemp(T));
        }
        if (SafeCount * 4u < WordsCap) break;
    }
    return static_cast<uint32>(OutTexts.Num());
}

bool FAlbionHostBridge::TryGetToldHeadlessFile(uint32 Presentation, uint32 Serial, FString& OutFile) const
{
    OutFile.Reset();
    if (!FnToldHeadlessFile || !IsGuestUp() || Presentation == 0u) return false;
    TArray<char> Buf;
    Buf.SetNumZeroed(512);
    const uint32 Len = FnToldHeadlessFile(Presentation, Serial, Buf.GetData(), static_cast<uint32>(Buf.Num() - 1));
    if (Len == 0u) return false;
    const uint32 SafeLen = FMath::Min<uint32>(Len, static_cast<uint32>(Buf.Num() - 1));
    FUTF8ToTCHAR Conv(Buf.GetData(), static_cast<int32>(SafeLen));
    OutFile = FString(Conv.Length(), Conv.Get());
    return !OutFile.IsEmpty();
}

bool FAlbionHostBridge::TryGetToldHeadlessElement(uint32 Presentation, uint32 Serial, uint32 Id, uint32& OutParentId, uint32& OutNameHash) const
{
    OutParentId = 0u;
    OutNameHash = 0u;
    if (!FnToldHeadlessElement || !IsGuestUp() || Presentation == 0u) return false;
    return FnToldHeadlessElement(Presentation, Serial, Id, &OutParentId, &OutNameHash) != 0u;
}

bool FAlbionHostBridge::TryGetPauseState(uint32& OutScreenId, uint32& OutModalId, uint32& OutModalMode, uint32& OutCurrentTab) const
{
    OutScreenId = OutModalId = OutModalMode = OutCurrentTab = 0;
    if (!FnGetPauseState || !IsGuestUp()) return false;
    return FnGetPauseState(&OutScreenId, &OutModalId, &OutModalMode, &OutCurrentTab) != 0;
}

uint32 FAlbionHostBridge::PauseTabsAvailable() const
{
    return (FnPauseTabsAvailable && IsGuestUp()) ? FnPauseTabsAvailable() : 0xFFFFu;
}

bool FAlbionHostBridge::PauseTabSelect(uint32 Tab) const
{
    return FnPauseTabSelect && IsGuestUp() && FnPauseTabSelect(Tab) != 0;
}

bool FAlbionHostBridge::TryGetMenuBox(FAlbionMenuBoxState& OutBox) const
{
    OutBox = FAlbionMenuBoxState{};
    if (!FnGetMenuBox || !IsGuestUp()) return false;
    uint32 Selected = 0, Flags = 0, Enabled = 0;
    const uint32 Count = FnGetMenuBox(&Selected, &Flags, &Enabled);
    if (Count == 0u) return false;
    OutBox.Count = static_cast<int32>(Count);
    OutBox.Selected = static_cast<int32>(Selected);
    OutBox.bOpen = (Flags & 1u) != 0u;
    OutBox.bModal = (Flags & 2u) != 0u;
    OutBox.bHasBack = (Flags & 4u) != 0u;
    OutBox.EnabledMask = Enabled;
    return true;
}

void FAlbionHostBridge::GetMenuRows(TArray<FAlbionMenuRow>& OutRows, uint64& OutGeneration) const
{
    OutRows.Reset();
    OutGeneration = 0;
    if (!FnGetMenuRow || !IsGuestUp()) return;

    TArray<char> NameBuf;
    TArray<char> ParentBuf;
    TArray<char> LabelBuf;
    NameBuf.SetNumZeroed(128);
    ParentBuf.SetNumZeroed(128);
    LabelBuf.SetNumZeroed(192);

    uint32 FirstId = 0;
    int32 FirstType = 0, FirstRating = 0;
    const uint32 Total = FnGetMenuRow(
        0u, NameBuf.GetData(), 128u, ParentBuf.GetData(), 128u,
        &FirstId, &FirstType, &OutGeneration, &FirstRating);
    if (Total == 0u) return;

    // Match the SDK host snapshot limit so later inventory folders retain their rows.
    constexpr uint32 MaxMenuRows = 104u;
    const uint32 Clamped = FMath::Min(Total, MaxMenuRows);
    OutRows.Reserve(Clamped);

    auto AppendRow = [&](uint32 Idx, uint32 Id, int32 EventType, int32 Rating)
    {
        FAlbionMenuRow Row;
        Row.Name = DecodeUtf8CString(NameBuf);
        Row.Parent = DecodeUtf8CString(ParentBuf);
        Row.Id = Id;
        Row.EventType = EventType;
        Row.Rating = Rating;
        if (FnGetMenuRowLabel)
        {
            FMemory::Memzero(LabelBuf.GetData(), LabelBuf.Num());
            FnGetMenuRowLabel(Idx, LabelBuf.GetData(), 192u);
            Row.Label = DecodeUtf8CString(LabelBuf);
        }
        OutRows.Add(MoveTemp(Row));
    };

    AppendRow(0u, FirstId, FirstType, FirstRating);
    for (uint32 i = 1u; i < Clamped; ++i)
    {
        FMemory::Memzero(NameBuf.GetData(), NameBuf.Num());
        FMemory::Memzero(ParentBuf.GetData(), ParentBuf.Num());
        uint32 Id = 0;
        int32 Type = 0, Rating = 0;
        uint64 DummyGen = 0;
        FnGetMenuRow(i, NameBuf.GetData(), 128u, ParentBuf.GetData(), 128u, &Id, &Type, &DummyGen, &Rating);
        AppendRow(i, Id, Type, Rating);
    }
}

uint32 FAlbionHostBridge::GetMenuScreenId() const
{
    return (FnGetMenuScreenId && IsGuestUp()) ? FnGetMenuScreenId() : 0u;
}

void FAlbionHostBridge::SetHighlightedRow(uint32 Screen, int32 EventType, int32 Id, const FString& Name, const FString& Label) const
{
    if (FnSetHighlightedRow && IsGuestUp())
    {
        FnSetHighlightedRow(Screen, EventType, Id, TCHAR_TO_UTF8(*Name), TCHAR_TO_UTF8(*Label));
    }
}

void FAlbionHostBridge::SetListFoldDepth(uint32 Screen, uint32 Depth) const
{
    if (FnSetListFoldDepth && IsGuestUp())
    {
        FnSetListFoldDepth(Screen, Depth);
    }
}

uint32 FAlbionHostBridge::ScreenAction(uint32 Code) const
{
    return PostFrontEndAction(FString::Printf(TEXT("ScreenAction:%u"), Code));
}

uint32 FAlbionHostBridge::MenuEvent(const FString& Name, int32 EventType, uint32 Id) const
{
    return PostFrontEndAction(FString::Printf(TEXT("MenuEvent:%s:%d:%u"), *Name, EventType, Id));
}

bool FAlbionHostBridge::TryGetOptionsSliders(FAlbionOptionsSliders& OutSliders) const
{
    OutSliders = FAlbionOptionsSliders{};
    if (!FnGetOptionsSliders || !IsGuestUp()) return false;
    uint32 Speaker = 0;
    if (FnGetOptionsSliders(&OutSliders.Gamma, &OutSliders.Sfx, &OutSliders.Music, &OutSliders.Speech, &Speaker) == 0)
    {
        return false;
    }
    OutSliders.bValid = true;
    OutSliders.Speaker = static_cast<int32>(Speaker);
    return true;
}

bool FAlbionHostBridge::TryGetGameOptions(FAlbionGameOptions& OutOptions) const
{
    OutOptions = FAlbionGameOptions{};
    if (!FnGetOptions || !IsGuestUp()) return false;
    uint32 Words[6] = {};
    float Breadcrumb = 1.0f;
    if (FnGetOptions(Words, 6u, &Breadcrumb) == 0)
    {
        return false;
    }
    OutOptions.bKnown = true;
    OutOptions.bSubtitles = (Words[1] != 0u);
    OutOptions.bTutorialBoxes = (Words[2] != 0u);
    OutOptions.MultiplayerOrbs = static_cast<int32>(Words[3]);
    OutOptions.bAutoJoinable = (Words[4] != 0u);
    OutOptions.bInvertCamera = (Words[5] != 0u);
    OutOptions.Breadcrumb = FMath::IsFinite(Breadcrumb) ? Breadcrumb : 1.0f;
    return true;
}

bool FAlbionHostBridge::TryGetOptionsPage(uint32 PageIndex, FAlbionOptionsPageState& OutPage) const
{
    OutPage = FAlbionOptionsPageState{};
    if (!FnGetOptionsPage || !IsGuestUp()) return false;
    constexpr uint32 Cap = 8u;
    int32 Cursor = -1;
    int32 Indices[Cap] = {};
    float Values[Cap] = {};
    const uint32 Rows = FnGetOptionsPage(PageIndex, &Cursor, Indices, Values, Cap);
    if (Rows == 0u) return false;
    const uint32 Count = FMath::Min(Rows, Cap);
    OutPage.bKnown = true;
    OutPage.Cursor = Cursor;
    OutPage.Indices.SetNum(Count);
    OutPage.Values.SetNum(Count);
    for (uint32 i = 0; i < Count; ++i)
    {
        OutPage.Indices[i] = Indices[i];
        OutPage.Values[i] = FMath::IsFinite(Values[i]) ? Values[i] : 0.0f;
    }
    return true;
}

uint32 FAlbionHostBridge::TakeGuiNativeCalls(TArray<FAlbionGuiNativeCall>& OutCalls) const
{
    OutCalls.Reset();
    if (!FnTakeGuiNativeCalls || !IsGuestUp()) return 0u;

    TArray<uint8> TextBuf;
    TArray<uint8> KindsBuf;
    TextBuf.SetNumZeroed(64 * 1024);
    KindsBuf.SetNumZeroed(4096);

    const uint32 Count = FnTakeGuiNativeCalls(
        TextBuf.GetData(), static_cast<uint32>(TextBuf.Num()),
        KindsBuf.GetData(), static_cast<uint32>(KindsBuf.Num()),
        256u);
    if (Count == 0u) return 0u;

    int32 At = 0;
    int32 KindAt = 0;
    auto NextStr = [&]() -> FString
    {
        const int32 Start = At;
        while (At < TextBuf.Num() && TextBuf[At] != 0) ++At;
        FString Out;
        if (At > Start)
        {
            FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(TextBuf.GetData() + Start), At - Start);
            Out = FString(Conv.Length(), Conv.Get());
        }
        if (At < TextBuf.Num()) ++At;
        return Out;
    };

    OutCalls.Reserve(Count);
    for (uint32 Rec = 0; Rec < Count && KindAt < KindsBuf.Num(); ++Rec)
    {
        FAlbionGuiNativeCall Call;
        Call.Name = NextStr();
        const int32 Arity = static_cast<int32>(KindsBuf[KindAt++]);
        Call.Args.Reserve(Arity);
        Call.ArgKinds.Reserve(Arity);
        for (int32 i = 0; i < Arity && KindAt < KindsBuf.Num(); ++i)
        {
            const uint8 Kind = KindsBuf[KindAt++];
            const FString Val = NextStr();
            Call.ArgKinds.Add(Kind);
            Call.Args.Add(Val);
            if (Kind == 5u) // Table: count field followed by (name, kind, value) per entry
            {
                const int32 Fields = FCString::Atoi(*Val);
                for (int32 f = 0; f < Fields && KindAt < KindsBuf.Num(); ++f)
                {
                    (void)NextStr(); // field name
                    ++KindAt;        // field kind
                    (void)NextStr(); // field value
                }
            }
        }
        OutCalls.Add(MoveTemp(Call));
    }
    return static_cast<uint32>(OutCalls.Num());
}

bool FAlbionHostBridge::TryGetSubtitles(bool& bOutEnabled) const
{
    bOutEnabled = false;
    if (!FnGetSubtitles || !IsGuestUp()) return false;
    const int32 Val = FnGetSubtitles();
    if (Val == 0 || Val == 1)
    {
        bOutEnabled = (Val == 1);
        return true;
    }
    return false;
}

void FAlbionHostBridge::GetMapMarkers(TArray<FAlbionMapMarker>& OutMarkers) const
{
    OutMarkers.Reset();
    if (!FnGetMapMarkers || !IsGuestUp()) return;
    static const TCHAR* MarkerKinds[3] = { TEXT("Quest"), TEXT("QuestExit"), TEXT("QuestGiver") };
    uint32 Tokens[8] = {};
    float Values[8 * 10] = {};
    const uint32 Count = FMath::Min(FnGetMapMarkers(Tokens, Values, 8u), 8u);
    for (uint32 i = 0; i < Count; ++i)
    {
        if (Tokens[i] < 3u)
        {
            FAlbionMapMarker M;
            M.Kind = MarkerKinds[Tokens[i]];
            M.GuestPos = FVector(Values[i * 10 + 0], Values[i * 10 + 1], Values[i * 10 + 2]);
            OutMarkers.Add(MoveTemp(M));
        }
    }
}

bool FAlbionHostBridge::TryGetWorldMapRegion(FAlbionWorldMapRegion& OutRegion) const
{
    OutRegion = FAlbionWorldMapRegion{};
    if (!FnGetWorldMapRegion || !IsGuestUp()) return false;

    TArray<char> Name, Dist, Travel, Counts, Merchants, LevelName, Scenario;
    Name.SetNumZeroed(64);
    Dist.SetNumZeroed(64);
    Travel.SetNumZeroed(64);
    Counts.SetNumZeroed(256);
    Merchants.SetNumZeroed(512);
    LevelName.SetNumZeroed(64);
    Scenario.SetNumZeroed(64);

    uint32 Index = 0, LevelKey = 0;
    int32 Stars = 0;
    const uint32 Total = FnGetWorldMapRegion(
        &Index, Name.GetData(), 64u, Dist.GetData(), 64u,
        Travel.GetData(), 64u, Counts.GetData(), 256u,
        Merchants.GetData(), 512u, &Stars,
        LevelName.GetData(), 64u, &LevelKey, Scenario.GetData(), 64u);
    if (Total == 0u) return false;

    OutRegion.Count = Total;
    OutRegion.Index = Index;
    OutRegion.Name = DecodeUtf8CString(Name);
    OutRegion.Distance = DecodeUtf8CString(Dist);
    OutRegion.Travel = DecodeUtf8CString(Travel);
    OutRegion.Merchants = DecodeUtf8CString(Merchants);
    OutRegion.Stars = Stars;
    OutRegion.LevelName = DecodeUtf8CString(LevelName);
    OutRegion.LevelKey = LevelKey;
    OutRegion.Scenario = DecodeUtf8CString(Scenario);

    TArray<FString> Parts;
    DecodeUtf8CString(Counts).ParseIntoArray(Parts, TEXT("\t"), false);
    auto GetPart = [&](int32 Idx) -> FString { return Parts.IsValidIndex(Idx) ? Parts[Idx] : FString(); };
    OutRegion.Fine       = GetPart(0);
    OutRegion.Owned      = GetPart(1);
    OutRegion.Chests     = GetPart(2);
    OutRegion.Digspots   = GetPart(3);
    OutRegion.Divespots  = GetPart(4);
    OutRegion.Gargoyles  = GetPart(5);
    OutRegion.SilverKeys = GetPart(6);
    return !OutRegion.Name.IsEmpty();
}

void FAlbionHostBridge::SetWorldMapRegion(uint32 RegionIndex) const
{
    if (FnSetWorldMapRegion && IsGuestUp())
    {
        FnSetWorldMapRegion(RegionIndex);
    }
}

bool FAlbionHostBridge::TryGetSaveState(FAlbionSaveState& OutState) const
{
    OutState = FAlbionSaveState{};
    if (!FnGetSaveState || !IsGuestUp()) return false;
    uint32 SignedIn = 0, Limit = 0;
    int32 Count = -1;
    FnGetSaveState(&SignedIn, &Count, &Limit);
    OutState.bSignedIn = SignedIn != 0u;
    OutState.Count = Count;
    OutState.Limit = static_cast<int32>(Limit);
    return true;
}

void FAlbionHostBridge::RefreshSaveState() const
{
    if (FnRefreshSaveState && IsGuestUp()) FnRefreshSaveState();
}

uint32 FAlbionHostBridge::GetClassicLights(TArray<FAlbionClassicLight>& OutLights) const
{
    OutLights.Reset();
    if (!FnGetClassicLights || !IsGuestUp()) return 0u;
    constexpr uint32 MaxLights = 64u;
    constexpr uint32 Stride = 20u;
    TArray<float> Raw;
    Raw.SetNumZeroed(MaxLights * Stride);
    const uint32 Count = FMath::Min(FnGetClassicLights(Raw.GetData(), MaxLights * Stride), MaxLights);
    OutLights.Reserve(Count);
    for (uint32 i = 0; i < Count; ++i)
    {
        const float* R = Raw.GetData() + i * Stride;
        if (!FMath::IsFinite(R[0]) || !FMath::IsFinite(R[1]) || !FMath::IsFinite(R[2])) continue;
        FAlbionClassicLight L;
        L.GuestPos = FVector(R[0], R[1], R[2]);
        L.Radius = R[3];
        L.Color = FLinearColor(
            FMath::Clamp(R[4], 0.0f, 4.0f),
            FMath::Clamp(R[5], 0.0f, 4.0f),
            FMath::Clamp(R[6], 0.0f, 4.0f), 1.0f);
        L.Intensity = FMath::IsFinite(R[7]) ? R[7] : 0.0f;
        L.GuestDir = FVector(R[8], R[9], R[10]);
        L.Type = static_cast<int32>(R[11]);
        L.Range = FMath::IsFinite(R[12]) ? R[12] : R[3];
        L.ConeAngle = R[13];
        L.RangeScale = (FMath::IsFinite(R[14]) && R[14] > 0.01f) ? R[14] : 1.0f;
        L.Flags = static_cast<int32>(R[15]);
        FMemory::Memcpy(&L.Zone, &R[16], sizeof(uint32));
        L.Index = static_cast<int32>(R[17]);
        OutLights.Add(L);
    }
    return static_cast<uint32>(OutLights.Num());
}

bool FAlbionHostBridge::TryGetClassicFrame(FAlbionClassicFrame& OutFrame) const
{
    OutFrame = FAlbionClassicFrame{};
    if (!FnGetClassicFrame || !IsGuestUp()) return false;
    float Raw[148] = {};
    const uint32 Written = FnGetClassicFrame(Raw, 148u);
    if (Written < 148u) return false;

    // Layout per Engine_ClassicFeed.cs (Fable 2):
    // [0..2]=fallback ambient, [4..6]=fallback sun dir, [8..10]=fallback lightmap, [12..14]=fallback darkening
    // [16..35]=5-row atmosphere block (Rayleigh, Mie, ...), [36 + idx*4]=theme block (idx 2=ambient, 3=lightmap, 4=darkening)
    // [132..134]=sun colour, [136..138]=sun dir, [144..146]=wind dir, [147]=wind speed
    const auto IsValidVec3 = [](float X, float Y, float Z)
    {
        return FMath::IsFinite(X) && FMath::IsFinite(Y) && FMath::IsFinite(Z);
    };
    const bool bTheme =
        (Raw[36 + 2 * 4 + 0] != 0.0f || Raw[36 + 2 * 4 + 1] != 0.0f || Raw[36 + 2 * 4 + 2] != 0.0f ||
         Raw[36 + 3 * 4 + 0] != 0.0f || Raw[36 + 3 * 4 + 1] != 0.0f || Raw[36 + 3 * 4 + 2] != 0.0f);

    const int32 AmbOff = bTheme ? (36 + 2 * 4) : 0;
    const int32 LmOff  = bTheme ? (36 + 3 * 4) : 8;
    const int32 DkOff  = bTheme ? (36 + 4 * 4) : 12;

    OutFrame.bValid = true;
    OutFrame.bHasScene = bTheme;
    OutFrame.bHasSunTwin = FMath::IsFinite(Raw[135]) && (Raw[135] != 0.0f);
    if (IsValidVec3(Raw[36], Raw[37], Raw[38]))
    {
        OutFrame.ThemeMainLightColor = FLinearColor(
            FMath::Clamp(Raw[36], 0.0f, 8.0f),
            FMath::Clamp(Raw[37], 0.0f, 8.0f),
            FMath::Clamp(Raw[38], 0.0f, 8.0f), 1.0f);
    }
    if (IsValidVec3(Raw[AmbOff], Raw[AmbOff + 1], Raw[AmbOff + 2]))
    {
        OutFrame.AmbientColor = FLinearColor(
            FMath::Clamp(Raw[AmbOff], 0.0f, 4.0f),
            FMath::Clamp(Raw[AmbOff + 1], 0.0f, 4.0f),
            FMath::Clamp(Raw[AmbOff + 2], 0.0f, 4.0f), 1.0f);
    }
    if (IsValidVec3(Raw[LmOff], Raw[LmOff + 1], Raw[LmOff + 2]))
    {
        OutFrame.LightmapColor = FLinearColor(
            FMath::Clamp(Raw[LmOff], 0.0f, 4.0f),
            FMath::Clamp(Raw[LmOff + 1], 0.0f, 4.0f),
            FMath::Clamp(Raw[LmOff + 2], 0.0f, 4.0f), 1.0f);
    }
    if (IsValidVec3(Raw[DkOff], Raw[DkOff + 1], Raw[DkOff + 2]))
    {
        OutFrame.DarkeningColor = FLinearColor(
            FMath::Clamp(Raw[DkOff], 0.0f, 4.0f),
            FMath::Clamp(Raw[DkOff + 1], 0.0f, 4.0f),
            FMath::Clamp(Raw[DkOff + 2], 0.0f, 4.0f), 1.0f);
    }
    if (IsValidVec3(Raw[132], Raw[133], Raw[134]))
    {
        OutFrame.SunColor = FLinearColor(
            FMath::Clamp(Raw[132], 0.0f, 8.0f),
            FMath::Clamp(Raw[133], 0.0f, 8.0f),
            FMath::Clamp(Raw[134], 0.0f, 8.0f), 1.0f);
    }
    const float SunLenSq = Raw[136] * Raw[136] + Raw[137] * Raw[137] + Raw[138] * Raw[138];
    const int32 DirOff = (FMath::IsFinite(SunLenSq) && SunLenSq > 1e-6f) ? 136 : 4;
    if (IsValidVec3(Raw[DirOff], Raw[DirOff + 1], Raw[DirOff + 2]))
    {
        OutFrame.SunDirGuest = FVector(Raw[DirOff], Raw[DirOff + 1], Raw[DirOff + 2]).GetSafeNormal(1e-6, FVector(0.3, 0.4, -0.8));
    }
    if (IsValidVec3(Raw[144], Raw[145], Raw[146]))
    {
        OutFrame.WindDirGuest = FVector(Raw[144], Raw[145], Raw[146]);
    }
    OutFrame.WindSpeed = FMath::IsFinite(Raw[147]) ? FMath::Clamp(Raw[147], 0.0f, 20.0f) : 0.0f;
    if (IsValidVec3(Raw[16], Raw[17], Raw[18]))
    {
        OutFrame.AtmosphereRayleigh = FLinearColor(
            FMath::Clamp(Raw[16], 0.0f, 4.0f),
            FMath::Clamp(Raw[17], 0.0f, 4.0f),
            FMath::Clamp(Raw[18], 0.0f, 4.0f), 1.0f);
    }
    if (IsValidVec3(Raw[20], Raw[21], Raw[22]))
    {
        OutFrame.AtmosphereMie = FLinearColor(
            FMath::Clamp(Raw[20], 0.0f, 4.0f),
            FMath::Clamp(Raw[21], 0.0f, 4.0f),
            FMath::Clamp(Raw[22], 0.0f, 4.0f), 1.0f);
    }
    // Engine_LightingFrame.cs:456-469, 578-587: sky-less caves state zero main light colour
    // (|MainLight|^2 <= 1e-4) and/or zero sky atmosphere scattering.
    if (bTheme)
    {
        const float SunColSq =
            OutFrame.SunColor.R * OutFrame.SunColor.R +
            OutFrame.SunColor.G * OutFrame.SunColor.G +
            OutFrame.SunColor.B * OutFrame.SunColor.B;
        const float ThemeMainSq =
            OutFrame.ThemeMainLightColor.R * OutFrame.ThemeMainLightColor.R +
            OutFrame.ThemeMainLightColor.G * OutFrame.ThemeMainLightColor.G +
            OutFrame.ThemeMainLightColor.B * OutFrame.ThemeMainLightColor.B;
        const float AtmSq =
            OutFrame.AtmosphereRayleigh.R * OutFrame.AtmosphereRayleigh.R +
            OutFrame.AtmosphereRayleigh.G * OutFrame.AtmosphereRayleigh.G +
            OutFrame.AtmosphereRayleigh.B * OutFrame.AtmosphereRayleigh.B +
            OutFrame.AtmosphereMie.R * OutFrame.AtmosphereMie.R +
            OutFrame.AtmosphereMie.G * OutFrame.AtmosphereMie.G +
            OutFrame.AtmosphereMie.B * OutFrame.AtmosphereMie.B;
        OutFrame.bHasSky = (FMath::Max(SunColSq, ThemeMainSq) > 1e-4f) && (AtmSq > 1e-6f);
    }
    return true;
}

uint32 FAlbionHostBridge::GetClassicMists(TArray<FAlbionClassicMist>& OutMists) const
{
    OutMists.Reset();
    if (!FnGetClassicMists || !IsGuestUp()) return 0u;
    constexpr uint32 MaxMists = 16u;
    constexpr uint32 Stride = 36u;
    float Raw[MaxMists * Stride] = {};
    const uint32 Count = FMath::Min(FnGetClassicMists(Raw, MaxMists * Stride), MaxMists);
    OutMists.Reserve(Count);
    for (uint32 i = 0; i < Count; ++i)
    {
        const float* R = Raw + i * Stride;
        if (!FMath::IsFinite(R[0]) || !FMath::IsFinite(R[6]) || !FMath::IsFinite(R[10])) continue;
        FAlbionClassicMist M;
        M.MinGuest = FVector(R[0], R[1], R[2]);
        M.MaxGuest = FVector(R[3], R[4], R[5]);
        M.Color = FLinearColor(
            FMath::Clamp(R[6], 0.0f, 4.0f),
            FMath::Clamp(R[7], 0.0f, 4.0f),
            FMath::Clamp(R[8], 0.0f, 4.0f), 1.0f);
        M.Density = FMath::Clamp(R[10], 0.0f, 10.0f);
        M.Weight = FMath::IsFinite(R[20]) ? FMath::Clamp(R[20], 0.0f, 4.0f) : 1.0f;
        M.ExtentsGuest = FVector(R[29], R[30], R[31]);
        M.OriginGuest = FVector(R[32], R[33], R[34]);
        OutMists.Add(M);
    }
    return static_cast<uint32>(OutMists.Num());
}

uint32 FAlbionHostBridge::GetClassicParticlesRaw(TArray<float>& OutBuffer) const
{
    if (!FnGetClassicParticles || !IsGuestUp()) return 0u;
    constexpr uint32 Cap = 262144u; // 1 MiB float scratch (~18k particles)
    if (OutBuffer.Num() < static_cast<int32>(Cap))
    {
        OutBuffer.SetNumZeroed(Cap);
    }
    return FMath::Min(FnGetClassicParticles(OutBuffer.GetData(), Cap), Cap);
}

uint32 FAlbionHostBridge::GetFxMeshes(TArray<FAlbionFxMesh>& OutMeshes) const
{
    OutMeshes.Reset();
    if (!FnGetFxMeshes || !IsGuestUp()) return 0u;
    constexpr uint32 MaxFx = 64u;
    constexpr uint32 Stride = 24u;
    TArray<float> Raw;
    Raw.SetNumZeroed(1u + MaxFx * Stride);
    const uint32 FloatsWritten = FnGetFxMeshes(Raw.GetData(), static_cast<uint32>(Raw.Num()));
    if (FloatsWritten < 1u + Stride) return 0u;
    const uint32 StatedCount = static_cast<uint32>(FMath::Max(0.0f, Raw[0]));
    const uint32 AvailCount = (FloatsWritten - 1u) / Stride;
    const uint32 Count = FMath::Min(FMath::Min(StatedCount, AvailCount), MaxFx);
    OutMeshes.Reserve(Count);
    for (uint32 i = 0; i < Count; ++i)
    {
        const float* F = Raw.GetData() + 1u + i * Stride;
        FAlbionFxMesh M;
        FMemory::Memcpy(&M.Descriptor, &F[0], sizeof(uint32));
        FMemory::Memcpy(&M.ModelHash, &F[1], sizeof(uint32));
        FMemory::Memcpy(&M.Flags, &F[2], sizeof(uint32));
        M.Row0 = FVector(F[3], F[4], F[5]);
        M.Row1 = FVector(F[7], F[8], F[9]);
        M.Row2 = FVector(F[11], F[12], F[13]);
        M.GuestPos = FVector(F[6], F[10], F[14]);
        M.Tint = FLinearColor(
            FMath::Clamp(F[15], 0.0f, 4.0f),
            FMath::Clamp(F[16], 0.0f, 4.0f),
            FMath::Clamp(F[17], 0.0f, 4.0f),
            FMath::Clamp(F[18], 0.0f, 1.0f));
        M.FadeNear = F[19];
        M.FadeSlope = F[20];
        M.FadeFar = F[21];
        M.TwinType = static_cast<int32>(F[22]);
        if (!M.GuestPos.ContainsNaN() && M.ModelHash != 0u)
        {
            OutMeshes.Add(M);
        }
    }
    return static_cast<uint32>(OutMeshes.Num());
}

void FAlbionHostBridge::GetHudTexts(TArray<TPair<uint32, FString>>& OutTexts) const
{
    OutTexts.Reset();
    if (!FnGetHudTexts || !IsGuestUp()) return;
    uint32 Hashes[64] = {};
    TArray<char> Bytes;
    Bytes.SetNumZeroed(8192);
    const uint32 Count = FMath::Min(FnGetHudTexts(Hashes, 64u, Bytes.GetData(), 8192u), 64u);
    int32 Pos = 0;
    for (uint32 i = 0; i < Count && Pos < Bytes.Num(); ++i)
    {
        int32 End = Pos;
        while (End < Bytes.Num() && Bytes[End] != '\0') ++End;
        FUTF8ToTCHAR Conv(Bytes.GetData() + Pos, End - Pos);
        OutTexts.Emplace(Hashes[i], FString(Conv.Length(), Conv.Get()));
        Pos = End + 1;
    }
}

void FAlbionHostBridge::GetHudScriptTexts(TArray<TPair<uint32, uint32>>& OutTexts) const
{
    OutTexts.Reset();
    if (!FnGetHudScriptTexts || !IsGuestUp()) return;
    uint32 Hashes[128] = {};
    uint32 TextIds[128] = {};
    const uint32 Count = FMath::Min(FnGetHudScriptTexts(Hashes, TextIds, 128u), 128u);
    for (uint32 i = 0; i < Count; ++i)
    {
        OutTexts.Emplace(Hashes[i], TextIds[i]);
    }
}

void FAlbionHostBridge::GetHudMeters(TArray<TPair<uint32, float>>& OutMeters) const
{
    OutMeters.Reset();
    if (!FnGetHudMeters || !IsGuestUp()) return;
    uint32 Hashes[128] = {};
    float Values[128] = {};
    const uint32 Count = FMath::Min(FnGetHudMeters(Hashes, Values, 128u), 128u);
    for (uint32 i = 0; i < Count; ++i)
    {
        OutMeters.Emplace(Hashes[i], Values[i]);
    }
}

bool FAlbionHostBridge::TryGetUiPreviewObject(FAlbionUiPreviewObject& OutPreview) const
{
    OutPreview = FAlbionUiPreviewObject{};
    if (!FnGetUiPreviewObject || !IsGuestUp()) return false;
    uint32 Hash = 0u, Entity = 0u;
    float Values[8] = {};
    const uint32 Screen = FnGetUiPreviewObject(&Hash, &Entity, Values, 8u);
    if (Screen == 0u || Hash == 0u) return false;
    OutPreview.ScreenId = Screen;
    OutPreview.ModelHash = Hash;
    OutPreview.Entity = Entity;
    OutPreview.Translation = FVector3f(Values[0], Values[1], Values[2]);
    OutPreview.Rotation = FVector3f(Values[3], Values[4], Values[5]);
    OutPreview.Scale = FMath::IsFinite(Values[6]) ? Values[6] : 0.0f;
    OutPreview.RotationAxis = static_cast<int32>(Values[7]);
    return true;
}

uint32 FAlbionHostBridge::GuestAddressToTu1(uint32 Addr) const
{
    if (!FnGuestAddressToTu1 || Addr == 0u) return Addr;
    return FnGuestAddressToTu1(Addr);
}

bool FAlbionHostBridge::TryGetScreenFade(FLinearColor& OutColor, float& OutProgress, bool& bOutLocked) const
{
    OutColor = FLinearColor::Transparent;
    OutProgress = 0.0f;
    bOutLocked = false;
    if (!FnGetScreenFade || !IsGuestUp()) return false;
    float Rgba[4] = {};
    uint32 Locked = 0;
    if (FnGetScreenFade(Rgba, &OutProgress, &Locked) == 0) return false;
    OutColor = FLinearColor(Rgba[0], Rgba[1], Rgba[2], Rgba[3]);
    bOutLocked = Locked != 0;
    return true;
}

uint32 FAlbionHostBridge::GetWorldSprites(TArray<FAlbionWorldSprite>& OutSprites) const
{
    OutSprites.Reset();
    if (!FnGetWorldSprites || !IsGuestUp()) return 0u;
    constexpr uint32 MaxIcons = 256u;
    constexpr uint32 SpriteWords = 8u;
    TArray<uint32> Words;
    TArray<float> Values;
    TArray<uint8> TextBuf;
    Words.SetNumZeroed(MaxIcons * SpriteWords);
    Values.SetNumZeroed(MaxIcons * 6u);
    TextBuf.SetNumZeroed(32768);

    const uint32 Count = FMath::Min(
        FnGetWorldSprites(Words.GetData(), Words.Num(), Values.GetData(), Values.Num(), TextBuf.GetData(), TextBuf.Num(), MaxIcons),
        MaxIcons);
    if (Count == 0u) return 0u;

    int32 TextPos = 0;
    auto NextString = [&]() -> FString
    {
        const int32 Start = TextPos;
        while (TextPos < TextBuf.Num() && TextBuf[TextPos] != 0) ++TextPos;
        FString Out;
        if (TextPos > Start)
        {
            FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(TextBuf.GetData() + Start), TextPos - Start);
            Out = FString(Conv.Length(), Conv.Get());
        }
        if (TextPos < TextBuf.Num()) ++TextPos;
        return Out;
    };

    OutSprites.Reserve(Count);
    for (uint32 i = 0; i < Count; ++i)
    {
        const uint32* W = Words.GetData() + i * SpriteWords;
        const float* V = Values.GetData() + i * 6u;
        const uint32 Rgba = W[2];
        FAlbionWorldSprite S;
        S.Type = W[0];
        S.TextureHash = W[1];
        S.Color = FLinearColor(
            ((Rgba >> 24) & 0xFFu) / 255.0f,
            ((Rgba >> 16) & 0xFFu) / 255.0f,
            ((Rgba >> 8) & 0xFFu) / 255.0f,
            (Rgba & 0xFFu) / 255.0f);
        S.Entity = W[3];
        S.bPersistent = (W[4] != 0u);
        const uint32 Flags = W[5];
        S.bFade = (Flags & 1u) != 0u;
        S.bPooled = (Flags & 2u) != 0u;
        S.bPlayerTwo = (Flags & 4u) != 0u;
        S.Slot = (W[6] == 0xFFFFFFFFu) ? -1 : static_cast<int32>(W[6]);
        S.ObjectAddr = W[7];
        S.AnchorGuest = FVector(V[0], V[1], V[2]);
        S.Scale = FMath::IsFinite(V[3]) ? V[3] : 1.0f;
        S.SecondsLeft = FMath::IsFinite(V[4]) ? V[4] : 0.0f;
        S.Age = FMath::IsFinite(V[5]) ? V[5] : 0.0f;
        S.Title = NextString();
        S.Opinion = NextString();
        if (!S.AnchorGuest.ContainsNaN())
        {
            OutSprites.Add(MoveTemp(S));
        }
    }
    return static_cast<uint32>(OutSprites.Num());
}

bool FAlbionHostBridge::TryGetTopBox(FAlbionTopBox& OutTopBox) const
{
    OutTopBox = FAlbionTopBox{};
    if (!IsGuestUp()) return false;
    bool bGotAny = false;
    if (FnGetTopBoxFront)
    {
        uint32 Front[9] = {};
        if (FnGetTopBoxFront(Front, 9u) >= 9u && Front[0] != 0u)
        {
            OutTopBox.bPresent = true;
            OutTopBox.TitleTag = Front[1];
            OutTopBox.bShowA = Front[2] != 0u;
            OutTopBox.bHoldA = Front[3] != 0u;
            OutTopBox.bShowY = Front[4] != 0u;
            OutTopBox.bHoldY = Front[5] != 0u;
            OutTopBox.Channel = static_cast<int32>(Front[6]);
            bGotAny = true;
        }
    }
    if (FnGetTopBoxBody)
    {
        uint32 Body[8] = {};
        TArray<uint8> Lit;
        Lit.SetNumZeroed(1024);
        if (FnGetTopBoxBody(Body, 8u, Lit.GetData(), 1024u) >= 8u && Body[0] != 0u)
        {
            OutTopBox.bPresent = true;
            OutTopBox.BodyClass = static_cast<int32>(Body[1]);
            OutTopBox.BodyKey = Body[2];
            OutTopBox.Second = Body[3];
            OutTopBox.Third = Body[4];
            OutTopBox.Fourth = Body[5];
            if (OutTopBox.TitleTag == 0u) OutTopBox.TitleTag = Body[6];
            int32 Len = 0;
            while (Len < Lit.Num() && Lit[Len] != 0) ++Len;
            if (Len > 0)
            {
                FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(Lit.GetData()), Len);
                OutTopBox.Literal = FString(Conv.Length(), Conv.Get());
            }
            bGotAny = true;
        }
    }
    return bGotAny;
}

bool FAlbionHostBridge::TryGetExpressionMeter(FAlbionExpressionMeter& OutMeter) const
{
    OutMeter = FAlbionExpressionMeter{};
    if (!FnGetExpressionMeter || !IsGuestUp()) return false;
    float V[11] = {};
    if (FnGetExpressionMeter(V, 11u) < 11u) return false;
    const bool bOn = V[0] != 0.0f;
    const int32 Mode = static_cast<int32>(V[1]);
    const bool bArmedA = V[2] != 0.0f;
    const bool bArmedB = V[3] != 0.0f;
    const bool bLatched = V[4] != 0.0f;
    const bool bHitA = V[7] != 0.0f;
    const bool bHitB = V[8] != 0.0f;
    const bool bLive = V[9] != 0.0f;
    OutMeter.bKnown = true;
    OutMeter.Mode = Mode;
    OutMeter.bArmedA = bArmedA;
    OutMeter.bArmedB = bArmedB;
    OutMeter.bHitA = bHitA;
    OutMeter.bHitB = bHitB;
    OutMeter.bLive = bLive;
    OutMeter.Band = static_cast<int32>(V[10]);
    OutMeter.bUp = bOn || Mode != 0 || bLatched || bLive;
    OutMeter.bPipRunning = (bArmedA || bArmedB) && bLatched;
    OutMeter.Position = FMath::IsFinite(V[5]) ? V[5] : 0.0f;
    OutMeter.Speed = FMath::IsFinite(V[6]) ? V[6] : 0.0f;
    return true;
}

bool FAlbionHostBridge::IsAbilitiesAssignmentOpen() const
{
    if (!FnGetAbilitiesMode || !IsGuestUp()) return false;
    return FnGetAbilitiesMode() == 1;
}

bool FAlbionHostBridge::TryGetSpellAssign(FAlbionSpellAssignState& OutState) const
{
    OutState = FAlbionSpellAssignState{};
    if (!FnGetSpellAssign || !IsGuestUp()) return false;
    uint32 W[14] = {};
    FnGetSpellAssign(W);
    if (W[0] == 0u) return false;
    OutState.bKnown = true;
    OutState.Manager = W[0];
    for (int32 i = 0; i < 5; ++i)
    {
        OutState.Assigned[i] = (W[1 + i] == 0xFFFFFFFFu) ? -1 : static_cast<int32>(W[1 + i]);
        OutState.OfferedMask[i] = W[6 + i];
    }
    OutState.ActiveSlot = (W[11] == 0xFFFFFFFFu) ? -1 : static_cast<int32>(W[11]);
    OutState.bCharging = (W[12] != 0u);
    OutState.bCasting = (W[13] != 0u);
    return true;
}

static void DecodeSpellWidgetWords(const uint32 W[53], FAlbionSpellWheelState& OutWheel)
{
    OutWheel.bKnown = true;
    OutWheel.OpenFlags = W[0];
    OutWheel.Row = static_cast<int32>(W[1]);
    OutWheel.SelectedCell = static_cast<int32>(W[2]);
    for (int32 r = 0; r < 5; ++r)
    {
        const int32 Cnt = FMath::Clamp(static_cast<int32>(W[3 + r]), 0, 8);
        OutWheel.RowCounts[r] = Cnt;
        OutWheel.RowCells[r] = static_cast<int32>(W[8 + r]);
        for (int32 c = 0; c < 8; ++c)
        {
            OutWheel.RowLists[r][c] = (c < Cnt) ? static_cast<int32>(W[13 + 8 * r + c]) : -1;
        }
    }
}

bool FAlbionHostBridge::TryGetSpellWheel(uint32 Player, FAlbionSpellWheelState& OutWheel) const
{
    OutWheel = FAlbionSpellWheelState{};
    if (!FnGetSpellWheel || !IsGuestUp()) return false;
    uint32 W[53] = {};
    if (FnGetSpellWheel(Player, W, 53u) == 0) return false;
    DecodeSpellWidgetWords(W, OutWheel);
    return true;
}

bool FAlbionHostBridge::TryGetSpellBlade(FAlbionSpellWheelState& OutBlade) const
{
    OutBlade = FAlbionSpellWheelState{};
    if (!FnGetSpellBlade || !IsGuestUp()) return false;
    uint32 W[53] = {};
    if (FnGetSpellBlade(W, 53u) == 0) return false;
    DecodeSpellWidgetWords(W, OutBlade);
    return true;
}

uint32 FAlbionHostBridge::AssignSpell(int32 Slot, int32 Spell, int32 Player) const
{
    if (Slot < 0 || Slot >= 5 || Spell < 0 || Spell >= 8) return 0u;
    const FString Action = (Player == 2)
        ? FString::Printf(TEXT("SpellAssign:%d:%d:2"), Slot, Spell)
        : FString::Printf(TEXT("SpellAssign:%d:%d"), Slot, Spell);
    return PostFrontEndAction(Action);
}

bool FAlbionHostBridge::TryGetDisplayBox(uint32& OutBox, uint32& OutVtable) const
{
    OutBox = 0u;
    OutVtable = 0u;
    if (!FnGetDisplayBox || !IsGuestUp()) return false;
    uint32 Vt = 0u;
    const uint32 Box = FnGetDisplayBox(&Vt);
    if (Box == 0u) return false;
    OutBox = Box;
    OutVtable = FnGuestAddressToTu1 ? FnGuestAddressToTu1(Vt) : Vt;
    return true;
}

bool FAlbionHostBridge::TryGetTargetedQuery(FAlbionTargetedQuery& OutQuery) const
{
    OutQuery = FAlbionTargetedQuery{};
    if (!FnGetTargetedQuery || !IsGuestUp()) return false;
    uint32 W[12] = {};
    if (FnGetTargetedQuery(W, 12u) < 12u || W[0] == 0u) return false;
    OutQuery.bPresent = true;
    OutQuery.Entity = W[1];
    OutQuery.bGift = W[3] != 0u;
    OutQuery.bButton = W[5] != 0u;
    OutQuery.SlideSet = static_cast<int32>(W[6]);
    FMemory::Memcpy(&OutQuery.Opinion, &W[11], sizeof(float));
    if (!FMath::IsFinite(OutQuery.Opinion)) OutQuery.Opinion = 0.0f;
    return true;
}

bool FAlbionHostBridge::TryGetHeroWeapons(uint32& OutMeleeRecord, uint32& OutRangedRecord) const
{
    OutMeleeRecord = 0u;
    OutRangedRecord = 0u;
    if (!FnGetHeroWeapons || !IsGuestUp()) return false;
    return FnGetHeroWeapons(&OutMeleeRecord, &OutRangedRecord) != 0u;
}

bool FAlbionHostBridge::TryGetAimReticule(FAlbionAimReticule& OutReticule, uint32 OverrideAimObj) const
{
    OutReticule = FAlbionAimReticule{};
    if (!FnPeek || !FnGuestAddress || !FnGuestAddressToTu1 || !IsInGame()) return false;

    uint32 GuiPtr = 0u;
    if (FnPeek(FnGuestAddress(0x83496B08u), &GuiPtr, 1u) < 1u || GuiPtr == 0u) return false;
    uint32 Root[9] = {};
    if (FnPeek(GuiPtr, Root, 9u) < 9u) return false;
    if (FnGuestAddressToTu1(Root[0]) != 0x82001610u || Root[8] == 0u) return false;
    uint32 HudAddr = 0u;
    if (FnPeek(Root[8] + 72u, &HudAddr, 1u) < 1u || HudAddr == 0u) return false;

    uint32 Rec[14] = {};
    if (FnPeek(HudAddr, Rec, 14u) < 14u || (Rec[0] >> 24) == 0u) return false;

    uint32 AimObj = OverrideAimObj;
    if (AimObj == 0u && FnGetMouseLook)
    {
        double ML[19] = {};
        FnGetMouseLook(ML, 19u);
        AimObj = static_cast<uint32>(ML[14]);
    }

    auto BitsToFloat = [](uint32 Bits) -> float
    {
        float F = 0.0f;
        FMemory::Memcpy(&F, &Bits, sizeof(float));
        return F;
    };

    bool bHasWorld = false;
    FVector WorldAnchor = FVector::ZeroVector;
    if (AimObj != 0u)
    {
        uint32 Anc[3] = {};
        if (FnPeek(AimObj + 0x90u, Anc, 3u) >= 3u)
        {
            const float AX = BitsToFloat(Anc[0]);
            const float AY = BitsToFloat(Anc[1]);
            const float AZ = BitsToFloat(Anc[2]);
            if (FMath::IsFinite(AX) && FMath::IsFinite(AY) && FMath::IsFinite(AZ) &&
                (FMath::Abs(AX) > 1e-3f || FMath::Abs(AY) > 1e-3f || FMath::Abs(AZ) > 1e-3f))
            {
                WorldAnchor = FVector(AX, AY, AZ);
                bHasWorld = true;
            }
        }
    }

    const float ScreenX = BitsToFloat(Rec[1]);
    const float ScreenY = BitsToFloat(Rec[2]);
    if (!bHasWorld && (!FMath::IsFinite(ScreenX) || !FMath::IsFinite(ScreenY)))
    {
        return false;
    }

    OutReticule.bActive = true;
    OutReticule.bHasWorldAnchor = bHasWorld;
    OutReticule.AnchorGuest = WorldAnchor;
    OutReticule.GuestScreenPx = FVector2D(
        FMath::IsFinite(ScreenX) ? ScreenX : 640.0f,
        FMath::IsFinite(ScreenY) ? ScreenY : 360.0f);
    OutReticule.Progress = FMath::Clamp(BitsToFloat(Rec[3]), 0.0f, 1.0f);
    OutReticule.Color = FLinearColor(
        FMath::Clamp(BitsToFloat(Rec[4]), 0.0f, 1.0f),
        FMath::Clamp(BitsToFloat(Rec[5]), 0.0f, 1.0f),
        FMath::Clamp(BitsToFloat(Rec[6]), 0.0f, 1.0f),
        FMath::Clamp(BitsToFloat(Rec[7]), 0.1f, 1.0f));
    OutReticule.Mode = Rec[8];
    OutReticule.Counter = static_cast<int32>(Rec[13]);
    OutReticule.AimObject = AimObj;
    return true;
}

FString FAlbionHostBridge::GetRequestedVideoName(uint32& OutGeneration) const
{
    OutGeneration = 0;
    if (!FnGetRequestedVideoName || !IsGuestUp()) return FString();
    TArray<char> Buf;
    Buf.SetNumZeroed(512);
    const uint32 Len = FnGetRequestedVideoName(Buf.GetData(), 512u, &OutGeneration);
    if (Len == 0) return FString();
    return DecodeUtf8CString(Buf);
}

bool FAlbionHostBridge::GetRequestedVideoBytes(TArray<uint8>& OutBytes, uint32& OutGeneration) const
{
    OutBytes.Reset();
    OutGeneration = 0;
    if (!FnGetRequestedVideo || !IsGuestUp()) return false;
    uint32 Size = 0;
    if (FnGetRequestedVideo(nullptr, 0, &Size, &OutGeneration) == 0 || Size == 0)
    {
        return false;
    }
    OutBytes.SetNumUninitialized(Size);
    return FnGetRequestedVideo(OutBytes.GetData(), Size, &Size, &OutGeneration) != 0;
}

uint32 FAlbionHostBridge::GetMovieState() const
{
    return (FnMovieState && IsGuestUp()) ? FnMovieState() : 0u;
}

uint32 FAlbionHostBridge::FinishMovie() const
{
    return (FnFinishMovie && IsGuestUp()) ? FnFinishMovie() : 0u;
}

bool FAlbionHostBridge::TryGetMovieRect(float& OutX0, float& OutY0, float& OutX1, float& OutY1) const
{
    OutX0 = OutY0 = OutX1 = OutY1 = 0.0f;
    return FnGetMovieRect && IsGuestUp() && FnGetMovieRect(&OutX0, &OutY0, &OutX1, &OutY1) != 0;
}

uint32 FAlbionHostBridge::AudioSampleRate() const
{
    return (FnAudioSampleRate && IsLoaded()) ? FnAudioSampleRate() : GuestAudioSampleRate;
}

uint32 FAlbionHostBridge::AudioSamplesPerFrame() const
{
    return (FnAudioSamplesPerFrame && IsLoaded()) ? FnAudioSamplesPerFrame() : GuestAudioSamplesPerFrame;
}

void FAlbionHostBridge::AudioStats(uint32& OutQueued, uint64& OutPushed, uint64& OutPopped, uint64& OutDropped, bool& bOutDriverInstalled) const
{
    OutQueued = 0;
    OutPushed = OutPopped = OutDropped = 0;
    bOutDriverInstalled = false;
    if (!FnAudioStats || !IsLoaded()) return;
    int32 Installed = 0;
    FnAudioStats(&OutQueued, &OutPushed, &OutPopped, &OutDropped, &Installed);
    bOutDriverInstalled = Installed != 0;
}

void FAlbionHostBridge::SetAudioConsumerAttached(bool bAttached) const
{
    if (FnSetHostAudioConsumerAttached)
    {
        FnSetHostAudioConsumerAttached(bAttached);
    }
}

uint32 FAlbionHostBridge::PopAudioFrames(float* OutPlanarBigEndian, uint32 MaxFrames) const
{
    if (!FnPopHostAudioFrames || !OutPlanarBigEndian || MaxFrames == 0)
    {
        return 0;
    }
    return FnPopHostAudioFrames(OutPlanarBigEndian, MaxFrames);
}

void* FAlbionHostBridge::BinkOpen(const uint8* Data, int32 Size, FString& OutError) const
{
    if (!FnBinkOpen || !Data || Size <= 0) return nullptr;
    TArray<char> Err;
    Err.SetNumZeroed(256);
    void* Handle = FnBinkOpen(Data, Size, Err.GetData(), Err.Num());
    if (!Handle) OutError = DecodeUtf8CString(Err);
    return Handle;
}

void FAlbionHostBridge::BinkInfo(void* Handle, int32& OutWidth, int32& OutHeight, int32& OutFrames, int32& OutFpsNum, int32& OutFpsDen) const
{
    OutWidth = OutHeight = OutFrames = 0;
    OutFpsNum = 30;
    OutFpsDen = 1;
    if (FnBinkInfo && Handle)
    {
        FnBinkInfo(Handle, &OutWidth, &OutHeight, &OutFrames, &OutFpsNum, &OutFpsDen);
    }
}

bool FAlbionHostBridge::BinkNextFrame(void* Handle, uint8* Y, int32 YCap, uint8* U, int32 UCap, uint8* V, int32 VCap, int32 OutDesc[4]) const
{
    return FnBinkNextFrame && Handle && FnBinkNextFrame(Handle, Y, YCap, U, UCap, V, VCap, OutDesc) != 0;
}

void FAlbionHostBridge::BinkClose(void* Handle) const
{
    if (FnBinkClose && Handle) FnBinkClose(Handle);
}

int32 FAlbionHostBridge::BinkAudioTrackCount(void* Handle) const
{
    return (FnBinkAudioTrackCount && Handle) ? FnBinkAudioTrackCount(Handle) : 0;
}

int32 FAlbionHostBridge::BinkAudioTrackId(void* Handle, int32 Index) const
{
    if (!FnBinkAudioTrackInfo || !Handle) return -1;
    int32 Id = -1, Rate = 0, Channels = 0;
    return FnBinkAudioTrackInfo(Handle, Index, &Id, &Rate, &Channels) != 0 ? Id : -1;
}

int32 FAlbionHostBridge::BinkSelectAudio(void* Handle, const int32* Ids, int32 Count) const
{
    return (FnBinkSelectAudio && Handle) ? FnBinkSelectAudio(Handle, Ids, Count) : 0;
}

int32 FAlbionHostBridge::BinkAudioRate(void* Handle) const
{
    return (FnBinkAudioRate && Handle) ? FnBinkAudioRate(Handle) : 0;
}

int32 FAlbionHostBridge::BinkTakeAudio(void* Handle, float* OutInterleavedStereo, int32 MaxFrames) const
{
    return (FnBinkTakeAudio && Handle) ? FnBinkTakeAudio(Handle, OutInterleavedStereo, MaxFrames) : 0;
}
