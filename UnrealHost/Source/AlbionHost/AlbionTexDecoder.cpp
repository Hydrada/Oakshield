#include "AlbionTexDecoder.h"
#include "AlbionAssetDecoders.h"

namespace
{
    inline uint32 ReadU32BE(const uint8* P)
    {
        return (static_cast<uint32>(P[0]) << 24) |
               (static_cast<uint32>(P[1]) << 16) |
               (static_cast<uint32>(P[2]) << 8)  |
               static_cast<uint32>(P[3]);
    }

    inline int32 ReadI32BE(const uint8* P)
    {
        return static_cast<int32>(ReadU32BE(P));
    }

    inline uint16 ReadU16BE(const uint8* P)
    {
        return static_cast<uint16>((static_cast<uint16>(P[0]) << 8) | P[1]);
    }

    inline void SwapWords16(uint8* Data, int32 Len)
    {
        for (int32 i = 0; i + 1 < Len; i += 2)
        {
            const uint8 T = Data[i];
            Data[i] = Data[i + 1];
            Data[i + 1] = T;
        }
    }

    inline void SwapWords32(uint8* Data, int32 Len)
    {
        for (int32 i = 0; i + 3 < Len; i += 4)
        {
            const uint8 A = Data[i];
            const uint8 B = Data[i + 1];
            Data[i] = Data[i + 3];
            Data[i + 1] = Data[i + 2];
            Data[i + 2] = B;
            Data[i + 3] = A;
        }
    }

    inline int32 ClampInt(int32 V, int32 Lo, int32 Hi)
    {
        return V < Lo ? Lo : (V > Hi ? Hi : V);
    }

    static constexpr int32 GOpTable[62][3] =
    {
        { 0, -1, 0 }, { 0, -2, 0 }, { 0, -3, 0 }, { 0, -4, 0 }, { 0, -5, 0 },
        { 0, 0, -1 }, { 0, -1, -1 }, { 0, -2, -1 }, { 0, -3, -1 }, { 0, -4, -1 }, { 0, -5, -1 },
        { 0, 0, -2 }, { 0, -1, -2 }, { 0, -2, -2 }, { 0, -3, -2 },
        { 0, 0, -3 }, { 0, -1, -3 }, { 0, -2, -3 },
        { 0, 0, -4 }, { 0, -1, -4 },
        { 0, 0, -5 }, { 0, -1, -5 },
        { 1, -1, 0 }, { 1, -2, 0 }, { 1, -3, 0 }, { 1, -4, 0 },
        { 1, 0, -1 }, { 1, -1, -1 }, { 1, -2, -1 }, { 1, -3, -1 }, { 1, -4, -1 },
        { 1, 0, -2 }, { 1, -1, -2 }, { 1, -2, -2 },
        { 1, 0, -3 }, { 1, -1, -3 },
        { 1, 0, -4 }, { 1, -1, -4 },
        { 2, -1, 0 }, { 2, -2, 0 }, { 2, -3, 0 }, { 2, -4, 0 },
        { 2, 0, -1 }, { 2, -1, -1 }, { 2, -2, -1 }, { 2, -3, -1 }, { 2, -4, -1 },
        { 2, 0, -2 }, { 2, -1, -2 }, { 2, -2, -2 },
        { 2, 0, -3 }, { 2, -1, -3 },
        { 2, 0, -4 }, { 2, -1, -4 },
        { 3, -1, 0 }, { 3, -2, 0 },
        { 3, 0, -1 }, { 3, -1, -1 }, { 3, -2, -1 },
        { 3, 0, -2 }, { 3, -1, -2 },
        { 4, 0, 0 },
    };

    static constexpr int32 GDeltaTable[122][3] =
    {
        { -3, -5, -3 }, { -3, -5, -2 }, { -3, -5, -1 },
        { -3, -3, -3 }, { -3, -3, -2 }, { -3, -3, -1 },
        { -2, -5, -3 }, { -2, -5, -2 }, { -2, -5, -1 }, { -2, -5, 0 },
        { -2, -3, -3 }, { -2, -3, -2 }, { -2, -3, -1 }, { -2, -3, 0 },
        { -2, -1, -2 }, { -2, -1, -1 }, { -2, -1, 0 },
        { -2, 0, -2 }, { -2, 0, -1 }, { -2, 0, 0 },
        { -2, 1, -2 }, { -2, 1, -1 }, { -2, 1, 0 },
        { -1, -5, -3 }, { -1, -5, -2 }, { -1, -5, -1 }, { -1, -5, 0 },
        { -1, -3, -3 }, { -1, -3, -2 }, { -1, -3, -1 }, { -1, -3, 0 }, { -1, -3, 1 },
        { -1, -1, -2 }, { -1, -1, -1 }, { -1, -1, 0 }, { -1, -1, 1 },
        { -1, 0, -2 }, { -1, 0, -1 }, { -1, 0, 0 }, { -1, 0, 1 },
        { -1, 1, -2 }, { -1, 1, -1 }, { -1, 1, 0 }, { -1, 1, 1 },
        { -1, 3, -1 }, { -1, 3, 0 }, { -1, 3, 1 },
        { 0, -5, -2 }, { 0, -5, -1 }, { 0, -5, 0 },
        { 0, -3, -2 }, { 0, -3, -1 }, { 0, -3, 0 }, { 0, -3, 1 },
        { 0, -1, -2 }, { 0, -1, -1 }, { 0, -1, 0 }, { 0, -1, 1 }, { 0, -1, 2 },
        { 0, 0, -2 }, { 0, 0, -1 }, { 0, 0, 1 }, { 0, 0, 2 },
        { 0, 1, -2 }, { 0, 1, -1 }, { 0, 1, 0 }, { 0, 1, 1 }, { 0, 1, 2 },
        { 0, 3, -1 }, { 0, 3, 0 }, { 0, 3, 1 }, { 0, 3, 2 },
        { 0, 5, 0 }, { 0, 5, 1 }, { 0, 5, 2 },
        { 1, -3, -1 }, { 1, -3, 0 }, { 1, -3, 1 },
        { 1, -1, -1 }, { 1, -1, 0 }, { 1, -1, 1 }, { 1, -1, 2 },
        { 1, 0, -1 }, { 1, 0, 0 }, { 1, 0, 1 }, { 1, 0, 2 },
        { 1, 1, -1 }, { 1, 1, 0 }, { 1, 1, 1 }, { 1, 1, 2 },
        { 1, 3, -1 }, { 1, 3, 0 }, { 1, 3, 1 }, { 1, 3, 2 }, { 1, 3, 3 },
        { 1, 5, 0 }, { 1, 5, 1 }, { 1, 5, 2 }, { 1, 5, 3 },
        { 2, -1, 0 }, { 2, -1, 1 }, { 2, -1, 2 },
        { 2, 0, 0 }, { 2, 0, 1 }, { 2, 0, 2 },
        { 2, 1, 0 }, { 2, 1, 1 }, { 2, 1, 2 },
        { 2, 3, 0 }, { 2, 3, 1 }, { 2, 3, 2 }, { 2, 3, 3 },
        { 2, 5, 0 }, { 2, 5, 1 }, { 2, 5, 2 }, { 2, 5, 3 },
        { 3, 3, 1 }, { 3, 3, 2 }, { 3, 3, 3 },
        { 3, 5, 1 }, { 3, 5, 2 }, { 3, 5, 3 },
    };

