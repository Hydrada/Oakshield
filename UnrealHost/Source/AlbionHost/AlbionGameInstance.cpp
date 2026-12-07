#include "AlbionGameInstance.h"
#include "AlbionAssetDecoders.h"
#include "AlbionAssetExporter.h"
#include "AlbionBnkFileSystem.h"
#include "AlbionModHost.h"
#include "AlbionTexDecoder.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

void UAlbionGameInstance::Init()
{
    Super::Init();

    const TCHAR* CmdLine = FCommandLine::Get();
    FString InstallRoot;
    FString IsolatedRoot;
    FParse::Value(CmdLine, TEXT("-Install="), InstallRoot);
    FParse::Value(CmdLine, TEXT("-IsolatedRoot="), IsolatedRoot);

    FString ConfigErr;
    bConfigReady = FAlbionHostBridge::BuildIsolationConfig(InstallRoot, IsolatedRoot, IsolationConfig, ConfigErr);
    if (!bConfigReady)
    {
        BootError = ConfigErr;
        UE_LOG(LogAlbionHost, Error, TEXT("AlbionHost configuration failed: %s"), *BootError);
    }

    if (FParse::Param(CmdLine, TEXT("AlbionPreflight")))
    {
        bCliProbeMode = true;
        const int32 Code = RunPreflightProbe();
        FPlatformMisc::RequestExitWithStatus(false, static_cast<uint8>(Code));
        return;
    }

    if (FParse::Param(CmdLine, TEXT("AlbionBnkProbe")))
    {
        bCliProbeMode = true;
        const int32 Code = RunBnkProbe();
        FPlatformMisc::RequestExitWithStatus(false, static_cast<uint8>(Code));
        return;
    }

    if (FParse::Param(CmdLine, TEXT("AlbionBootProbe")))
    {
        bCliProbeMode = true;
        const int32 Code = RunBootProbe();
        FPlatformMisc::RequestExitWithStatus(false, static_cast<uint8>(Code));
        return;
    }

    FString ExportOutDir;
    if (FParse::Value(CmdLine, TEXT("-AlbionExportAssets="), ExportOutDir) && !ExportOutDir.IsEmpty())
    {
        bCliProbeMode = true;
        const int32 Code = RunAssetExport(ExportOutDir);
        FPlatformMisc::RequestExitWithStatus(false, static_cast<uint8>(Code));
        return;
    }
}

void UAlbionGameInstance::Shutdown()
{
    if (bGuestBooted)
    {
        FString Msg;
        FAlbionHostBridge::Get().ShutdownGuest(Msg);
        bGuestBooted = false;
    }
    FAlbionHostBridge::Get().BindModTextHost(nullptr);
    FAlbionHostBridge::Get().BindAssetFileSystem(nullptr);
    SharedModHost.Reset();
    SharedBnkFs.Reset();
    FAlbionHostBridge::Get().UnloadLibraries();
    Super::Shutdown();
}

bool UAlbionGameInstance::EnsureBnkMounted()
{
    if (SharedBnkFs.IsValid() && SharedBnkFs->IsMounted())
    {
        return true;
    }
    if (!bConfigReady)
    {
        return false;
    }

    SharedBnkFs = MakeShared<FAlbionBnkFileSystem>();
    const FString UpdateDir = FPaths::Combine(IsolationConfig.InstallRoot, TEXT("assets"), TEXT("Fable2"), TEXT("update"));
    if (!SharedBnkFs->Mount(IsolationConfig.GameDirectory, UpdateDir))
    {
        BootError = TEXT("Failed to mount Fable II BNK archives.");
        SharedBnkFs.Reset();
        return false;
    }
    return true;
}

bool UAlbionGameInstance::EnsureGuestBooted()
{
    if (bGuestBooted)
    {
        return true;
    }
    if (!bConfigReady)
    {
        return false;
    }

    // Mount BNK archives BEFORE RefiiHostInitialize so the guest's VFS asset reader
    // (RefiiHostSetAssetReader) serves .bgf UI files, scripts, and databases during boot.
    if (!EnsureBnkMounted())
    {
        return false;
    }

    // Mount read-only F2MOD packages (cheat_menu.f2mod, Babel text, ui/templates.json,
    // and composed refii/mod_init.lua) BEFORE guest boot so LoadStartupScripts runs mod init Lua.
    if (!FParse::Param(FCommandLine::Get(), TEXT("AlbionNoMods")))
    {
        SharedModHost = MakeShared<FAlbionModHost>();
        SharedModHost->LoadFromInstall(IsolationConfig.InstallRoot, SharedBnkFs.ToSharedRef());
    }

    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    FString Err;
    if (!Bridge.LoadLibraries(IsolationConfig, Err))
    {
        BootError = Err;
        return false;
    }

    Bridge.BindAssetFileSystem(SharedBnkFs);
    if (SharedModHost.IsValid())
    {
        Bridge.BindModTextHost(SharedModHost);
    }

    FString InitMsg;
    if (!Bridge.InitializeGuestIsolated(IsolationConfig, InitMsg, VerifiedSaveRoot))
    {
        Bridge.BindModTextHost(nullptr);
        Bridge.BindAssetFileSystem(nullptr);
        BootError = InitMsg;
        return false;
    }

    bGuestBooted = true;
    return true;
}

