#pragma once

#include "Commandlets/Commandlet.h"
#include "AlbionPreflightCommandlet.generated.h"

UCLASS()
class UAlbionPreflightCommandlet : public UCommandlet
{
    GENERATED_BODY()

public:
    virtual int32 Main(const FString& Params) override;
};
