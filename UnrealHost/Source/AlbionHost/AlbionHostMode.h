#pragma once

#include "CoreMinimal.h"
#include "GameFramework/GameModeBase.h"
#include "AlbionHostMode.generated.h"

UCLASS()
class AAlbionHostMode : public AGameModeBase
{
    GENERATED_BODY()

public:
    AAlbionHostMode();
    virtual void StartPlay() override;
};
