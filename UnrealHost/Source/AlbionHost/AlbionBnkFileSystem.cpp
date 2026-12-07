#include "AlbionBnkFileSystem.h"
#include "AlbionHostBridge.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

THIRD_PARTY_INCLUDES_START
#include <zlib.h>
THIRD_PARTY_INCLUDES_END

namespace
{
    uint32 ReadBE32(const uint8* P)
    {
        return (static_cast<uint32>(P[0]) << 24) |
               (static_cast<uint32>(P[1]) << 16) |
               (static_cast<uint32>(P[2]) << 8)  |
               static_cast<uint32>(P[3]);
    }
}

FAlbionBnkArchive::~FAlbionBnkArchive()
{
    if (CachedFileHandle)
    {
        delete CachedFileHandle;
        CachedFileHandle = nullptr;
    }
}

bool FAlbionBnkArchive::InflateAuto(const uint8* Src, int32 SrcLen, TArray<uint8>& OutBytes, int32 ExpectedSizeHint)
{
    if (!Src || SrcLen <= 0) return false;
    static constexpr int WindowBits[3] = { MAX_WBITS, -MAX_WBITS, 16 + MAX_WBITS };

    for (int w = 0; w < 3; ++w)
    {
        z_stream Stream{};
        Stream.next_in = const_cast<Bytef*>(Src);
        Stream.avail_in = static_cast<uInt>(SrcLen);
        if (inflateInit2(&Stream, WindowBits[w]) != Z_OK)
        {
            continue;
        }

        OutBytes.Reset();
        const int32 InitialCap = FMath::Max(ExpectedSizeHint, FMath::Max(SrcLen * 3, 4096));
        OutBytes.SetNumUninitialized(InitialCap);

        bool bOk = false;
        int32 TotalOut = 0;
        while (true)
        {
            if (TotalOut >= OutBytes.Num())
            {
                OutBytes.SetNumUninitialized(OutBytes.Num() * 2);
            }
            Stream.next_out = OutBytes.GetData() + TotalOut;
            Stream.avail_out = static_cast<uInt>(OutBytes.Num() - TotalOut);

            const int Ret = inflate(&Stream, Z_NO_FLUSH);
            TotalOut = static_cast<int32>(Stream.total_out);
            if (Ret == Z_STREAM_END)
            {
                bOk = true;
                break;
            }
            if (Ret != Z_OK)
            {
                if (Ret == Z_BUF_ERROR && TotalOut > 0 && Stream.avail_in == 0)
                {
                    bOk = true;
                }
                break;
            }
        }

        inflateEnd(&Stream);
        if (bOk && TotalOut > 0)
        {
            OutBytes.SetNum(TotalOut, EAllowShrinking::No);
            return true;
        }
    }

    OutBytes.Reset();
    return false;
}

bool FAlbionBnkArchive::InflateIntoFixed(const uint8* Src, int32 SrcLen, uint8* Dst, int32 DstLen)
{
    if (!Src || SrcLen <= 0 || !Dst || DstLen <= 0) return false;
    static constexpr int WindowBits[3] = { MAX_WBITS, -MAX_WBITS, 16 + MAX_WBITS };

    for (int w = 0; w < 3; ++w)
    {
        z_stream Stream{};
        Stream.next_in = const_cast<Bytef*>(Src);
        Stream.avail_in = static_cast<uInt>(SrcLen);
        if (inflateInit2(&Stream, WindowBits[w]) != Z_OK)
        {
            continue;
        }

        Stream.next_out = Dst;
        Stream.avail_out = static_cast<uInt>(DstLen);
        const int Ret = inflate(&Stream, Z_FINISH);
        const int32 Written = static_cast<int32>(Stream.total_out);
        inflateEnd(&Stream);

        if ((Ret == Z_STREAM_END || Ret == Z_OK || Ret == Z_BUF_ERROR) && Written > 0)
        {
            if (Written < DstLen)
            {
                FMemory::Memzero(Dst + Written, DstLen - Written);
            }
            return true;
        }
    }

    return false;
}

TSharedPtr<FAlbionBnkArchive> FAlbionBnkArchive::OpenFile(const FString& FilePath, FString& OutError)
{
    IPlatformFile& Files = FPlatformFileManager::Get().GetPlatformFile();
    const int64 Size = Files.FileSize(*FilePath);
    if (Size < 17)
    {
        OutError = FString::Printf(TEXT("BNK file too small: %s"), *FilePath);
        return nullptr;
    }

    TSharedRef<FAlbionBnkArchive> Arch = MakeShared<FAlbionBnkArchive>();
    Arch->ArchiveName = FPaths::GetCleanFilename(FilePath);
    Arch->DiskPath = FilePath;
    Arch->SourceSize = Size;

    if (!Arch->ParseFromSource(OutError))
    {
        return nullptr;
    }
    return Arch;
}

