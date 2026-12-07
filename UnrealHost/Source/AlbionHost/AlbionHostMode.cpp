#include "AlbionHostMode.h"
#include "AlbionGameInstance.h"
#include "AlbionWorldActor.h"
#include "Engine/World.h"

AAlbionHostMode::AAlbionHostMode()
{
    DefaultPawnClass = nullptr;
}

void AAlbionHostMode::StartPlay()
{
    Super::StartPlay();

    if (const UAlbionGameInstance* GI = Cast<UAlbionGameInstance>(GetGameInstance()))
    {
        if (GI->IsCliProbeMode())
        {
            return;
        }
    }

    if (UWorld* World = GetWorld())
    {
        FActorSpawnParameters Params;
        Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
        World->SpawnActor<AAlbionWorldActor>(AAlbionWorldActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
        UE_LOG(LogAlbionHost, Display, TEXT("Spawned AAlbionWorldActor for interactive Fable II session."));
    }
}