    inline uint8 Dq6To8(int32 V)
    {
        V = ClampInt(V, 0, 63);
        return static_cast<uint8>((V * 255 + 31) / 63);
    }

    inline uint8 Dq4To8(int32 V)
    {
        V = ClampInt(V, 0, 15);
        return static_cast<uint8>((V * 255 + 7) / 15);
    }

    inline uint16 ApplyDelta565(uint16 C565, int32 DR, int32 DG, int32 DB)
    {
        const int32 R = ClampInt(((C565 >> 11) & 0x1F) + DR, 0, 31);
        const int32 G = ClampInt(((C565 >> 5) & 0x3F) + DG, 0, 63);
        const int32 B = ClampInt((C565 & 0x1F) + DB, 0, 31);
        return static_cast<uint16>((R << 11) | (G << 5) | B);
    }

    // Big-endian 32-bit word bit reader, reading from low bit up (exact port of Engine_LhTexCodec.BitReader)
    struct FLhBitReader
    {
        const uint8* Data = nullptr;
        int32 Length = 0;
        uint64 Window = 0;
        int32 Available = 0;
        int32 Next = 0;

        FLhBitReader(const uint8* InData, int32 InLen)
            : Data(InData), Length(InLen) {}

        int64 CurrentBit() const { return static_cast<int64>(Next) * 8 - Available; }
        int64 TotalBits() const { return static_cast<int64>(Length) * 8; }

        FORCEINLINE uint32 Peek(int32 N)
        {
            if (Available < 32)
            {
                const int32 At = Next;
                Next = At + 4;
                uint32 Word = 0;
                if (At + 4 <= Length)
                {
                    Word = ReadU32BE(Data + At);
                }
                else
                {
                    for (int32 k = 0; At + k < Length; ++k)
                    {
                        Word |= static_cast<uint32>(Data[At + k]) << (24 - 8 * k);
                    }
                }
                Window |= static_cast<uint64>(Word) << Available;
                Available += 32;
            }
            return static_cast<uint32>(Window & ((1ULL << N) - 1ULL));
        }

        FORCEINLINE void Skip(int32 N)
        {
            Window >>= N;
            Available -= N;
        }

        FORCEINLINE uint32 Read(int32 N)
        {
            const uint32 V = Peek(N);
            Skip(N);
            return V;
        }
    };

    struct FLhHuffTree
    {
        static constexpr int32 TableBits = 11;
        static constexpr uint16 TableSlow = 0;

        uint32 Freq[520] = {};
        int32 Sym[520] = {};
        int32 Left[520] = {};
        int32 Right[520] = {};
        int32 Heap[520] = {};
        int32 Count = 0;
        int32 HeapSize = 0;
        int32 Root = -1;
        uint16 Table[1 << TableBits] = {};

        int32 Alloc(uint32 InFreq, int32 InSym, int32 InLeft, int32 InRight)
        {
            const int32 I = Count++;
            Freq[I] = InFreq;
            Sym[I] = InSym;
            Left[I] = InLeft;
            Right[I] = InRight;
            return I;
        }

        void Push(int32 Node)
        {
            Heap[HeapSize] = Node;
            int32 I = HeapSize++;
            while (I > 0)
            {
                const int32 P = (I - 1) >> 1;
                if (Freq[Heap[P]] < Freq[Heap[I]]) break;
                const int32 T = Heap[P];
                Heap[P] = Heap[I];
                Heap[I] = T;
                I = P;
            }
        }

        int32 Pop()
        {
            const int32 Result = Heap[0];
            const int32 NewSize = --HeapSize;
            const int32 Last = Heap[NewSize];
            if (NewSize > 0)
            {
                Heap[0] = Last;
                int32 I = 0;
                while (true)
                {
                    const int32 L = 2 * I + 1;
                    if (L >= NewSize) break;
                    const int32 R = L + 1;
                    const int32 S = (R >= NewSize) ? L : ((Freq[Heap[R]] >= Freq[Heap[L]]) ? L : R);
                    if (Freq[Heap[I]] < Freq[Heap[S]]) break;
                    const int32 T = Heap[I];
                    Heap[I] = Heap[S];
                    Heap[S] = T;
                    I = S;
                }
            }
            return Result;
        }

        void Fill(int32 Node, uint32 Code, int32 Len)
        {
            if (Node < 0) return;
            if (Sym[Node] >= 0)
            {
                if (Len <= TableBits)
                {
                    const uint16 Entry = static_cast<uint16>(0x8000u | (Len << 10) | (Sym[Node] & 0x3FF));
                    const uint32 Step = 1u << Len;
                    for (uint32 j = Code; j < (1u << TableBits); j += Step)
                    {
                        Table[j] = Entry;
                    }
                }
                else
                {
                    Table[Code & ((1u << TableBits) - 1u)] = TableSlow;
                }
                return;
            }
            if (Len == TableBits)
            {
                Table[Code] = TableSlow;
                return;
            }
            Fill(Left[Node], Code, Len + 1);
            Fill(Right[Node], Code | (1u << Len), Len + 1);
        }

        void Build(const uint32* InFreqs, int32 NumSyms)
        {
            Count = 0;
            HeapSize = 0;
            for (int32 s = 0; s < NumSyms; ++s)
            {
                Push(Alloc(InFreqs[s], s, -1, -1));
            }
            while (HeapSize > 1)
            {
                const int32 A = Pop();
                const int32 B = Pop();
                Push(Alloc(Freq[A] + Freq[B], -1, A, B));
            }
            Root = HeapSize > 0 ? Pop() : -1;
            FMemory::Memzero(Table, sizeof(Table));
            if (Root >= 0)
            {
                Fill(Root, 0, 0);
            }
        }