TSharedPtr<FAlbionBnkArchive> FAlbionBnkArchive::OpenSlice(
    const FString& VirtualName,
    const TSharedRef<FAlbionBnkArchive>& Parent,
    int64 SliceOffset,
    int64 SliceSize,
    FString& OutError)
{
    if (SliceSize < 17)
    {
        OutError = TEXT("Nested BNK slice too small");
        return nullptr;
    }

    TSharedRef<FAlbionBnkArchive> Arch = MakeShared<FAlbionBnkArchive>();
    Arch->ArchiveName = VirtualName;
    Arch->ParentArchive = Parent;
    Arch->ParentSliceOffset = SliceOffset;
    Arch->SourceSize = SliceSize;

    if (!Arch->ParseFromSource(OutError))
    {
        return nullptr;
    }
    return Arch;
}

TSharedPtr<FAlbionBnkArchive> FAlbionBnkArchive::OpenMemory(
    const FString& VirtualName,
    TArray<uint8>&& Bytes,
    FString& OutError)
{
    if (Bytes.Num() < 17)
    {
        OutError = TEXT("In-memory BNK too small");
        return nullptr;
    }

    TSharedRef<FAlbionBnkArchive> Arch = MakeShared<FAlbionBnkArchive>();
    Arch->ArchiveName = VirtualName;
    Arch->SourceSize = Bytes.Num();
    Arch->OwnedMemory = MoveTemp(Bytes);

    if (!Arch->ParseFromSource(OutError))
    {
        return nullptr;
    }
    return Arch;
}

bool FAlbionBnkArchive::ReadRawRange(int64 Offset, int64 Length, uint8* OutBuffer) const
{
    if (Offset < 0 || Length < 0 || Offset + Length > SourceSize)
    {
        return false;
    }
    if (Length == 0)
    {
        return true;
    }

    if (OwnedMemory.Num() > 0)
    {
        FMemory::Memcpy(OutBuffer, OwnedMemory.GetData() + Offset, Length);
        return true;
    }

    if (ParentArchive.IsValid())
    {
        return ParentArchive->ReadRawRange(ParentSliceOffset + Offset, Length, OutBuffer);
    }

    FScopeLock Lock(&FileLock);
    if (!CachedFileHandle)
    {
        CachedFileHandle = FPlatformFileManager::Get().GetPlatformFile().OpenRead(*DiskPath, true);
        if (!CachedFileHandle)
        {
            return false;
        }
    }
    if (!CachedFileHandle->Seek(Offset))
    {
        return false;
    }
    return CachedFileHandle->Read(OutBuffer, Length);
}

