#pragma once

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"

struct FAlbionBnkEntry
{
    FString RelativePath;
    uint32 Offset = 0;
    uint32 Size = 0;
    uint32 StoredSize = 0;
    bool bIsCompressed = false;
    TArray<uint32> ChunkSizes;
};

class FAlbionBnkArchive : public TSharedFromThis<FAlbionBnkArchive>
{
public:
    ~FAlbionBnkArchive();

    static TSharedPtr<FAlbionBnkArchive> OpenFile(const FString& FilePath, FString& OutError);
    static TSharedPtr<FAlbionBnkArchive> OpenSlice(
        const FString& VirtualName,
        const TSharedRef<FAlbionBnkArchive>& Parent,
        int64 SliceOffset,
        int64 SliceSize,
        FString& OutError);
    static TSharedPtr<FAlbionBnkArchive> OpenMemory(
        const FString& VirtualName,
        TArray<uint8>&& Bytes,
        FString& OutError);

    const FString& GetName() const { return ArchiveName; }
    const TArray<FAlbionBnkEntry>& GetEntries() const { return Entries; }
    int64 GetEntryDataOffset(const FAlbionBnkEntry& Entry) const;

    bool ReadEntryBytes(const FAlbionBnkEntry& Entry, TArray<uint8>& OutBytes) const;
    bool ReadRawRange(int64 Offset, int64 Length, uint8* OutBuffer) const;

    static bool InflateAuto(const uint8* Src, int32 SrcLen, TArray<uint8>& OutBytes, int32 ExpectedSizeHint = 0);
    static bool InflateIntoFixed(const uint8* Src, int32 SrcLen, uint8* Dst, int32 DstLen);

private:
    bool ParseFromSource(FString& OutError);

    FString ArchiveName;
    FString DiskPath;
    TSharedPtr<FAlbionBnkArchive> ParentArchive;
    int64 ParentSliceOffset = 0;
    int64 SourceSize = 0;
    TArray<uint8> OwnedMemory;

    int32 FormatVersion = 0;
    bool bFileDataCompressed = false;
    uint32 DataBaseOffset = 0;
    bool bOffsetsAreAbsolute = false;
    TArray<FAlbionBnkEntry> Entries;

    mutable FCriticalSection FileLock;
    mutable IFileHandle* CachedFileHandle = nullptr;
};

class FAlbionBnkFileSystem
{
public:
    static uint32 Fnv1Hash(const FString& Text);
    static uint32 HashResourcePath(const FString& Path);
    static FString NormalizeVirtualPath(const FString& Path);

    bool Mount(const FString& GameDirectory, const FString& UpdateDirectory = FString());
    void AddMemoryFile(const FString& VirtualPath, TArray<uint8>&& Bytes);
    void Clear();

    bool IsMounted() const { return bMounted; }
    int32 GetFileCount() const { return VirtualFiles.Num(); }
    int32 GetArchiveCount() const { return Archives.Num(); }
    int32 GetHashCount() const { return HashToPath.Num(); }

    bool FileExists(const FString& VirtualPath) const;
    int64 GetFileSize(const FString& VirtualPath) const;
    bool ReadFile(const FString& VirtualPath, TArray<uint8>& OutBytes) const;
    int32 ReadFileInto(const FString& VirtualPath, uint8* Dst, int32 Capacity) const;
    bool ResolveHash(uint32 Hash, FString& OutVirtualPath) const;
    bool ReadFileByHash(uint32 Hash, TArray<uint8>& OutBytes, FString& OutVirtualPath) const;
    void FindFiles(const FString& SubstringFilter, const FString& ExtensionFilter, TArray<FString>& OutPaths) const;

private:
    struct FVirtualFileEntry
    {
        FString VirtualPath;
        bool bIsLoose = false;
        bool bIsMemory = false;
        FString DiskPath;
        TArray<uint8> MemoryBytes;
        int64 KnownSize = 0;
        TSharedPtr<FAlbionBnkArchive> Archive;
        int32 EntryIndex = -1;
        TArray<FVirtualFileEntry> Alternates;
    };

    static bool ReadSingleEntry(const FVirtualFileEntry& Entry, TArray<uint8>& OutBytes);
    const FVirtualFileEntry* FindEntryLocked(const FString& VirtualPath) const;
    void IndexArchive(const TSharedRef<FAlbionBnkArchive>& Archive, int32 Depth, bool bPreferNew);
    void IndexLooseFiles(const FString& RootDir);
    void RegisterFile(const FString& VirtualPath, FVirtualFileEntry&& Entry, bool bPreferNew);
    void RegisterAliasIfAbsent(const FString& AliasPath, const FVirtualFileEntry& Entry, bool bPreferNew);

    bool bMounted = false;
    TArray<TSharedRef<FAlbionBnkArchive>> Archives;
    TMap<FString, FVirtualFileEntry> VirtualFiles;
    TMap<uint32, FString> HashToPath;
    mutable FCriticalSection AccessLock;
};