        void ReadFable2Tree(FLhBitReader& Reader, int32 NumSyms)
        {
            uint32 F[256] = {};
            for (int32 i = 0; i < NumSyms; ++i)
            {
                const uint8 B = static_cast<uint8>(Reader.Read(8));
                F[i] = static_cast<uint32>(B & 0x0F) << ((B >> 4) & 0x0F);
            }
            Build(F, NumSyms);
        }

        FORCEINLINE int32 Decode(FLhBitReader& Reader) const
        {
            const uint16 Entry = Table[Reader.Peek(TableBits)];
            if (Entry != TableSlow)
            {
                Reader.Skip((Entry >> 10) & 0xF);
                return Entry & 0x3FF;
            }
            int32 N = Root;
            while (N >= 0 && Sym[N] < 0)
            {
                N = (Reader.Read(1) != 0) ? Right[N] : Left[N];
            }
            return N >= 0 ? Sym[N] : -1;
        }
    };

    bool DecodeLhCompressedMip(
        const uint8* Body, int32 Length, bool bComp11Layout,
        int32& OutWidth, int32& OutHeight, TArray<uint8>& OutBlocks, FString& OutError)
    {
        OutWidth = OutHeight = 0;
        OutBlocks.Reset();
        if (!Body || Length < 444)
        {
            OutError = TEXT("LhTex body too small");
            return false;
        }

        FLhBitReader Reader(Body, Length);
        const int32 MW = static_cast<int32>(Reader.Read(16));
        const int32 MH = static_cast<int32>(Reader.Read(16));
        if (MW <= 0 || MH <= 0 || MW > 8192 || MH > 8192 || (MW % 4) != 0 || (MH % 4) != 0)
        {
            OutError = FString::Printf(TEXT("Invalid LhTex dims %dx%d"), MW, MH);
            return false;
        }

        FLhHuffTree TreeIdx, TreeOp, TreeDel;
        TreeIdx.ReadFable2Tree(Reader, 256);
        TreeOp.ReadFable2Tree(Reader, 62);
        TreeDel.ReadFable2Tree(Reader, 122);
        if (TreeOp.Root < 0 || TreeIdx.Root < 0 || TreeDel.Root < 0)
        {
            OutError = TEXT("LhTex tree build failed");
            return false;
        }

        const int32 BW = MW / 4;
        const int32 BH = MH / 4;
        OutBlocks.SetNumUninitialized(BW * BH * 8);
        uint64* Output = reinterpret_cast<uint64*>(OutBlocks.GetData());

        int32 At = 0;
        for (int32 by = 0; by < BH; ++by)
        {
            for (int32 bx = 0; bx < BW; ++bx, ++At)
            {
                const int32 OpIdx = TreeOp.Decode(Reader);
                if (OpIdx < 0 || OpIdx >= 62)
                {
                    OutError = TEXT("LhTex op out of range");
                    return false;
                }
                const int32 Op = GOpTable[OpIdx][0];
                const int32 DX = GOpTable[OpIdx][1];
                const int32 DY = GOpTable[OpIdx][2];

                uint16 C0 = 0, C1 = 0;
                if (Op == 4)
                {
                    C0 = static_cast<uint16>(Reader.Read(16));
                    C1 = static_cast<uint16>(Reader.Read(16));
                }
                else
                {
                    const int32 RX = bx + DX;
                    const int32 RY = by + DY;
                    if (RX >= 0 && RY >= 0 && RX < BW && RY < BH)
                    {
                        const uint64 Ref = Output[RY * BW + RX];
                        C0 = static_cast<uint16>(Ref & 0xFFFFu);
                        C1 = static_cast<uint16>((Ref >> 16) & 0xFFFFu);
                    }
                    if (Op == 1 || Op == 3)
                    {
                        const int32 D = TreeDel.Decode(Reader);
                        if (D < 0 || D >= 122) { OutError = TEXT("LhTex delta0 out of range"); return false; }
                        C0 = ApplyDelta565(C0, GDeltaTable[D][0], GDeltaTable[D][1], GDeltaTable[D][2]);
                    }
                    if (Op == 2 || Op == 3)
                    {
                        const int32 D = TreeDel.Decode(Reader);
                        if (D < 0 || D >= 122) { OutError = TEXT("LhTex delta1 out of range"); return false; }
                        C1 = ApplyDelta565(C1, GDeltaTable[D][0], GDeltaTable[D][1], GDeltaTable[D][2]);
                    }
                    if (!bComp11Layout && C0 < C1)
                    {
                        const uint16 T = C0; C0 = C1; C1 = T;
                    }
                }

                uint64 Block = static_cast<uint64>(C0) | (static_cast<uint64>(C1) << 16);
                if (C0 != C1 || bComp11Layout)
                {
                    const int32 B0 = TreeIdx.Decode(Reader);
                    const int32 B1 = TreeIdx.Decode(Reader);
                    const int32 B2 = TreeIdx.Decode(Reader);
                    const int32 B3 = TreeIdx.Decode(Reader);
                    if (B0 < 0 || B1 < 0 || B2 < 0 || B3 < 0)
                    {
                        OutError = TEXT("LhTex idx decode failed");
                        return false;
                    }
                    const uint32 Indices =
                        static_cast<uint32>(B0 & 0x0F) |
                        (static_cast<uint32>(B1 & 0x0F) << 4) |
                        (static_cast<uint32>(B0 & 0xF0) << 4) |
                        (static_cast<uint32>(B1 & 0xF0) << 8) |
                        (static_cast<uint32>(B2 & 0x0F) << 16) |
                        (static_cast<uint32>(B3 & 0x0F) << 20) |
                        (static_cast<uint32>(B2 & 0xF0) << 20) |
                        (static_cast<uint32>(B3 & 0xF0) << 24);
                    Block |= static_cast<uint64>(Indices) << 32;
                }
                Output[At] = Block;
            }
        }

        if (Reader.CurrentBit() > Reader.TotalBits() + 32)
        {
            OutError = TEXT("LhTex ran past end of body");
            return false;
        }
        OutWidth = MW;
        OutHeight = MH;
        return true;
    }