bool FAlbionBnkArchive::ParseFromSource(FString& OutError)
{
    uint8 Header[16] = {};
    if (!ReadRawRange(0, 16, Header))
    {
        OutError = TEXT("Failed to read BNK header");
        return false;
    }

    const uint32 HeaderPointer = ReadBE32(Header);
    const uint32 FormatWord = ReadBE32(Header + 4);
    bFileDataCompressed = Header[8] != 0;

    if (FormatWord != 2 && FormatWord != 3)
    {
        OutError = FString::Printf(TEXT("Unsupported BNK format %u in %s"), FormatWord, *ArchiveName);
        return false;
    }
    if (static_cast<int64>(HeaderPointer) > SourceSize)
    {
        OutError = TEXT("BNK headerPointer exceeds file size");
        return false;
    }

    FormatVersion = static_cast<int32>(FormatWord);
    int64 ChunkOffset = (FormatWord == 2) ? static_cast<int64>(HeaderPointer) : 9;
    int64 ChunkLimit = (FormatWord == 2) ? SourceSize : static_cast<int64>(HeaderPointer);
    const bool bHasZeroTerm = (FormatWord == 3);
    DataBaseOffset = (FormatWord == 2) ? 0u : HeaderPointer;
    bOffsetsAreAbsolute = (FormatWord == 2);

    TArray<uint8> JoinedCompressed;
    bool bSawZero = false;
    while (ChunkOffset + 8 <= ChunkLimit)
    {
        uint8 ChunkHdr[8] = {};
        if (!ReadRawRange(ChunkOffset, 8, ChunkHdr))
        {
            OutError = TEXT("Failed reading BNK table chunk header");
            return false;
        }
        const uint32 CompSize = ReadBE32(ChunkHdr);
        if (CompSize == 0)
        {
            bSawZero = true;
            break;
        }
        const int64 NextOff = ChunkOffset + 8 + static_cast<int64>(CompSize);
        if (NextOff > ChunkLimit)
        {
            OutError = TEXT("BNK table chunk exceeds limit");
            return false;
        }
        const int32 Base = JoinedCompressed.Num();
        JoinedCompressed.SetNumUninitialized(Base + static_cast<int32>(CompSize));
        if (!ReadRawRange(ChunkOffset + 8, CompSize, JoinedCompressed.GetData() + Base))
        {
            OutError = TEXT("Failed reading BNK table chunk body");
            return false;
        }
        ChunkOffset = NextOff;
    }

    if (bHasZeroTerm && !bSawZero)
    {
        OutError = TEXT("Missing BNK table zero terminator");
        return false;
    }

    TArray<uint8> Table;
    if (JoinedCompressed.Num() == 0)
    {
        return true;
    }
    if (!InflateAuto(JoinedCompressed.GetData(), JoinedCompressed.Num(), Table, JoinedCompressed.Num() * 4))
    {
        OutError = TEXT("Failed inflating BNK entry table");
        return false;
    }
    if (Table.Num() < 4)
    {
        OutError = TEXT("BNK table too small");
        return false;
    }

    const uint32 FileCount = ReadBE32(Table.GetData());
    int32 Pos = 4;
    Entries.Reserve(FMath::Min<uint32>(FileCount, 1u << 20));

    for (uint32 i = 0; i < FileCount; ++i)
    {
        if (Pos + 4 > Table.Num())
        {
            OutError = TEXT("Truncated BNK name length");
            return false;
        }
        const uint32 StoredNameLen = ReadBE32(Table.GetData() + Pos);
        Pos += 4;
        if (StoredNameLen == 0)
        {
            OutError = TEXT("Zero-length BNK entry name");
            return false;
        }
        const int32 MaxEnd = FMath::Min<int32>(Table.Num(), Pos + static_cast<int32>(StoredNameLen) + 1);
        int32 NullPos = Pos;
        while (NullPos < MaxEnd && Table[NullPos] != 0) ++NullPos;
        if (NullPos >= MaxEnd)
        {
            OutError = TEXT("Missing NUL in BNK entry name");
            return false;
        }

        FUTF8ToTCHAR NameConv(reinterpret_cast<const ANSICHAR*>(Table.GetData() + Pos), NullPos - Pos);
        FString RelPath(NameConv.Length(), NameConv.Get());
        RelPath.ReplaceInline(TEXT("\\"), TEXT("/"));
        Pos = NullPos + 1;

        FAlbionBnkEntry Entry;
        Entry.RelativePath = MoveTemp(RelPath);

        if (!bFileDataCompressed)
        {
            if (Pos + 8 > Table.Num())
            {
                OutError = TEXT("Truncated uncompressed BNK entry");
                return false;
            }
            Entry.Offset = ReadBE32(Table.GetData() + Pos);
            Entry.Size = ReadBE32(Table.GetData() + Pos + 4);
            Entry.StoredSize = Entry.Size;
            Entry.bIsCompressed = false;
            Pos += 8;
        }
        else
        {
            if (Pos + 16 > Table.Num())
            {
                OutError = TEXT("Truncated compressed BNK entry");
                return false;
            }
            Entry.Offset = ReadBE32(Table.GetData() + Pos);
            Entry.Size = ReadBE32(Table.GetData() + Pos + 4);
            Entry.StoredSize = ReadBE32(Table.GetData() + Pos + 8);
            const uint32 ChunkCount = ReadBE32(Table.GetData() + Pos + 12);
            Pos += 16;
            if (static_cast<int64>(Pos) + static_cast<int64>(ChunkCount) * 4 > Table.Num())
            {
                OutError = TEXT("Truncated BNK chunk sizes");
                return false;
            }
            Entry.ChunkSizes.SetNumUninitialized(ChunkCount);
            for (uint32 c = 0; c < ChunkCount; ++c)
            {
                Entry.ChunkSizes[c] = ReadBE32(Table.GetData() + Pos);
                Pos += 4;
            }
            Entry.bIsCompressed = true;
        }

        Entries.Add(MoveTemp(Entry));
    }

    return true;
}

