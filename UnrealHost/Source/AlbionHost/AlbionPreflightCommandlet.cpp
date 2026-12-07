#include "AlbionPreflightCommandlet.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"

int32 UAlbionPreflightCommandlet::Main(const FString& Params)
{
    FString Install;
    FString Title;
    if (!FParse::Value(*Params, TEXT("Install="), Install) ||
        !FParse::Value(*Params, TEXT("Title="), Title) ||
        (Title != TEXT("Fable2") && Title != TEXT("Fable3")))
    {
        UE_LOG(LogTemp, Error, TEXT("Use -Install=<installation directory> -Title=Fable2 or Fable3."));
        return 2;
    }

    Install = FPaths::ConvertRelativePathToFull(Install);
    const FString CommonBin = Install / TEXT("bin");
    const FString TitleBin = CommonBin / Title;
    const FString Game = Install / TEXT("assets") / Title / TEXT("game");
    const FString Generated = TitleBin / (Title == TEXT("Fable2")
        ? TEXT("refii_generated.dll") : TEXT("refiii_generated.dll"));
    const FString BridgePath = TitleBin / TEXT("refii_hostbridge.dll");

    IPlatformFile& Files = FPlatformFileManager::Get().GetPlatformFile();
    bool Ready = true;
    for (const FString& Required : {BridgePath, Generated, Game / TEXT("default.xex")})
    {
        if (!Files.FileExists(*Required))
        {
            UE_LOG(LogTemp, Error, TEXT("Missing %s"), *Required);
            Ready = false;
        }
    }

    if (!Files.FileExists(*BridgePath))
    {
        return 1;
    }

    FPlatformProcess::PushDllDirectory(*CommonBin);
    FPlatformProcess::PushDllDirectory(*TitleBin);
    void* Bridge = FPlatformProcess::GetDllHandle(*BridgePath);
    FPlatformProcess::PopDllDirectory(*TitleBin);
    FPlatformProcess::PopDllDirectory(*CommonBin);

    if (!Bridge)
    {
        UE_LOG(LogTemp, Error, TEXT("Could not load %s and its dependencies."), *BridgePath);
        return 1;
    }

    using FAbiVersion = int32 (*)();
    const FAbiVersion GetAbi = reinterpret_cast<FAbiVersion>(
        FPlatformProcess::GetDllExport(Bridge, TEXT("RefiiHostBridgeAbiVersion")));
    const int32 Abi = GetAbi ? GetAbi() : -1;
    const bool HasStart = FPlatformProcess::GetDllExport(Bridge, TEXT("RefiiHostStart")) != nullptr;
    FPlatformProcess::FreeDllHandle(Bridge);

    UE_LOG(LogTemp, Display, TEXT("%s bridge ABI %d, start export %s."),
        *Title, Abi, HasStart ? TEXT("present") : TEXT("missing"));
    if (Abi != 248 || !HasStart)
    {
        UE_LOG(LogTemp, Error, TEXT("Expected ABI 248 and RefiiHostStart."));
        return 1;
    }
    return Ready ? 0 : 1;
}