    bool DecodeLhVariant(
        const uint8* Body, int32 Length, int32 Mode, int32 Width, int32 Height,
        TArray<uint8>& OutBlocks, FString& OutError)
    {
        OutBlocks.Reset();
        if (!Body || Length < 32 || Width <= 0 || Height <= 0 || (Width % 4) != 0 || (Height % 4) != 0)
        {
            OutError = TEXT("Variant invalid body/dims");
            return false;
        }

        FLhBitReader Reader(Body, Length);
        Reader.Read(16);
        Reader.Read(16);
        const int32 ModeFlag = static_cast<int32>(Reader.Read(4));
        Reader.Read(8);

        FLhHuffTree TreeA, TreeB, TreeC, TreeOp;
        TreeA.ReadFable2Tree(Reader, 64);
        TreeB.ReadFable2Tree(Reader, 32);
        TreeC.ReadFable2Tree(Reader, 64);
        TreeOp.ReadFable2Tree(Reader, 32);
        if (TreeOp.Root < 0 || TreeA.Root < 0 || TreeB.Root < 0 || TreeC.Root < 0)
        {
            OutError = TEXT("Variant tree build failed");
            return false;
        }

        const int32 BXCount = Width / 4;
        const int32 BYCount = Height / 4;
        OutBlocks.SetNumUninitialized(BXCount * BYCount * 8);
        uint64* Output = reinterpret_cast<uint64*>(OutBlocks.GetData());

        int32 RunRemaining = 0;
        int32 LastOpType = -1;
        uint8 LastV20 = 0;
        int32 At = 0;

        for (int32 by = 0; by < BYCount; ++by)
        {
            for (int32 bx = 0; bx < BXCount; ++bx, ++At)
            {
                int32 OpType = 0;
                uint8 V20 = 0;
                if (RunRemaining > 0)
                {
                    --RunRemaining;
                    OpType = LastOpType;
                    V20 = LastV20;
                }
                else
                {
                    const int32 OpSym = TreeOp.Decode(Reader);
                    if (OpSym < 0) { OutError = TEXT("Variant op decode failed"); return false; }
                    const int32 CountBits = OpSym & 7;
                    OpType = OpSym >> 3;
                    const int32 Extra = CountBits > 0 ? static_cast<int32>(Reader.Read(CountBits)) : 0;
                    RunRemaining = (1 << CountBits) + Extra - 1;
                    if (OpType == 2)
                    {
                        const int32 Bits = (ModeFlag == 1) ? static_cast<int32>(Reader.Read(4)) : static_cast<int32>(Reader.Read(8));
                        if (Mode == 1)
                        {
                            V20 = static_cast<uint8>((Bits & 0xF) | ((Bits & 0xF) << 4));
                        }
                        else if (ModeFlag == 1)
                        {
                            V20 = Dq4To8(Bits & 0xF);
                        }
                        else
                        {
                            V20 = static_cast<uint8>(Bits & 0xFF);
                        }
                    }
                    LastOpType = OpType;
                    LastV20 = V20;
                }

                switch (OpType)
                {
                    case 0: Output[At] = 0ULL; break;
                    case 1: Output[At] = ~0ULL; break;
                    case 2:
                        Output[At] = (Mode == 2)
                            ? static_cast<uint64>(V20) * 0x0101ULL
                            : static_cast<uint64>(V20) * 0x0101010101010101ULL;
                        break;
                    case 3:
                    {
                        const int32 SymA = TreeA.Decode(Reader);
                        const int32 SymB = TreeB.Decode(Reader);
                        if (SymA < 0 || SymB < 0) { OutError = TEXT("Variant A/B decode failed"); return false; }
                        const uint32 A0 = Dq6To8(SymA + SymB);
                        const uint32 A1 = Dq6To8(SymA - SymB);
                        uint64 Packed = 0;
                        for (int32 Iter = 0; Iter < 4; ++Iter)
                        {
                            const int32 C1 = TreeC.Decode(Reader);
                            const int32 C2 = TreeC.Decode(Reader);
                            if (C1 < 0 || C2 < 0) { OutError = TEXT("Variant C decode failed"); return false; }
                            Packed |= static_cast<uint64>(static_cast<uint32>((C1 & 0x3F) | ((C2 & 0x3F) << 6))) << (Iter * 12);
                        }
                        Output[At] = (Mode == 2)
                            ? (static_cast<uint64>(A0) | (static_cast<uint64>(A1) << 8) | (Packed << 16))
                            : (static_cast<uint64>(A0) | (static_cast<uint64>(A1) << 8));
                        break;
                    }
                    default:
                        OutError = TEXT("Variant invalid op type");
                        return false;
                }
            }
        }

        if (Reader.CurrentBit() > Reader.TotalBits() + 32)
        {
            OutError = TEXT("Variant ran past end");
            return false;
        }
        return true;
    }

    struct FTexHeaderParsed
    {
        int32 Version = 0;
        int32 HeaderSize = 84;
        int32 PayloadSize = 0;
        int32 TextureKind = 0;
        int32 Flags = 0;
        int32 Width = 0;
        int32 Height = 0;
        int32 PixelFormat = 0;
        int32 LevelCount = 1;
        int32 LevelOffsets[12] = {};
        int32 CodecId = 0;

        bool IsRaw() const { return (Flags & 0x02) != 0; }
        bool IsCube() const { return TextureKind == 2; }
        int32 BlockStride() const { return (CodecId == 1 || CodecId == 2 || CodecId == 3) ? 16 : 8; }
        EAlbionTexFormat SurfaceFormat() const
        {
            switch (PixelFormat)
            {
                case 35:  return EAlbionTexFormat::BC1;
                case 39:  return EAlbionTexFormat::BC3;
                case 40:  return EAlbionTexFormat::BC5;
                case 100: return EAlbionTexFormat::BC4;
                case 2:
                case 4:   return EAlbionTexFormat::BGRA8;
                default:  return EAlbionTexFormat::Unsupported;
            }
        }
        int32 TilingBlockBytes() const
        {
            switch (PixelFormat)
            {
                case 35:
                case 100: return 8;
                case 39:
                case 40:  return 16;
                case 2:
                case 4:   return 4;
                default:  return 0;
            }
        }
    };

    bool TryParseTexHeader(const TArray<uint8>& D, FTexHeaderParsed& H)
    {
        if (D.Num() < 84) return false;
        const int32 W0 = ReadI32BE(D.GetData());
        if (W0 >= 0) return false;
        H = FTexHeaderParsed{};
        H.Version = -W0;
        H.HeaderSize = 84;
        H.PayloadSize = ReadI32BE(D.GetData() + 0x04);
        H.TextureKind = ReadI32BE(D.GetData() + 0x08);
        H.Flags       = ReadI32BE(D.GetData() + 0x0C);
        H.Width       = ReadI32BE(D.GetData() + 0x10);
        H.Height      = ReadI32BE(D.GetData() + 0x14);
        H.PixelFormat = ReadI32BE(D.GetData() + 0x18);
        H.LevelCount  = ReadI32BE(D.GetData() + 0x1C);
        for (int32 i = 0; i < 12; ++i)
        {
            H.LevelOffsets[i] = ReadI32BE(D.GetData() + 0x20 + i * 4);
        }
        H.CodecId = ReadI32BE(D.GetData() + 0x50);
        return H.Width > 0 && H.Height > 0 && H.Width <= 8192 && H.Height <= 8192;
    }