int64 FAlbionBnkArchive::GetEntryDataOffset(const FAlbionBnkEntry& Entry) const
{
    return bOffsetsAreAbsolute
        ? static_cast<int64>(Entry.Offset)
        : static_cast<int64>(DataBaseOffset) + static_cast<int64>(Entry.Offset);
}

bool FAlbionBnkArchive::ReadEntryBytes(const FAlbionBnkEntry& Entry, TArray<uint8>& OutBytes) const
{
    OutBytes.SetNumUninitialized(Entry.Size);
    if (Entry.Size == 0)
    {
        return true;
    }

    const int64 DataOff = GetEntryDataOffset(Entry);
    if (!Entry.bIsCompressed)
    {
        return ReadRawRange(DataOff, Entry.Size, OutBytes.GetData());
    }

    TArray<uint8> Stored;
    Stored.SetNumUninitialized(Entry.StoredSize);
    if (!ReadRawRange(DataOff, Entry.StoredSize, Stored.GetData()))
    {
        OutBytes.Reset();
        return false;
    }

    static constexpr int32 CompressedChunkSize = 0x8000;
    int32 OutPos = 0;
    for (int32 i = 0; i < Entry.ChunkSizes.Num() && OutPos < OutBytes.Num(); ++i)
    {
        const int32 CompOff = i * CompressedChunkSize;
        if (CompOff >= Stored.Num())
        {
            OutBytes.Reset();
            return false;
        }
        const int32 CompLen = FMath::Min(CompressedChunkSize, Stored.Num() - CompOff);
        const int32 DestLen = FMath::Min<int32>(static_cast<int32>(Entry.ChunkSizes[i]), OutBytes.Num() - OutPos);
        if (!InflateIntoFixed(Stored.GetData() + CompOff, CompLen, OutBytes.GetData() + OutPos, DestLen))
        {
            OutBytes.Reset();
            return false;
        }
        OutPos += DestLen;
    }

    if (OutPos < OutBytes.Num())
    {
        FMemory::Memzero(OutBytes.GetData() + OutPos, OutBytes.Num() - OutPos);
    }
    return true;
}

// -----------------------------------------------------------------------------
// FAlbionBnkFileSystem
// -----------------------------------------------------------------------------

uint32 FAlbionBnkFileSystem::Fnv1Hash(const FString& Text)
{
    uint32 H = 0x811C9DC5u;
    FTCHARToUTF8 Utf8(*Text);
    const uint8* Data = reinterpret_cast<const uint8*>(Utf8.Get());
    for (int32 i = 0; i < Utf8.Length(); ++i)
    {
        H = (H * 0x01000193u) ^ Data[i];
    }
    return H;
}

uint32 FAlbionBnkFileSystem::HashResourcePath(const FString& Path)
{
    FString Norm = NormalizeVirtualPath(Path);
    Norm.ReplaceInline(TEXT("/"), TEXT("\\"));
    return Fnv1Hash(Norm);
}

FString FAlbionBnkFileSystem::NormalizeVirtualPath(const FString& Path)
{
    FString Out = Path;
    Out.ReplaceInline(TEXT("\\"), TEXT("/"));
    Out = Out.ToLower();
    if (Out.StartsWith(TEXT("game:/")))
    {
        Out.RightChopInline(6);
    }
    else if (Out.StartsWith(TEXT("game:")))
    {
        Out.RightChopInline(5);
    }
    while (Out.StartsWith(TEXT("/")))
    {
        Out.RightChopInline(1);
    }
    return Out;
}

void FAlbionBnkFileSystem::Clear()
{
    FScopeLock Lock(&AccessLock);
    VirtualFiles.Reset();
    HashToPath.Reset();
    Archives.Reset();
    bMounted = false;
}

void FAlbionBnkFileSystem::RegisterAliasIfAbsent(const FString& AliasPath, const FVirtualFileEntry& Entry, bool bPreferNew)
{
    const FString Norm = NormalizeVirtualPath(AliasPath);
    if (Norm.IsEmpty()) return;

    if (const FVirtualFileEntry* Existing = VirtualFiles.Find(Norm))
    {
        if (!bPreferNew && Entry.KnownSize <= Existing->KnownSize)
        {
            return;
        }
    }

    FVirtualFileEntry Copy = Entry;
    Copy.VirtualPath = Norm;
    VirtualFiles.Add(Norm, MoveTemp(Copy));
}