int32 UAlbionGameInstance::RunPreflightProbe()
{
    if (!bConfigReady)
    {
        UE_LOG(LogAlbionHost, Error, TEXT("[Preflight] Config failed: %s"), *BootError);
        return 1;
    }

    FString PrepErr;
    if (!FAlbionHostBridge::PrepareIsolatedDirectoriesAndConfig(IsolationConfig, PrepErr))
    {
        UE_LOG(LogAlbionHost, Error, TEXT("[Preflight] Isolation prep failed: %s"), *PrepErr);
        return 1;
    }

    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    FString LoadErr;
    if (!Bridge.LoadLibraries(IsolationConfig, LoadErr))
    {
        UE_LOG(LogAlbionHost, Error, TEXT("[Preflight] Bridge load failed: %s"), *LoadErr);
        return 1;
    }

    FString MemMsg;
    const bool bMemOk = Bridge.ProbeGuestMemory(MemMsg);

    UE_LOG(LogAlbionHost, Display, TEXT("[Preflight] Fable2 ABI=%d Start=%s Init=%s AudioRing=%s Bink=%s MemProbe=%s (%s)"),
        Bridge.GetRawAbiVersion(),
        Bridge.HasStartExport() ? TEXT("present") : TEXT("missing"),
        Bridge.HasInitializeExport() ? TEXT("present") : TEXT("missing"),
        Bridge.HasRuntimeAudioRing() ? TEXT("present") : TEXT("missing"),
        Bridge.HasBinkDecoder() ? TEXT("present") : TEXT("missing"),
        bMemOk ? TEXT("ok") : TEXT("failed"),
        *MemMsg);

    UE_LOG(LogAlbionHost, Display, TEXT("[Preflight] Isolated config=%s saveRoot=%s cacheRoot=%s logDir=%s"),
        *IsolationConfig.IsolatedConfigPath,
        *IsolationConfig.IsolatedSaveRoot,
        *IsolationConfig.IsolatedCacheRoot,
        *IsolationConfig.IsolatedLogDir);

    Bridge.UnloadLibraries();
    return bMemOk ? 0 : 1;
}