    int32 PlaneBias(int32 CodecId, int32 PlaneIndex, int32 Stride)
    {
        if (Stride != 16) return 0;
        return (CodecId == 3) ? (PlaneIndex * 8) : ((PlaneIndex == 0) ? 8 : 0);
    }

    void ScatterBlocks(const uint8* Src, int32 SrcLen, uint8* Dst, int32 DstLen, int32 Blocks, int32 Stride, int32 Bias)
    {
        const int32 Count = FMath::Min(Blocks, SrcLen / 8);
        if (Stride == 8 && Bias == 0)
        {
            const int32 Bytes = FMath::Min(Count * 8, DstLen);
            if (Bytes > 0) FMemory::Memcpy(Dst, Src, Bytes);
            return;
        }
        for (int32 i = 0; i < Count; ++i)
        {
            const int32 T = i * Stride + Bias;
            if (T + 8 > DstLen) break;
            FMemory::Memcpy(Dst + T, Src + i * 8, 8);
        }
    }

    void FillConstantBlocks(uint8* Dst, int32 DstLen, int32 Blocks, int32 Stride, int32 Bias, uint32 Value, int32 CodecId, int32 PlaneIndex)
    {
        uint8 Block[8] = {};
        const bool bIsColour = (Stride != 16) || (CodecId != 3 && PlaneIndex == 0);
        if (bIsColour)
        {
            const int32 R = ((Value >> 16) & 0xFF) >> 3;
            const int32 G = ((Value >> 8) & 0xFF) >> 2;
            const int32 B = (Value & 0xFF) >> 3;
            const uint16 C565 = static_cast<uint16>((R << 11) | (G << 5) | B);
            Block[0] = static_cast<uint8>(C565 & 0xFF);
            Block[1] = static_cast<uint8>(C565 >> 8);
            Block[2] = Block[0];
            Block[3] = Block[1];
        }
        else if (CodecId == 1)
        {
            const uint8 Nibble = static_cast<uint8>((Value & 0xFF) >> 4);
            const uint8 Packed = static_cast<uint8>((Nibble << 4) | Nibble);
            FMemory::Memset(Block, Packed, 8);
        }
        else
        {
            const uint8 A = static_cast<uint8>(Value & 0xFF);
            Block[0] = A;
            Block[1] = A;
        }
        for (int32 i = 0; i < Blocks; ++i)
        {
            const int32 T = i * Stride + Bias;
            if (T + 8 > DstLen) break;
            FMemory::Memcpy(Dst + T, Block, 8);
        }
    }

    bool TryDecodePlaneLevel(
        const TArray<uint8>& D, int32 RecordOffset, const FTexHeaderParsed& Header,
        int32 Width, int32 Height, TArray<uint8>& OutBytes, FString& OutError)
    {
        OutBytes.Reset();
        if (RecordOffset < 0 || RecordOffset + 48 > D.Num())
        {
            OutError = TEXT("Plane record out of range");
            return false;
        }

        uint32 CompFlag[4], DataOffset[4], DataSize[4];
        for (int32 p = 0; p < 4; ++p)
        {
            const int32 B = RecordOffset + p * 12;
            CompFlag[p]   = ReadU32BE(D.GetData() + B);
            DataOffset[p] = ReadU32BE(D.GetData() + B + 4);
            DataSize[p]   = ReadU32BE(D.GetData() + B + 8);
        }

        const int32 Stride = Header.BlockStride();
        const int32 PlaneCount = (Stride == 16) ? 2 : 1;
        const int32 BlocksW = FMath::Max(1, (Width + 3) / 4);
        const int32 BlocksH = FMath::Max(1, (Height + 3) / 4);
        const int32 Blocks = BlocksW * BlocksH;
        const int32 Needed = Blocks * Stride;

        if (CompFlag[0] == 7u)
        {
            const int32 RawOff = RecordOffset + static_cast<int32>(DataOffset[0]);
            if (RawOff < 0 || RawOff + Needed > D.Num())
            {
                OutError = TEXT("Raw plane out of bounds");
                return false;
            }
            if (BlocksW < 32)
            {
                OutBytes.SetNumUninitialized(Needed);
                FMemory::Memcpy(OutBytes.GetData(), D.GetData() + RawOff, Needed);
                SwapWords16(OutBytes.GetData(), Needed);
                return true;
            }
            TArray<uint8> Staged;
            Staged.SetNumUninitialized(Needed);
            FMemory::Memcpy(Staged.GetData(), D.GetData() + RawOff, Needed);
            SwapWords16(Staged.GetData(), Needed);
            FAlbionAssetDecoders::UntileXbox360(Staged.GetData(), Needed, BlocksW, BlocksH, Stride, OutBytes);
            return OutBytes.Num() == Needed;
        }

        OutBytes.SetNumZeroed(Needed);
        bool bWroteAny = false;
        for (int32 p = 0; p < PlaneCount; ++p)
        {
            if (CompFlag[p] == 0u) continue;
            const int32 Bias = PlaneBias(Header.CodecId, p, Stride);
            const int32 BodyOff = RecordOffset + static_cast<int32>(DataOffset[p]);
            const int32 BodySize = static_cast<int32>(FMath::Min<uint64>(DataSize[p], static_cast<uint64>(FMath::Max(0, D.Num() - BodyOff))));

            if (CompFlag[p] == 1u || CompFlag[p] == 11u)
            {
                if (BodyOff < 0 || BodySize <= 0) { OutError = TEXT("Huffman plane out of range"); return false; }
                int32 DW = 0, DH = 0;
                TArray<uint8> Bc1;
                if (!DecodeLhCompressedMip(D.GetData() + BodyOff, BodySize, CompFlag[p] == 11u, DW, DH, Bc1, OutError))
                {
                    return false;
                }
                if (DW != Width || DH != Height)
                {
                    OutError = TEXT("Huffman plane dims mismatch");
                    return false;
                }
                ScatterBlocks(Bc1.GetData(), Bc1.Num(), OutBytes.GetData(), OutBytes.Num(), Blocks, Stride, Bias);
                bWroteAny = true;
            }
            else if (CompFlag[p] == 2u || CompFlag[p] == 3u)
            {
                if (BodyOff < 0 || BodySize <= 0) { OutError = TEXT("Variant plane out of range"); return false; }
                TArray<uint8> Vb;
                if (!DecodeLhVariant(D.GetData() + BodyOff, BodySize, static_cast<int32>(CompFlag[p]) - 1, Width, Height, Vb, OutError))
                {
                    return false;
                }
                ScatterBlocks(Vb.GetData(), Vb.Num(), OutBytes.GetData(), OutBytes.Num(), Blocks, Stride, Bias);
                bWroteAny = true;
            }
            else if (CompFlag[p] == 6u)
            {
                FillConstantBlocks(OutBytes.GetData(), OutBytes.Num(), Blocks, Stride, Bias, DataOffset[p], Header.CodecId, p);
                bWroteAny = true;
            }
            else
            {
                OutError = FString::Printf(TEXT("Unsupported CompFlag %u"), CompFlag[p]);
                return false;
            }
        }
        if (!bWroteAny)
        {
            OutError = TEXT("No live planes");
            return false;
        }
        return true;
    }