void FAlbionBnkFileSystem::RegisterFile(const FString& VirtualPath, FVirtualFileEntry&& Entry, bool bPreferNew)
{
    const FString Norm = NormalizeVirtualPath(VirtualPath);
    if (Norm.IsEmpty()) return;

    Entry.VirtualPath = Norm;

    // Match Engine_BnkFileSystem.Insert: preserve shadowed entries in Alternates so split
    // .mdl (104-byte header in globals_model_headers.bnk + payload in globals_models/region)
    // and split .tex (header + payload) are rejoined transparently on read.
    if (FVirtualFileEntry* Existing = VirtualFiles.Find(Norm))
    {
        if (bPreferNew || Entry.KnownSize > Existing->KnownSize)
        {
            FVirtualFileEntry Prev = MoveTemp(*Existing);
            TArray<FVirtualFileEntry> PrevAlts = MoveTemp(Prev.Alternates);
            Entry.Alternates.Add(MoveTemp(Prev));
            for (FVirtualFileEntry& Alt : PrevAlts)
            {
                Entry.Alternates.Add(MoveTemp(Alt));
            }
            *Existing = MoveTemp(Entry);
        }
        else
        {
            Existing->Alternates.Add(MoveTemp(Entry));
            return;
        }
    }
    else
    {
        VirtualFiles.Add(Norm, MoveTemp(Entry));
    }

    const FVirtualFileEntry& Stored = VirtualFiles[Norm];

    // Register FNV-1 hashes in both spellings (with and without "data/")
    FString GuestSpell = Norm;
    GuestSpell.ReplaceInline(TEXT("/"), TEXT("\\"));
    const uint32 H1 = Fnv1Hash(GuestSpell);
    if (!HashToPath.Contains(H1))
    {
        HashToPath.Add(H1, Norm);
    }

    static const FString DataPrefixBack(TEXT("data\\"));
    if (GuestSpell.StartsWith(DataPrefixBack))
    {
        const uint32 H2 = Fnv1Hash(GuestSpell.Mid(DataPrefixBack.Len()));
        if (!HashToPath.Contains(H2))
        {
            HashToPath.Add(H2, Norm);
        }
    }
    else
    {
        const uint32 H2 = Fnv1Hash(DataPrefixBack + GuestSpell);
        if (!HashToPath.Contains(H2))
        {
            HashToPath.Add(H2, Norm);
        }
    }

    // Culture aliasing for active English locales (en-us / en-uk -> locale-less language/...)
    FString NoData = Norm.StartsWith(TEXT("data/")) ? Norm.Mid(5) : Norm;
    if (NoData.StartsWith(TEXT("language/en-us/")))
    {
        const FString LocaleLess = TEXT("language/") + NoData.Mid(15);
        RegisterAliasIfAbsent(LocaleLess, Stored, bPreferNew);
    }
    else if (NoData.StartsWith(TEXT("language/en-uk/")))
    {
        const FString LocaleLess = TEXT("language/") + NoData.Mid(15);
        RegisterAliasIfAbsent(LocaleLess, Stored, false);
    }
}

void FAlbionBnkFileSystem::IndexArchive(const TSharedRef<FAlbionBnkArchive>& Archive, int32 Depth, bool bPreferNew)
{
    const TArray<FAlbionBnkEntry>& Entries = Archive->GetEntries();
    for (int32 i = 0; i < Entries.Num(); ++i)
    {
        const FAlbionBnkEntry& E = Entries[i];
        if (E.RelativePath.EndsWith(TEXT(".bnk.dat"), ESearchCase::IgnoreCase))
        {
            continue;
        }
        if (Depth < 3 && E.RelativePath.EndsWith(TEXT(".bnk"), ESearchCase::IgnoreCase))
        {
            FString SubErr;
            TSharedPtr<FAlbionBnkArchive> Sub;
            if (!E.bIsCompressed)
            {
                Sub = FAlbionBnkArchive::OpenSlice(
                    E.RelativePath, Archive, Archive->GetEntryDataOffset(E), E.Size, SubErr);
            }
            else if (E.Size <= 256u * 1024u * 1024u)
            {
                // Expand nested compressed banks (globals_models, globals_model_headers, etc.)
                TArray<uint8> Bytes;
                if (Archive->ReadEntryBytes(E, Bytes))
                {
                    Sub = FAlbionBnkArchive::OpenMemory(E.RelativePath, MoveTemp(Bytes), SubErr);
                }
            }

            if (Sub.IsValid())
            {
                Archives.Add(Sub.ToSharedRef());
                IndexArchive(Sub.ToSharedRef(), Depth + 1, bPreferNew);
                continue;
            }
        }

        FVirtualFileEntry VEntry;
        VEntry.bIsLoose = false;
        VEntry.Archive = Archive;
        VEntry.EntryIndex = i;
        VEntry.KnownSize = static_cast<int64>(E.Size);
        RegisterFile(E.RelativePath, MoveTemp(VEntry), bPreferNew);
    }
}