int32 UAlbionGameInstance::RunBnkProbe()
{
    if (!bConfigReady)
    {
        UE_LOG(LogAlbionHost, Error, TEXT("[BnkProbe] Config failed: %s"), *BootError);
        return 1;
    }

    FAlbionBnkFileSystem Fs;
    const FString UpdateDir = FPaths::Combine(IsolationConfig.InstallRoot, TEXT("assets"), TEXT("Fable2"), TEXT("update"));
    if (!Fs.Mount(IsolationConfig.GameDirectory, UpdateDir))
    {
        UE_LOG(LogAlbionHost, Error, TEXT("[BnkProbe] Failed to mount Fable II banks"));
        return 1;
    }

    TArray<FString> Ghfs, Mdls, Levels, Texs;
    Fs.FindFiles(TEXT(""), TEXT(".ghf"), Ghfs);
    Fs.FindFiles(TEXT(""), TEXT(".mdl"), Mdls);
    Fs.FindFiles(TEXT(""), TEXT(".engine_level"), Levels);
    Fs.FindFiles(TEXT(""), TEXT(".tex"), Texs);

    int32 DecodedGhf = 0, DecodedMdl = 0, DecodedLevel = 0, DecodedTex = 0;
    for (int32 i = 0; i < FMath::Min(Ghfs.Num(), 3); ++i)
    {
        TArray<uint8> Bytes;
        FAlbionHeightfield Field;
        FString Err;
        if (Fs.ReadFile(Ghfs[i], Bytes) && FAlbionAssetDecoders::DecodeGhfHeightfield(Bytes, Field, Err))
        {
            ++DecodedGhf;
            UE_LOG(LogAlbionHost, Display, TEXT("[BnkProbe] Decoded GHF %s (%dx%d, h=[%.1f..%.1f])"),
                *Ghfs[i], Field.Width, Field.Height, Field.MinHeight, Field.MaxHeight);
        }
    }

    int32 MdlLoggedErrs = 0;
    for (int32 i = 0; i < Mdls.Num() && DecodedMdl < 5; ++i)
    {
        TArray<uint8> Bytes;
        FAlbionDecodedModel Model;
        FString Err;
        if (Fs.ReadFile(Mdls[i], Bytes))
        {
            if (FAlbionAssetDecoders::DecodeMdlModel(Bytes, Mdls[i], Model, Err))
            {
                ++DecodedMdl;
                int32 Verts = 0, Tris = 0;
                for (const FAlbionMeshSection& S : Model.Sections)
                {
                    Verts += S.Vertices.Num();
                    Tris += S.Triangles.Num() / 3;
                }
                UE_LOG(LogAlbionHost, Display, TEXT("[BnkProbe] Decoded MDL %s (%d bytes, %d sections, %d verts, %d tris)"),
                    *Mdls[i], Bytes.Num(), Model.Sections.Num(), Verts, Tris);
            }
            else if (MdlLoggedErrs < 5 && Bytes.Num() > 104)
            {
                ++MdlLoggedErrs;
                UE_LOG(LogAlbionHost, Warning, TEXT("[BnkProbe] MDL decode failed %s (%d bytes): %s"),
                    *Mdls[i], Bytes.Num(), *Err);
            }
        }
    }

    for (int32 i = 0; i < FMath::Min(Levels.Num(), 3); ++i)
    {
        TArray<uint8> Bytes;
        FAlbionDecodedLevelFile Lvl;
        FString Err;
        if (Fs.ReadFile(Levels[i], Bytes) && FAlbionAssetDecoders::DecodeEngineLevelFile(Bytes, Lvl, Err))
        {
            ++DecodedLevel;
            UE_LOG(LogAlbionHost, Display, TEXT("[BnkProbe] Decoded engine_level %s (%d heightfields, %d prop blocks)"),
                *Levels[i], Lvl.HeightfieldPaths.Num(), Lvl.PropBlocks.Num());
        }
    }

    int32 TexTried = 0;
    for (int32 i = 0; i < Texs.Num() && DecodedTex < 10 && TexTried < 40; ++i)
    {
        TArray<uint8> Bytes;
        FAlbionDecodedTexture Tex;
        FString Err;
        if (Fs.ReadFile(Texs[i], Bytes) && Bytes.Num() > 128)
        {
            ++TexTried;
            if (FAlbionTexDecoder::Decode(Bytes, Tex, Err))
            {
                ++DecodedTex;
                UE_LOG(LogAlbionHost, Display, TEXT("[BnkProbe] Decoded TEX %s (%dx%d fmt=%d mips=%d alpha=%d cutout=%d)"),
                    *Texs[i], Tex.Width, Tex.Height, static_cast<int32>(Tex.Format), Tex.Mips.Num(),
                    Tex.bHasAlpha ? 1 : 0, Tex.bHasCutoutAlpha ? 1 : 0);
            }
            else if (TexTried <= 5)
            {
                UE_LOG(LogAlbionHost, Warning, TEXT("[BnkProbe] TEX decode failed %s (%d bytes): %s"),
                    *Texs[i], Bytes.Num(), *Err);
            }
        }
    }

    UE_LOG(LogAlbionHost, Display,
        TEXT("[BnkProbe SUMMARY] archives=%d files=%d hashes=%d ghf=%d/%d mdl=%d/%d engine_level=%d/%d tex=%d/%d(tried=%d)"),
        Fs.GetArchiveCount(), Fs.GetFileCount(), Fs.GetHashCount(),
        DecodedGhf, Ghfs.Num(), DecodedMdl, Mdls.Num(), DecodedLevel, Levels.Num(),
        DecodedTex, Texs.Num(), TexTried);

    return (Fs.GetFileCount() > 0 && DecodedGhf > 0 && DecodedMdl > 0 && DecodedLevel > 0 && DecodedTex > 0) ? 0 : 1;
}

int32 UAlbionGameInstance::RunAssetExport(const FString& OutputDirectory)
{
    if (!bConfigReady)
    {
        UE_LOG(LogAlbionHost, Error, TEXT("[AssetExport] Config failed: %s"), *BootError);
        return 1;
    }

    FAlbionBnkFileSystem Fs;
    const FString UpdateDir = FPaths::Combine(IsolationConfig.InstallRoot, TEXT("assets"), TEXT("Fable2"), TEXT("update"));
    if (!Fs.Mount(IsolationConfig.GameDirectory, UpdateDir))
    {
        UE_LOG(LogAlbionHost, Error, TEXT("[AssetExport] Failed to mount Fable II banks"));
        return 1;
    }

    const TCHAR* CmdLine = FCommandLine::Get();
    FAlbionExportOptions Opts;
    Opts.OutputDirectory = OutputDirectory;
    FParse::Value(CmdLine, TEXT("-AlbionExportFilter="), Opts.FilterSubstring);
    FParse::Value(CmdLine, TEXT("-AlbionExportLimit="), Opts.ModelLimit);
    FParse::Value(CmdLine, TEXT("-AlbionExportAnimLimit="), Opts.AnimLimitPerRig);
    const bool bExplicitAllTex = FParse::Param(CmdLine, TEXT("AlbionExportAllTextures"));
    Opts.bExportAllTextures = bExplicitAllTex || (Opts.FilterSubstring.IsEmpty() && Opts.ModelLimit <= 0);

    FAlbionExportSummary Summary;
    const bool bOk = FAlbionAssetExporter::ExportAll(Fs, Opts, Summary);
    return bOk ? 0 : 1;
}