    bool TryDecodeBareChain(const uint8* Data, int32 Len, FAlbionDecodedTexture& OutTex, FString& OutError)
    {
        if (!Data || Len < 48) return false;
        if (!(ReadU32BE(Data) <= 24u && ReadU32BE(Data + 4) == 48u)) return false;

        int32 Off = 0;
        int32 NextW = 0, NextH = 0;
        EAlbionTexFormat Format = EAlbionTexFormat::Unsupported;

        while (Off + 48 <= Len)
        {
            const uint32 CompFlag = ReadU32BE(Data + Off);
            const uint32 DataOff  = ReadU32BE(Data + Off + 4);
            const uint32 DataSize = ReadU32BE(Data + Off + 8);
            const uint32 U3       = ReadU32BE(Data + Off + 12);
            const uint32 U4       = ReadU32BE(Data + Off + 16);
            const uint32 U5       = ReadU32BE(Data + Off + 20);
            if (DataOff != 48u || CompFlag > 24u) break;
            if (static_cast<int64>(Off) + 48 + DataSize > static_cast<int64>(Len) + 32) break;

            const int32 BodyStart = Off + 48;
            const int32 AvailBody = static_cast<int32>(FMath::Min<uint64>(DataSize, static_cast<uint64>(FMath::Max(0, Len - BodyStart))));
            const bool bHasSibling = (U3 <= 24u && U4 == 48u + DataSize && U5 > 0u &&
                                      static_cast<int64>(Off) + U4 + U5 <= static_cast<int64>(Len) + 32);

            FAlbionDecodedMip Mip;
            EAlbionTexFormat MipFmt = EAlbionTexFormat::Unsupported;

            if (CompFlag == 1u || CompFlag == 11u)
            {
                TArray<uint8> Colour;
                if (!DecodeLhCompressedMip(Data + BodyStart, AvailBody, CompFlag == 11u, Mip.Width, Mip.Height, Colour, OutError))
                {
                    break;
                }
                MipFmt = EAlbionTexFormat::BC1;
                Mip.Bytes = MoveTemp(Colour);
                if (bHasSibling && U3 == 3u)
                {
                    const int32 AlphaOff = Off + static_cast<int32>(U4);
                    const int32 AlphaSize = static_cast<int32>(FMath::Min<uint64>(U5, static_cast<uint64>(FMath::Max(0, Len - AlphaOff))));
                    TArray<uint8> Alpha;
                    FString AlphaErr;
                    if (DecodeLhVariant(Data + AlphaOff, AlphaSize, 2, Mip.Width, Mip.Height, Alpha, AlphaErr) &&
                        Alpha.Num() == Mip.Bytes.Num())
                    {
                        const int32 Blocks = Mip.Bytes.Num() / 8;
                        TArray<uint8> Joined;
                        Joined.SetNumUninitialized(Blocks * 16);
                        for (int32 b = 0; b < Blocks; ++b)
                        {
                            FMemory::Memcpy(Joined.GetData() + b * 16, Alpha.GetData() + b * 8, 8);
                            FMemory::Memcpy(Joined.GetData() + b * 16 + 8, Mip.Bytes.GetData() + b * 8, 8);
                        }
                        Mip.Bytes = MoveTemp(Joined);
                        MipFmt = EAlbionTexFormat::BC3;
                    }
                }
            }
            else if ((CompFlag == 2u || CompFlag == 3u || CompFlag == 4u) && AvailBody >= 444)
            {
                Mip.Width = ReadU16BE(Data + BodyStart);
                Mip.Height = ReadU16BE(Data + BodyStart + 2);
                if (!DecodeLhVariant(Data + BodyStart, AvailBody, 2, Mip.Width, Mip.Height, Mip.Bytes, OutError))
                {
                    break;
                }
                MipFmt = EAlbionTexFormat::BC4;
            }
            else if (CompFlag == 7u && NextW > 0 && NextH > 0)
            {
                Mip.Width = NextW;
                Mip.Height = NextH;
                const int32 BW = FMath::Max(1, (Mip.Width + 3) / 4);
                const int32 BH = FMath::Max(1, (Mip.Height + 3) / 4);
                const int32 Stride = (Format == EAlbionTexFormat::BC3) ? 16 : 8;
                const int32 Want = BW * BH * Stride;
                if (AvailBody < Want) break;
                Mip.Bytes.SetNumUninitialized(Want);
                FMemory::Memcpy(Mip.Bytes.GetData(), Data + BodyStart, Want);
                SwapWords16(Mip.Bytes.GetData(), Want);
                if (BW >= 32)
                {
                    TArray<uint8> Untiled;
                    FAlbionAssetDecoders::UntileXbox360(Mip.Bytes.GetData(), Want, BW, BH, Stride, Untiled);
                    Mip.Bytes = MoveTemp(Untiled);
                }
                MipFmt = Format;
            }
            else
            {
                break;
            }

            if (Format == EAlbionTexFormat::Unsupported)
            {
                Format = MipFmt;
                OutTex.Width = Mip.Width;
                OutTex.Height = Mip.Height;
                OutTex.Format = Format;
            }
            else if (MipFmt != Format || Mip.Width != NextW || Mip.Height != NextH)
            {
                break;
            }

            OutTex.Mips.Add(MoveTemp(Mip));
            NextW = FMath::Max(1, OutTex.Mips.Last().Width / 2);
            NextH = FMath::Max(1, OutTex.Mips.Last().Height / 2);
            if (OutTex.Mips.Last().Width <= 4 && OutTex.Mips.Last().Height <= 4)
            {
                break;
            }

            const int64 Advance = bHasSibling ? (static_cast<int64>(U4) + U5) : (48LL + DataSize);
            if (Advance <= 0) break;
            Off += static_cast<int32>(Advance);
        }

        return OutTex.Mips.Num() > 0;
    }