void FAlbionBnkFileSystem::IndexLooseFiles(const FString& RootDir)
{
    TArray<FString> FoundFiles;
    IFileManager::Get().FindFilesRecursive(FoundFiles, *RootDir, TEXT("*.*"), true, false);
    FoundFiles.Sort();

    FString Base = FPaths::ConvertRelativePathToFull(RootDir);
    FPaths::NormalizeDirectoryName(Base);

    for (const FString& FullPath : FoundFiles)
    {
        if (FullPath.EndsWith(TEXT(".bnk"), ESearchCase::IgnoreCase) ||
            FullPath.EndsWith(TEXT(".bnk.dat"), ESearchCase::IgnoreCase) ||
            FullPath.EndsWith(TEXT(".xex"), ESearchCase::IgnoreCase) ||
            FullPath.EndsWith(TEXT(".xexp"), ESearchCase::IgnoreCase))
        {
            continue;
        }
        FString Rel = FullPath;
        FPaths::MakePathRelativeTo(Rel, *(Base + TEXT("/")));
        FVirtualFileEntry VEntry;
        VEntry.bIsLoose = true;
        VEntry.DiskPath = FullPath;
        VEntry.KnownSize = FMath::Max<int64>(0, IFileManager::Get().FileSize(*FullPath));
        RegisterFile(Rel, MoveTemp(VEntry), true);
    }
}

bool FAlbionBnkFileSystem::Mount(const FString& GameDirectory, const FString& UpdateDirectory)
{
    const double StartSec = FPlatformTime::Seconds();
    Clear();

    if (!IFileManager::Get().DirectoryExists(*GameDirectory))
    {
        UE_LOG(LogAlbionHost, Error, TEXT("[BNK] Game directory does not exist: %s"), *GameDirectory);
        return false;
    }

    auto MountBanksIn = [this](const FString& Dir, bool bPreferNew)
    {
        if (Dir.IsEmpty() || !IFileManager::Get().DirectoryExists(*Dir)) return;
        TArray<FString> Banks;
        IFileManager::Get().FindFilesRecursive(Banks, *Dir, TEXT("*.bnk"), true, false);
        Banks.Sort();
        for (const FString& BankPath : Banks)
        {
            FString Err;
            if (TSharedPtr<FAlbionBnkArchive> Arch = FAlbionBnkArchive::OpenFile(BankPath, Err))
            {
                Archives.Add(Arch.ToSharedRef());
                IndexArchive(Arch.ToSharedRef(), 0, bPreferNew);
            }
            else
            {
                UE_LOG(LogAlbionHost, Warning, TEXT("[BNK] Skipping %s: %s"), *BankPath, *Err);
            }
        }
    };

    MountBanksIn(GameDirectory, false);
    MountBanksIn(UpdateDirectory, true);
    IndexLooseFiles(GameDirectory);

    bMounted = true;
    UE_LOG(LogAlbionHost, Display,
        TEXT("[BNK] Mounted %d archives, %d files, %d resource hashes in %.2fs"),
        Archives.Num(), VirtualFiles.Num(), HashToPath.Num(), FPlatformTime::Seconds() - StartSec);
    return true;
}

