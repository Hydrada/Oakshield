#pragma once

#include "CoreMinimal.h"
#include "PixelFormat.h"

enum class EAlbionTexFormat : uint8
{
    Unsupported = 0,
    BC1,
    BC3,
    BC4,
    BC5,
    BGRA8,
};

struct FAlbionDecodedMip
{
    int32 Width = 0;
    int32 Height = 0;
    TArray<uint8> Bytes;
};

struct FAlbionDecodedTexture
{
    int32 Width = 0;
    int32 Height = 0;
    EAlbionTexFormat Format = EAlbionTexFormat::Unsupported;
    bool bHasAlpha = false;
    bool bHasCutoutAlpha = false;
    TArray<FAlbionDecodedMip> Mips;

    EPixelFormat GetUnrealPixelFormat() const
    {
        switch (Format)
        {
            case EAlbionTexFormat::BC1:   return PF_DXT1;
            case EAlbionTexFormat::BC3:   return PF_DXT5;
            case EAlbionTexFormat::BC4:   return PF_BC4;
            case EAlbionTexFormat::BC5:   return PF_BC5;
            case EAlbionTexFormat::BGRA8: return PF_B8G8R8A8;
            default:                      return PF_Unknown;
        }
    }
};

class FAlbionTexDecoder
{
public:
    static bool Decode(const TArray<uint8>& RawBytes, FAlbionDecodedTexture& OutTex, FString& OutError);

    static bool Bc1HasPunchThrough(const uint8* Data, int32 ByteLen);
    static void DecodeBc1ToBgra8(const uint8* Src, int32 Width, int32 Height, TArray<uint8>& OutBgra, bool& bOutHasTransparent);
    static bool Bc3HasTransparentAlpha(const uint8* Data, int32 ByteLen);
};