    void FinalizeAlphaAndPunchThrough(FAlbionDecodedTexture& Tex)
    {
        if (Tex.Mips.Num() == 0) return;

        if (Tex.Format == EAlbionTexFormat::BC1)
        {
            if (FAlbionTexDecoder::Bc1HasPunchThrough(Tex.Mips[0].Bytes.GetData(), Tex.Mips[0].Bytes.Num()))
            {
                // Decode BC1 punch-through mips to BGRA8 so 1-bit alpha cutouts render cleanly in Unreal
                bool bAnyTransparent = false;
                for (FAlbionDecodedMip& M : Tex.Mips)
                {
                    TArray<uint8> Bgra;
                    bool bTrans = false;
                    FAlbionTexDecoder::DecodeBc1ToBgra8(M.Bytes.GetData(), M.Width, M.Height, Bgra, bTrans);
                    M.Bytes = MoveTemp(Bgra);
                    bAnyTransparent |= bTrans;
                }
                Tex.Format = EAlbionTexFormat::BGRA8;
                Tex.bHasAlpha = bAnyTransparent;
                Tex.bHasCutoutAlpha = bAnyTransparent;
            }
        }
        else if (Tex.Format == EAlbionTexFormat::BC3)
        {
            Tex.bHasAlpha = true;
            Tex.bHasCutoutAlpha = FAlbionTexDecoder::Bc3HasTransparentAlpha(Tex.Mips[0].Bytes.GetData(), Tex.Mips[0].Bytes.Num());
        }
        else if (Tex.Format == EAlbionTexFormat::BGRA8)
        {
            const uint8* P = Tex.Mips[0].Bytes.GetData();
            const int32 N = Tex.Mips[0].Bytes.Num();
            bool bTrans = false;
            for (int32 i = 3; i < N; i += 4)
            {
                if (P[i] < 200) { bTrans = true; break; }
            }
            Tex.bHasAlpha = bTrans;
            Tex.bHasCutoutAlpha = bTrans;
        }
    }
}

bool FAlbionTexDecoder::Bc1HasPunchThrough(const uint8* Data, int32 ByteLen)
{
    if (!Data || ByteLen < 8) return false;
    for (int32 i = 0; i + 7 < ByteLen; i += 8)
    {
        const uint16 C0 = static_cast<uint16>(Data[i] | (Data[i + 1] << 8));
        const uint16 C1 = static_cast<uint16>(Data[i + 2] | (Data[i + 3] << 8));
        if (C0 <= C1)
        {
            const uint32 Idx = static_cast<uint32>(Data[i + 4]) |
                               (static_cast<uint32>(Data[i + 5]) << 8) |
                               (static_cast<uint32>(Data[i + 6]) << 16) |
                               (static_cast<uint32>(Data[i + 7]) << 24);
            // Any 2-bit pair equal to 3 means transparent black in BC1
            const uint32 PairBoth = (Idx & 0x55555555u) & ((Idx >> 1) & 0x55555555u);
            if (PairBoth != 0u)
            {
                return true;
            }
        }
    }
    return false;
}

void FAlbionTexDecoder::DecodeBc1ToBgra8(const uint8* Src, int32 Width, int32 Height, TArray<uint8>& OutBgra, bool& bOutHasTransparent)
{
    bOutHasTransparent = false;
    OutBgra.SetNumZeroed(Width * Height * 4);
    const int32 BW = FMath::Max(1, (Width + 3) / 4);
    const int32 BH = FMath::Max(1, (Height + 3) / 4);

    auto Unpack565 = [](uint16 C, uint8& R, uint8& G, uint8& B)
    {
        R = static_cast<uint8>(((C >> 11) & 0x1F) * 255 / 31);
        G = static_cast<uint8>(((C >> 5) & 0x3F) * 255 / 63);
        B = static_cast<uint8>((C & 0x1F) * 255 / 31);
    };

    for (int32 by = 0; by < BH; ++by)
    {
        for (int32 bx = 0; bx < BW; ++bx)
        {
            const uint8* Blk = Src + (by * BW + bx) * 8;
            const uint16 C0 = static_cast<uint16>(Blk[0] | (Blk[1] << 8));
            const uint16 C1 = static_cast<uint16>(Blk[2] | (Blk[3] << 8));
            uint8 Pal[4][4] = {}; // B, G, R, A
            Unpack565(C0, Pal[0][2], Pal[0][1], Pal[0][0]); Pal[0][3] = 255;
            Unpack565(C1, Pal[1][2], Pal[1][1], Pal[1][0]); Pal[1][3] = 255;
            if (C0 > C1)
            {
                for (int32 c = 0; c < 3; ++c)
                {
                    Pal[2][c] = static_cast<uint8>((2 * Pal[0][c] + Pal[1][c]) / 3);
                    Pal[3][c] = static_cast<uint8>((Pal[0][c] + 2 * Pal[1][c]) / 3);
                }
                Pal[2][3] = 255;
                Pal[3][3] = 255;
            }
            else
            {
                for (int32 c = 0; c < 3; ++c)
                {
                    Pal[2][c] = static_cast<uint8>((Pal[0][c] + Pal[1][c]) / 2);
                    Pal[3][c] = 0;
                }
                Pal[2][3] = 255;
                Pal[3][3] = 0;
            }

            const uint32 Idx = static_cast<uint32>(Blk[4]) |
                               (static_cast<uint32>(Blk[5]) << 8) |
                               (static_cast<uint32>(Blk[6]) << 16) |
                               (static_cast<uint32>(Blk[7]) << 24);
            for (int32 py = 0; py < 4; ++py)
            {
                const int32 Y = by * 4 + py;
                if (Y >= Height) continue;
                for (int32 px = 0; px < 4; ++px)
                {
                    const int32 X = bx * 4 + px;
                    if (X >= Width) continue;
                    const uint32 Code = (Idx >> ((py * 4 + px) * 2)) & 3u;
                    if (Pal[Code][3] == 0) bOutHasTransparent = true;
                    uint8* Dst = OutBgra.GetData() + (Y * Width + X) * 4;
                    Dst[0] = Pal[Code][0];
                    Dst[1] = Pal[Code][1];
                    Dst[2] = Pal[Code][2];
                    Dst[3] = Pal[Code][3];
                }
            }
        }
    }
}

bool FAlbionTexDecoder::Bc3HasTransparentAlpha(const uint8* Data, int32 ByteLen)
{
    if (!Data || ByteLen < 16) return false;
    int32 LowBlocks = 0;
    const int32 TotalBlocks = ByteLen / 16;
    for (int32 i = 0; i + 15 < ByteLen; i += 16)
    {
        // BC3 alpha endpoints a0, a1 at bytes 0 and 1
        const uint8 A0 = Data[i];
        const uint8 A1 = Data[i + 1];
        if (A0 < 128 || A1 < 128)
        {
            ++LowBlocks;
            if (LowBlocks >= 4) return true;
        }
    }
    return TotalBlocks > 0 && LowBlocks > 0;
}