const FAlbionBnkFileSystem::FVirtualFileEntry* FAlbionBnkFileSystem::FindEntryLocked(const FString& VirtualPath) const
{
    const FString Norm = NormalizeVirtualPath(VirtualPath);
    if (Norm.IsEmpty()) return nullptr;

    if (const FVirtualFileEntry* Found = VirtualFiles.Find(Norm)) return Found;
    if (!Norm.StartsWith(TEXT("data/")))
    {
        if (const FVirtualFileEntry* Found = VirtualFiles.Find(TEXT("data/") + Norm)) return Found;
    }
    else
    {
        if (const FVirtualFileEntry* Found = VirtualFiles.Find(Norm.Mid(5))) return Found;
    }

    // Culture fallback if guest requests locale-less language/...
    const FString NoData = Norm.StartsWith(TEXT("data/")) ? Norm.Mid(5) : Norm;
    if (NoData.StartsWith(TEXT("language/")))
    {
        const FString Rest = NoData.Mid(9);
        if (const FVirtualFileEntry* Us = VirtualFiles.Find(TEXT("language/en-us/") + Rest)) return Us;
        if (const FVirtualFileEntry* UsData = VirtualFiles.Find(TEXT("data/language/en-us/") + Rest)) return UsData;
        if (const FVirtualFileEntry* Uk = VirtualFiles.Find(TEXT("language/en-uk/") + Rest)) return Uk;
        if (const FVirtualFileEntry* UkData = VirtualFiles.Find(TEXT("data/language/en-uk/") + Rest)) return UkData;
    }

    return nullptr;
}

bool FAlbionBnkFileSystem::FileExists(const FString& VirtualPath) const
{
    FScopeLock Lock(&AccessLock);
    return FindEntryLocked(VirtualPath) != nullptr;
}

namespace
{
    bool HasMeshFileMagic(const TArray<uint8>& Bytes)
    {
        return Bytes.Num() >= 8 &&
            (FMemory::Memcmp(Bytes.GetData(), "MeshFile", 8) == 0 ||
             FMemory::Memcmp(Bytes.GetData(), "DefMeshF", 8) == 0);
    }

    bool LooksLikeTexHeader(const TArray<uint8>& Bytes)
    {
        // Match Engine_TexHeader.LooksLikeHeader: Fable II .tex headers are >= 84 bytes and
        // begin with a negative big-endian int32 (-Version), <= 4096 bytes.
        if (Bytes.Num() < 84 || Bytes.Num() > 4096)
        {
            return false;
        }
        return (Bytes[0] & 0x80u) != 0u;
    }
}

void FAlbionBnkFileSystem::AddMemoryFile(const FString& VirtualPath, TArray<uint8>&& Bytes)
{
    FScopeLock Lock(&AccessLock);
    FVirtualFileEntry VEntry;
    VEntry.bIsMemory = true;
    VEntry.KnownSize = Bytes.Num();
    VEntry.MemoryBytes = MoveTemp(Bytes);
    RegisterFile(VirtualPath, MoveTemp(VEntry), true);
}

bool FAlbionBnkFileSystem::ReadSingleEntry(const FVirtualFileEntry& Entry, TArray<uint8>& OutBytes)
{
    if (Entry.bIsMemory)
    {
        OutBytes = Entry.MemoryBytes;
        return true;
    }
    if (Entry.bIsLoose)
    {
        return FFileHelper::LoadFileToArray(OutBytes, *Entry.DiskPath);
    }
    if (Entry.Archive.IsValid() && Entry.Archive->GetEntries().IsValidIndex(Entry.EntryIndex))
    {
        return Entry.Archive->ReadEntryBytes(Entry.Archive->GetEntries()[Entry.EntryIndex], OutBytes);
    }
    return false;
}

int64 FAlbionBnkFileSystem::GetFileSize(const FString& VirtualPath) const
{
    FScopeLock Lock(&AccessLock);
    const FVirtualFileEntry* Found = FindEntryLocked(VirtualPath);
    if (!Found)
    {
        return -1;
    }

    // Account for joined 104-byte .mdl header + payload without inflating the archive
    if (!Found->bIsLoose && Found->Alternates.Num() > 0 && Found->VirtualPath.EndsWith(TEXT(".mdl")))
    {
        if (Found->KnownSize > 104)
        {
            for (const FVirtualFileEntry& Alt : Found->Alternates)
            {
                if (Alt.KnownSize == 104)
                {
                    return Found->KnownSize + 104;
                }
            }
        }
        else if (Found->KnownSize == 104)
        {
            for (const FVirtualFileEntry& Alt : Found->Alternates)
            {
                if (Alt.KnownSize > 104)
                {
                    return 104 + Alt.KnownSize;
                }
            }
        }
    }

    return Found->KnownSize;
}