int32 UAlbionGameInstance::RunBootProbe()
{
    const TCHAR* CmdLine = FCommandLine::Get();
    float DurationSec = 10.0f;
    FParse::Value(CmdLine, TEXT("-ProbeSeconds="), DurationSec);
    DurationSec = FMath::Clamp(DurationSec, 2.0f, 120.0f);
    const bool bAutoSkipMovies = FParse::Param(CmdLine, TEXT("AutoSkipMovies"));
    const bool bAutoNewGame = FParse::Param(CmdLine, TEXT("AutoNewGame"));
    const bool bAutoLoadSave = FParse::Param(CmdLine, TEXT("AutoLoadSave"));
    const bool bAutoEnterWorld = bAutoNewGame || bAutoLoadSave;

    if (!EnsureGuestBooted())
    {
        UE_LOG(LogAlbionHost, Error, TEXT("[BootProbe] Boot failed: %s"), *BootError);
        return 1;
    }

    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    // Attach Stage-1 audio consumer during boot probe to verify live PCM ring drain and avoid drop spam
    if (Bridge.HasRuntimeAudioRing())
    {
        Bridge.SetAudioConsumerAttached(true);
    }
    TArray<float> AudioScratch;
    AudioScratch.SetNumUninitialized(16 * 6 * 256);
    uint64 TotalAudioFramesPopped = 0;
    double AudioFrameAccumulator = 0.0;

    FAlbionGuestPacer Pacer;
    const double StartTime = FPlatformTime::Seconds();
    double LastTime = StartTime;
    double NextLogTime = StartTime;
    uint32 LastVideoGen = 0;
    bool bPostedEndLegal = false;
    bool bPostedCanPressA = false;
    bool bPressedTitleA = false;
    bool bPostedEndStarted = false;
    bool bPostedLoadGameMenu = false;
    bool bPostedNewGame = false;
    bool bRegisteredPlayer = false;
    double FrontEndUpSince = 0.0;
    double MainMenuUpSince = 0.0;
    double LoadMenuPostedAt = 0.0;
    int32 TotalSteps = 0;
    int32 MaxEntitiesSeen = 0;
    bool bSawCamera = false;
    bool bSawFrontEnd = false;
    bool bSawInGame = false;
    bool bSawWorldReady = false;
    bool bAuditedLiveRegion = false;
    bool bSentPlayableInput = false;
    bool bSawHeroVitals = false;
    double PlayableInputStartTime = 0.0;
    uint32 SimTickAtInputStart = 0;
    uint32 MaxSimTickSeen = 0;
    int32 RegionTerrainVerts = 0;
    int32 RegionPropMdlsDecoded = 0;
    int32 RegionPropInstances = 0;
    int32 LiveEntityMdlsDecoded = 0;
    FString LastLevelDesc;

    // Keep controller 0 connected throughout the probe
    Bridge.SetControllerState(0, true, 0, 0, 0, 0, 0, 0, 0);

    TArray<FAlbionGuestEntity> Entities;

    while ((FPlatformTime::Seconds() - StartTime) < static_cast<double>(DurationSec))
    {
        const double Now = FPlatformTime::Seconds();
        const double Delta = FMath::Clamp(Now - LastTime, 0.001, 0.1);
        LastTime = Now;

        // Pace Stage-1 guest audio ring at exact 48 kHz (187.5 frames/s = 48000 / 256),
        // matching real hardware audio output (audio_state.h: consumption rate IS the guest audio clock).
        if (Bridge.HasRuntimeAudioRing())
        {
            AudioFrameAccumulator = FMath::Min(AudioFrameAccumulator + Delta * (48000.0 / 256.0), 16.0);
            const uint32 WantFrames = static_cast<uint32>(AudioFrameAccumulator);
            if (WantFrames > 0)
            {
                const uint32 Popped = Bridge.PopAudioFrames(AudioScratch.GetData(), FMath::Min(WantFrames, 16u));
                TotalAudioFramesPopped += Popped;
                AudioFrameAccumulator = FMath::Max(0.0, AudioFrameAccumulator - static_cast<double>(Popped));
            }
        }

        // Check save root once guest comes up if it was deferred
        if (VerifiedSaveRoot.IsEmpty())
        {
            const FString LiveSaveRoot = Bridge.GetSaveRoot();
            if (!LiveSaveRoot.IsEmpty())
            {
                if (!FAlbionHostBridge::IsPathUnderRoot(LiveSaveRoot, IsolationConfig.IsolatedRoot))
                {
                    UE_LOG(LogAlbionHost, Error, TEXT("[BootProbe] ISOLATION VIOLATION mid-run: save root '%s' escaped '%s'!"),
                        *LiveSaveRoot, *IsolationConfig.IsolatedRoot);
                    FString ShutMsg;
                    Bridge.ShutdownGuest(ShutMsg);
                    bGuestBooted = false;
                    return 2;
                }
                VerifiedSaveRoot = LiveSaveRoot;
                UE_LOG(LogAlbionHost, Display, TEXT("[BootProbe] Verified guest save root: %s"), *VerifiedSaveRoot);
            }
        }

        // Video skip support during automated probe
        uint32 VidGen = 0;
        const FString VidName = Bridge.GetRequestedVideoName(VidGen);
        if (VidGen != LastVideoGen)
        {
            LastVideoGen = VidGen;
            UE_LOG(LogAlbionHost, Display, TEXT("[BootProbe] Guest requested video gen=%u: %s (state=%u)"),
                VidGen, *VidName, Bridge.GetMovieState());
        }
        if (bAutoSkipMovies && Bridge.GetMovieState() != 0u)
        {
            Bridge.FinishMovie();
        }

        // Front-end state & clean Title -> Main Menu -> New Game progression
        // (mirrors Engine_UiBehaviourEvents + GameUi.PostPresentationEvent)
        FAlbionFrontEndState Fe;
        const bool bFeUp = Bridge.FrontEndGuiIsUp();
        if (bFeUp)
        {
            if (FrontEndUpSince <= 0.0) FrontEndUpSince = Now;
            if (!bPostedNewGame)
            {
                Bridge.TryGetFrontEnd(Fe);
            }
            bSawFrontEnd = true;
            const double FeAge = Now - FrontEndUpSince;

            if (bAutoEnterWorld && !bPostedNewGame)
            {
                auto DispatchEnterWorld = [&](const TCHAR* Reason)
                {
                    Bridge.SetControllerState(0, true, 0, 0, 0, 0, 0, 0, 0);
                    if (bAutoLoadSave && !bPostedLoadGameMenu)
                    {
                        bPostedLoadGameMenu = true;
                        LoadMenuPostedAt = Now;
                        const uint32 Res = Bridge.PostFrontEndAction(TEXT("Load Game"));
                        UE_LOG(LogAlbionHost, Display, TEXT("[BootProbe] Posted FrontEndAction 'Load Game' (%s) -> queue=%u (screen=%u state=%u)"),
                            Reason, Res, Fe.ScreenKind, Fe.State);
                        return;
                    }
                    FString Action = TEXT("New Game");
                    if (bAutoLoadSave)
                    {
                        TArray<FAlbionSaveCard> Cards;
                        uint32 Cursor = 0;
                        Bridge.GetSaveCards(Cards, Cursor);
                        if (Cards.Num() == 0 && (Now - LoadMenuPostedAt) < 3.0)
                        {
                            return; // Wait for Load Game screen to enumerate save cards
                        }
                        UE_LOG(LogAlbionHost, Display, TEXT("[BootProbe] Enumerated %d save card(s) on %s (screen=%u cursor=%u)"),
                            Cards.Num(), Reason, Fe.ScreenKind, Cursor);
                        for (const FAlbionSaveCard& C : Cards)
                        {
                            UE_LOG(LogAlbionHost, Display, TEXT("[BootProbe]   SaveCard[%d]: %s"), C.Index, *C.Description);
                        }
                        Action = TEXT("LoadSave:0");
                    }
                    const uint32 Res = Bridge.PostFrontEndAction(Action);
                    bPostedNewGame = true;
                    UE_LOG(LogAlbionHost, Display, TEXT("[BootProbe] Posted FrontEndAction '%s' (%s) -> queue=%u (screen=%u state=%u)"),
                        *Action, Reason, Res, Fe.ScreenKind, Fe.State);
                };

                if (bAutoLoadSave && bPostedLoadGameMenu)
                {
                    DispatchEnterWorld(TEXT("LoadGameScreen"));
                }
                else if (Fe.ScreenKind == 1)
                {
                    if (!bPostedEndLegal && FeAge >= 0.5)
                    {
                        bPostedEndLegal = true;
                        Bridge.PostFrontEndAction(TEXT("PresentationEvent:frontendstartupscreen::END_LEGAL"));
                        UE_LOG(LogAlbionHost, Display, TEXT("[BootProbe] Posted PresentationEvent:frontendstartupscreen::END_LEGAL"));
                    }
                    if (!bPostedCanPressA && FeAge >= 1.0)
                    {
                        bPostedCanPressA = true;
                        Bridge.PostFrontEndAction(TEXT("PresentationEvent:frontendstartupscreen::CAN_PRESS_A"));
                        UE_LOG(LogAlbionHost, Display, TEXT("[BootProbe] Posted PresentationEvent:frontendstartupscreen::CAN_PRESS_A"));
                    }
                    if (Fe.bCanPressA && !bPressedTitleA)
                    {
                        bPressedTitleA = true;
                        Bridge.SetControllerState(0, true, AlbionXInput::ButtonA, 0, 0, 0, 0, 0, 0);
                        UE_LOG(LogAlbionHost, Display, TEXT("[BootProbe] Title armed (canPressA=1) -> pressed A"));
                    }
                    else if (bPressedTitleA && !bPostedEndStarted && FeAge >= 2.0)
                    {
                        Bridge.SetControllerState(0, true, 0, 0, 0, 0, 0, 0, 0);
                        bPostedEndStarted = true;
                        Bridge.PostFrontEndAction(TEXT("PresentationEvent:frontendstartupscreen::END_STARTED"));
                        UE_LOG(LogAlbionHost, Display, TEXT("[BootProbe] Posted PresentationEvent:frontendstartupscreen::END_STARTED"));
                    }
                    else if (FeAge >= 4.0)
                    {
                        DispatchEnterWorld(TEXT("fallback"));
                    }
                }
                else if (Fe.ScreenKind == 2)
                {
                    if (MainMenuUpSince <= 0.0) MainMenuUpSince = Now;
                    if ((Now - MainMenuUpSince) >= 1.5)
                    {
                        DispatchEnterWorld(TEXT("MainMenu"));
                    }
                }
            }
        }

        const bool bInGameNow = Bridge.IsInGame();
        const bool bWorldActNow = Bridge.WorldIsActive();
        const bool bWorldRdyNow = Bridge.WorldIsReady();

        if (bInGameNow)
        {
            bSawInGame = true;
            if (!bRegisteredPlayer)
            {
                const uint32 RegRes = Bridge.PostFrontEndAction(TEXT("RegisterPlayer"));
                bRegisteredPlayer = true;
                UE_LOG(LogAlbionHost, Display, TEXT("[BootProbe] Entered in-game! Posted 'RegisterPlayer' -> queue=%u"), RegRes);
            }
        }
        if (bWorldRdyNow)
        {
            bSawWorldReady = true;
        }

        // Release world build hold in headless probe so level load can complete
        Bridge.SetWorldBuildPending(false);

        // Once live in-game world is ready, exercise playable controller input (forward stick + A tap)
        if (bInGameNow && bWorldActNow && bWorldRdyNow && bAutoEnterWorld)
        {
            if (!bSentPlayableInput)
            {
                bSentPlayableInput = true;
                PlayableInputStartTime = Now;
                double SimSecTmp = 0.0;
                Bridge.TryGetSimClock(SimSecTmp, SimTickAtInputStart);
                UE_LOG(LogAlbionHost, Display, TEXT("[BootProbe] Starting live controller input check at simTick=%u"), SimTickAtInputStart);
            }
            const double InputAge = Now - PlayableInputStartTime;
            if (InputAge < 3.0)
            {
                const uint32 Btn = (InputAge < 0.25) ? AlbionXInput::ButtonA : 0u;
                Bridge.SetControllerState(0, true, Btn, 0, 0, 0, 28000, 8000, 0);
            }
            else
            {
                Bridge.SetControllerState(0, true, 0, 0, 0, 0, 0, 0, 0);
            }
        }

        const uint32 GuestFrameBeforeStep = Bridge.GetGuestFrame();
        uint64 Unconsumed = 0;
        bool bInFlight = false;
        if (GuestFrameBeforeStep != 0u)
        {
            Bridge.TryGetUnconsumedTimeBaseSteps(Unconsumed, bInFlight);
        }
        bool bWithheld = false;
        const int32 Steps = Pacer.Advance(Delta, Unconsumed, bWithheld);
        if (Steps > 0)
        {
            Bridge.AdvanceTimeBase(static_cast<uint32>(Steps));
        }
        else
        {
            Bridge.EndTimeBaseReadWindow();
        }
        Bridge.FrameMark();
        for (int32 i = 0; i < Steps; ++i)
        {
            if (!Bridge.StepGuest())
            {
                UE_LOG(LogAlbionHost, Warning, TEXT("[BootProbe] Guest stopped after %d steps: %s"),
                    TotalSteps, *Bridge.GetHostedStatus());
                goto DoneLoop;
            }
            ++TotalSteps;
        }

        // Sample camera, vitals, and entities (guard entities behind InGame && WorldActive to avoid teardown races)
        FAlbionGuestCamera Cam;
        if (Bridge.TryGetCamera(Cam))
        {
            bSawCamera = true;
        }
        uint32 EntCount = 0;
        if (bInGameNow && bWorldActNow)
        {
            uint32 Unknown = 0;
            EntCount = Bridge.GetEntities(Entities, Unknown);
            MaxEntitiesSeen = FMath::Max(MaxEntitiesSeen, static_cast<int32>(EntCount));

            FAlbionHeroVitals Vitals;
            if (!bSawHeroVitals && Bridge.TryGetHeroVitals(Vitals))
            {
                bSawHeroVitals = true;
                UE_LOG(LogAlbionHost, Display, TEXT("[BootProbe] Live Hero Vitals: hero=0x%08X hp=%.1f/%.1f gold=%d renown=%d"),
                    Vitals.Hero, Vitals.Health, Vitals.MaxHealth, Vitals.Gold, Vitals.Renown);
            }
        }

        FAlbionLevelInfo Lvl;
        if (bInGameNow && Bridge.TryGetCurrentLevel(Lvl) && !Lvl.Level.IsEmpty())
        {
            LastLevelDesc = FString::Printf(TEXT("%s/%s (scenario=%s)"), *Lvl.World, *Lvl.Level, *Bridge.GetActiveScenario());

            // Audit the live region's actual terrain, static prop .mdl, and live entity .mdl pipeline once
            if (!bAuditedLiveRegion && bWorldActNow && bWorldRdyNow && EntCount > 0 && SharedBnkFs.IsValid())
            {
                bAuditedLiveRegion = true;
                const FString Prefix = FString::Printf(TEXT("worlds/%s/%s/"), *Lvl.World.ToLower(), *Lvl.Level.ToLower());
                TArray<FString> Ghfs, Levels;
                SharedBnkFs->FindFiles(Prefix, TEXT(".ghf"), Ghfs);
                SharedBnkFs->FindFiles(Prefix, TEXT(".engine_level"), Levels);

                int32 ChunksBuilt = 0;
                for (int32 g = 0; g < FMath::Min(Ghfs.Num(), 2); ++g)
                {
                    TArray<uint8> Bytes;
                    FAlbionHeightfield Field;
                    FString Err;
                    if (SharedBnkFs->ReadFile(Ghfs[g], Bytes) && FAlbionAssetDecoders::DecodeGhfHeightfield(Bytes, Field, Err))
                    {
                        FAlbionMeshSection Sec;
                        FAlbionAssetDecoders::BuildTerrainChunkMesh(Field, 0, FMath::Min(64, Field.Width - 1), 0, FMath::Min(64, Field.Height - 1), Sec);
                        RegionTerrainVerts += Sec.Vertices.Num();
                        ++ChunksBuilt;
                    }
                }

                for (int32 l = 0; l < FMath::Min(Levels.Num(), 1); ++l)
                {
                    TArray<uint8> Bytes;
                    FAlbionDecodedLevelFile DecLvl;
                    FString Err;
                    if (SharedBnkFs->ReadFile(Levels[l], Bytes) && FAlbionAssetDecoders::DecodeEngineLevelFile(Bytes, DecLvl, Err))
                    {
                        for (const FAlbionLevelPropBlock& Block : DecLvl.PropBlocks)
                        {
                            RegionPropInstances += Block.Instances.Num();
                            if (!Block.bIsFoliage && RegionPropMdlsDecoded < 10)
                            {
                                TArray<uint8> MdlBytes;
                                FAlbionDecodedModel Mdl;
                                if (SharedBnkFs->ReadFile(Block.ModelPath, MdlBytes) &&
                                    FAlbionAssetDecoders::DecodeMdlModel(MdlBytes, Block.ModelPath, Mdl, Err))
                                {
                                    ++RegionPropMdlsDecoded;
                                }
                            }
                        }
                    }
                }

                int32 DrawableEnts = 0, ModelHashEnts = 0, MorphEnts = 0, MeshPartEnts = 0, NonVisualEnts = 0, BadQuatEnts = 0;
                TSet<uint32> TriedHashes;
                TSet<FString> TriedTextures;
                int32 DecodedTextures = 0;
                for (const FAlbionGuestEntity& E : Entities)
                {
                    if (!E.IsDrawable()) continue;
                    ++DrawableEnts;
                    const double QL = E.Rotation.SizeSquared();
                    if (E.Rotation.ContainsNaN() || QL < 0.98 || QL > 1.02) ++BadQuatEnts;

                    TArray<uint32> Parts;
                    if (E.ModelHash != 0)
                    {
                        ++ModelHashEnts;
                        Parts.Add(E.ModelHash);
                    }
                    else
                    {
                        uint32 Built = 0;
                        Bridge.GetEntityMorphParts(E.Address, Parts, Built);
                        if (Parts.Num() > 0)
                        {
                            ++MorphEnts;
                        }
                        else
                        {
                            uint32 Total = 0;
                            Bridge.GetEntityMeshParts(E.Address, Parts, Total);
                            if (Parts.Num() > 0) ++MeshPartEnts;
                            else ++NonVisualEnts;
                        }
                    }

                    for (uint32 H : Parts)
                    {
                        if (TriedHashes.Contains(H)) continue;
                        TriedHashes.Add(H);
                        FString MdlPath;
                        TArray<uint8> MdlBytes;
                        FAlbionDecodedModel Mdl;
                        FString Err;
                        if (SharedBnkFs->ResolveHash(H, MdlPath) &&
                            SharedBnkFs->ReadFile(MdlPath, MdlBytes) &&
                            FAlbionAssetDecoders::DecodeMdlModel(MdlBytes, MdlPath, Mdl, Err))
                        {
                            ++LiveEntityMdlsDecoded;
                            for (const FAlbionMeshSection& Sec : Mdl.Sections)
                            {
                                if (!Sec.DiffuseTexturePath.IsEmpty() && TriedTextures.Num() < 20 && !TriedTextures.Contains(Sec.DiffuseTexturePath))
                                {
                                    TriedTextures.Add(Sec.DiffuseTexturePath);
                                    FString TexNorm = FAlbionBnkFileSystem::NormalizeVirtualPath(Sec.DiffuseTexturePath);
                                    if (!TexNorm.EndsWith(TEXT(".tex"))) TexNorm += TEXT(".tex");
                                    TArray<uint8> TexBytes;
                                    FAlbionDecodedTexture DecTex;
                                    FString TexErr;
                                    if (SharedBnkFs->ReadFile(TexNorm, TexBytes) && FAlbionTexDecoder::Decode(TexBytes, DecTex, TexErr))
                                    {
                                        ++DecodedTextures;
                                    }
                                }
                            }
                        }
                    }
                }

                UE_LOG(LogAlbionHost, Display,
                    TEXT("[BootProbe REGION AUDIT %s] ghfFiles=%d chunksTested=%d terrainVerts=%d engineLevels=%d propInstances=%d propMdlsDecoded=%d liveEntityMdlsDecoded=%d/%d | drawable=%d (modelHash=%d morph=%d meshParts=%d nonVisual=%d badQuat=%d) | sampleTexDecoded=%d/%d"),
                    *Prefix, Ghfs.Num(), ChunksBuilt, RegionTerrainVerts, Levels.Num(),
                    RegionPropInstances, RegionPropMdlsDecoded, LiveEntityMdlsDecoded, TriedHashes.Num(),
                    DrawableEnts, ModelHashEnts, MorphEnts, MeshPartEnts, NonVisualEnts, BadQuatEnts,
                    DecodedTextures, TriedTextures.Num());
            }
        }

        double SimSec = 0.0;
        uint32 SimTick = 0;
        Bridge.TryGetSimClock(SimSec, SimTick);
        MaxSimTickSeen = FMath::Max(MaxSimTickSeen, SimTick);

        if (Now >= NextLogTime)
        {
            NextLogTime = Now + 1.0;
            uint32 AudQ = 0;
            uint64 AudPush = 0, AudPop = 0, AudDrop = 0;
            bool bAudDrv = false;
            Bridge.AudioStats(AudQ, AudPush, AudPop, AudDrop, bAudDrv);

            UE_LOG(LogAlbionHost, Display,
                TEXT("[BootProbe t=%.1fs] steps=%d guestFrame=%u simTick=%u feUp=%d(screen=%u state=%u) inGame=%d worldAct=%d worldRdy=%d ents=%u cam=(%.1f,%.1f,%.1f) audPush=%llu audPop=%llu audDrop=%llu lvl=%s"),
                Now - StartTime, TotalSteps, Bridge.GetGuestFrame(), SimTick,
                bFeUp ? 1 : 0, Fe.ScreenKind, Fe.State,
                bInGameNow ? 1 : 0, bWorldActNow ? 1 : 0, bWorldRdyNow ? 1 : 0,
                EntCount, Cam.Position.X, Cam.Position.Y, Cam.Position.Z, AudPush, TotalAudioFramesPopped, AudDrop,
                LastLevelDesc.IsEmpty() ? TEXT("<none>") : *LastLevelDesc);
        }

        FPlatformProcess::Sleep(0.016f);
    }

DoneLoop:
    UE_LOG(LogAlbionHost, Display,
        TEXT("[BootProbe SUMMARY] steps=%d maxSimTick=%u sawFrontEnd=%d sawInGame=%d sawWorldReady=%d sawCamera=%d sawVitals=%d maxEntities=%d regionTerrainVerts=%d propMdls=%d propInsts=%d liveEntityMdls=%d audioPopped=%llu saveRoot='%s' level='%s'"),
        TotalSteps, MaxSimTickSeen, bSawFrontEnd ? 1 : 0, bSawInGame ? 1 : 0, bSawWorldReady ? 1 : 0,
        bSawCamera ? 1 : 0, bSawHeroVitals ? 1 : 0, MaxEntitiesSeen,
        RegionTerrainVerts, RegionPropMdlsDecoded, RegionPropInstances, LiveEntityMdlsDecoded,
        TotalAudioFramesPopped, *VerifiedSaveRoot, *LastLevelDesc);

    FString ShutMsg;
    Bridge.ShutdownGuest(ShutMsg);
    bGuestBooted = false;
    Bridge.UnloadLibraries();
    return (TotalSteps > 0) ? 0 : 1;
}