bool FAlbionTexDecoder::Decode(const TArray<uint8>& RawBytes, FAlbionDecodedTexture& OutTex, FString& OutError)
{
    OutTex = FAlbionDecodedTexture{};
    OutError.Reset();
    if (RawBytes.Num() < 48)
    {
        OutError = TEXT(".tex too small");
        return false;
    }

    FTexHeaderParsed Header;
    if (TryParseTexHeader(RawBytes, Header))
    {
        if (Header.IsCube())
        {
            OutError = TEXT("Cube texture skipped");
            return false;
        }

        if (Header.IsRaw())
        {
            const int32 BlockBytes = Header.TilingBlockBytes();
            const EAlbionTexFormat Fmt = Header.SurfaceFormat();
            if (BlockBytes == 0 || Fmt == EAlbionTexFormat::Unsupported)
            {
                OutError = FString::Printf(TEXT("Unsupported raw format %d"), Header.PixelFormat);
                return false;
            }
            int32 At = Header.HeaderSize;
            if (At + 4 > RawBytes.Num()) { OutError = TEXT("Truncated raw .tex"); return false; }
            int32 Count = static_cast<int32>(ReadU32BE(RawBytes.GetData() + At));
            At += 4;
            if (Count <= 0 || At + Count > RawBytes.Num())
            {
                Count = RawBytes.Num() - At;
            }
            if (Count <= 0) { OutError = TEXT("Empty raw .tex"); return false; }

            TArray<uint8> Payload;
            Payload.SetNumUninitialized(Count);
            FMemory::Memcpy(Payload.GetData(), RawBytes.GetData() + At, Count);

            const bool bCompressed = BlockBytes >= 8;
            const int32 UnitsW = bCompressed ? FMath::Max(1, (Header.Width + 3) / 4) : Header.Width;
            const int32 UnitsH = bCompressed ? FMath::Max(1, (Header.Height + 3) / 4) : Header.Height;

            if (bCompressed)
            {
                SwapWords16(Payload.GetData(), Payload.Num());
            }
            else if (Fmt != EAlbionTexFormat::BGRA8)
            {
                SwapWords32(Payload.GetData(), Payload.Num());
            }

            TArray<uint8> Untiled;
            FAlbionAssetDecoders::UntileXbox360(Payload.GetData(), Payload.Num(), UnitsW, UnitsH, BlockBytes, Untiled);
            if (Fmt == EAlbionTexFormat::BGRA8)
            {
                // Bank stores A,R,G,B per texel -> Unreal PF_B8G8R8A8 wants B,G,R,A
                const bool bOpaque = (Header.PixelFormat == 4);
                for (int32 i = 0; i + 3 < Untiled.Num(); i += 4)
                {
                    const uint8 A = Untiled[i];
                    const uint8 R = Untiled[i + 1];
                    const uint8 G = Untiled[i + 2];
                    const uint8 B = Untiled[i + 3];
                    Untiled[i + 0] = B;
                    Untiled[i + 1] = G;
                    Untiled[i + 2] = R;
                    Untiled[i + 3] = bOpaque ? 255 : A;
                }
            }

            OutTex.Width = Header.Width;
            OutTex.Height = Header.Height;
            OutTex.Format = Fmt;
            FAlbionDecodedMip Mip;
            Mip.Width = Header.Width;
            Mip.Height = Header.Height;
            Mip.Bytes = MoveTemp(Untiled);
            OutTex.Mips.Add(MoveTemp(Mip));
            FinalizeAlphaAndPunchThrough(OutTex);
            return true;
        }

        const int32 RecOff0 = (Header.LevelOffsets[0] > 0) ? Header.LevelOffsets[0] : Header.HeaderSize;
        if (RecOff0 < 0 || RecOff0 >= RawBytes.Num())
        {
            OutError = TEXT("Header level 0 offset out of range");
            return false;
        }

        const EAlbionTexFormat Fmt = (Header.BlockStride() == 16)
            ? ((Header.CodecId == 3) ? EAlbionTexFormat::BC5 : EAlbionTexFormat::BC3)
            : Header.SurfaceFormat();

        TArray<uint8> Level0Bytes;
        FString PlaneErr;
        if (Fmt != EAlbionTexFormat::Unsupported &&
            TryDecodePlaneLevel(RawBytes, RecOff0, Header, Header.Width, Header.Height, Level0Bytes, PlaneErr))
        {
            OutTex.Width = Header.Width;
            OutTex.Height = Header.Height;
            OutTex.Format = Fmt;
            FAlbionDecodedMip M0;
            M0.Width = Header.Width;
            M0.Height = Header.Height;
            M0.Bytes = MoveTemp(Level0Bytes);
            OutTex.Mips.Add(MoveTemp(M0));

            // Decode additional mip levels while dimensions stay >= 4x4 (BC block size)
            const int32 AvailLevels = FMath::Clamp(Header.LevelCount, 1, 12);
            int32 MW = Header.Width;
            int32 MH = Header.Height;
            for (int32 Lvl = 1; Lvl < AvailLevels; ++Lvl)
            {
                MW = FMath::Max(1, MW / 2);
                MH = FMath::Max(1, MH / 2);
                if (MW < 4 || MH < 4) break;
                const int32 Off = Header.LevelOffsets[Lvl];
                if (Off <= 0 || Off >= RawBytes.Num()) break;
                TArray<uint8> MBytes;
                FString MErr;
                if (!TryDecodePlaneLevel(RawBytes, Off, Header, MW, MH, MBytes, MErr))
                {
                    break;
                }
                FAlbionDecodedMip M;
                M.Width = MW;
                M.Height = MH;
                M.Bytes = MoveTemp(MBytes);
                OutTex.Mips.Add(MoveTemp(M));
            }

            FinalizeAlphaAndPunchThrough(OutTex);
            return true;
        }

        // Fallback: bare chain starting at RecOff0
        if (TryDecodeBareChain(RawBytes.GetData() + RecOff0, RawBytes.Num() - RecOff0, OutTex, OutError))
        {
            FinalizeAlphaAndPunchThrough(OutTex);
            return true;
        }
        OutError = PlaneErr.IsEmpty() ? OutError : PlaneErr;
        return false;
    }

    if (TryDecodeBareChain(RawBytes.GetData(), RawBytes.Num(), OutTex, OutError))
    {
        FinalizeAlphaAndPunchThrough(OutTex);
        return true;
    }

    if (OutError.IsEmpty())
    {
        OutError = TEXT("Unrecognized .tex layout");
    }
    return false;
}