bool FAlbionBnkFileSystem::ReadFile(const FString& VirtualPath, TArray<uint8>& OutBytes) const
{
    FVirtualFileEntry EntryCopy;
    {
        FScopeLock Lock(&AccessLock);
        const FVirtualFileEntry* Found = FindEntryLocked(VirtualPath);
        if (!Found)
        {
            return false;
        }
        EntryCopy = *Found;
    }

    TArray<uint8> Own;
    if (!ReadSingleEntry(EntryCopy, Own))
    {
        return false;
    }

    // Rejoin split .mdl (104-byte header in globals_model_headers.bnk + payload in globals_models/region)
    if (!EntryCopy.bIsLoose && EntryCopy.Alternates.Num() > 0 && EntryCopy.VirtualPath.EndsWith(TEXT(".mdl")))
    {
        const bool bOwnIsHeader = HasMeshFileMagic(Own);
        for (const FVirtualFileEntry& Alt : EntryCopy.Alternates)
        {
            TArray<uint8> Other;
            if (!ReadSingleEntry(Alt, Other))
            {
                continue;
            }
            if (HasMeshFileMagic(Other) != bOwnIsHeader)
            {
                const TArray<uint8>& Header = bOwnIsHeader ? Own : Other;
                const TArray<uint8>& Payload = bOwnIsHeader ? Other : Own;
                OutBytes.SetNumUninitialized(Header.Num() + Payload.Num());
                FMemory::Memcpy(OutBytes.GetData(), Header.GetData(), Header.Num());
                FMemory::Memcpy(OutBytes.GetData() + Header.Num(), Payload.GetData(), Payload.Num());
                return true;
            }
        }
    }

    // Rejoin split .tex (small header + payload)
    if (!EntryCopy.bIsLoose && EntryCopy.Alternates.Num() > 0 && EntryCopy.VirtualPath.EndsWith(TEXT(".tex")))
    {
        const bool bOwnIsHdr = LooksLikeTexHeader(Own);
        for (const FVirtualFileEntry& Alt : EntryCopy.Alternates)
        {
            TArray<uint8> Other;
            if (!ReadSingleEntry(Alt, Other))
            {
                continue;
            }
            if (LooksLikeTexHeader(Other) != bOwnIsHdr)
            {
                const TArray<uint8>& Header = bOwnIsHdr ? Own : Other;
                const TArray<uint8>& Payload = bOwnIsHdr ? Other : Own;
                OutBytes.SetNumUninitialized(Header.Num() + Payload.Num());
                FMemory::Memcpy(OutBytes.GetData(), Header.GetData(), Header.Num());
                FMemory::Memcpy(OutBytes.GetData() + Header.Num(), Payload.GetData(), Payload.Num());
                return true;
            }
        }
    }

    OutBytes = MoveTemp(Own);
    return true;
}

int32 FAlbionBnkFileSystem::ReadFileInto(const FString& VirtualPath, uint8* Dst, int32 Capacity) const
{
    if (!Dst || Capacity <= 0)
    {
        return -1;
    }
    TArray<uint8> Bytes;
    if (!ReadFile(VirtualPath, Bytes))
    {
        return -1;
    }
    const int32 Copied = FMath::Min(Bytes.Num(), Capacity);
    if (Copied > 0)
    {
        FMemory::Memcpy(Dst, Bytes.GetData(), Copied);
    }
    return Copied;
}

bool FAlbionBnkFileSystem::ResolveHash(uint32 Hash, FString& OutVirtualPath) const
{
    FScopeLock Lock(&AccessLock);
    if (const FString* Found = HashToPath.Find(Hash))
    {
        OutVirtualPath = *Found;
        return true;
    }
    return false;
}

bool FAlbionBnkFileSystem::ReadFileByHash(uint32 Hash, TArray<uint8>& OutBytes, FString& OutVirtualPath) const
{
    if (!ResolveHash(Hash, OutVirtualPath))
    {
        return false;
    }
    return ReadFile(OutVirtualPath, OutBytes);
}

void FAlbionBnkFileSystem::FindFiles(const FString& SubstringFilter, const FString& ExtensionFilter, TArray<FString>& OutPaths) const
{
    OutPaths.Reset();
    const FString SubLower = SubstringFilter.ToLower();
    const FString ExtLower = ExtensionFilter.ToLower();

    FScopeLock Lock(&AccessLock);
    for (const auto& Pair : VirtualFiles)
    {
        const FString& Path = Pair.Key;
        if (!ExtLower.IsEmpty() && !Path.EndsWith(ExtLower))
        {
            continue;
        }
        if (!SubLower.IsEmpty() && !Path.Contains(SubLower))
        {
            continue;
        }
        OutPaths.Add(Path);
    }
    OutPaths.Sort();
}
