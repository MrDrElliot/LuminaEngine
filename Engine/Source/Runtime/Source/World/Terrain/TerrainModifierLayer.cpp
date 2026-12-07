#include "RuntimePCH.h"
#include "TerrainModifierLayer.h"
#include "TerrainStore.h"
#include "Containers/Algorithm.h"
#include "Core/Templates/NumericLimits.h"
#include "Memory/Memcpy.h"
#include "Platform/Filesystem/FileHelper.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina
{
    namespace
    {
        constexpr int32  kBlock        = GTerrainModifierBlock;
        constexpr int32  kBlockSamples = kBlock * kBlock;
        // Strokes keep scratch only for an update this small, which holds a drag and bounds the memory at a few megabytes a stroke.
        constexpr int32  kKeptBlocks   = 256;
        constexpr uint32 kLayerMagic   = 0x4C50534Cu;
        constexpr uint32 kLayerVersion = 2u;
        // Version 1 kept four layers in a 32-bit word per sample.
        constexpr uint32 kLayerVersionNarrow = 1u;

        // Never zero, which a store reads as holding no modifiers.
        uint32 StampOf(const TVector<uint8>& Bytes)
        {
            return uint32(Containers::HashBytes(Bytes.GetData(), size_t(Bytes.Num()))) | 1u;
        }

        template<typename T>
        void AppendBytes(TVector<uint8>& Out, const T* Data, size_t Count)
        {
            const int32 At = Out.Num();
            Out.SetNum(At + int32(Count * sizeof(T)));
            Memory::Memcpy(Out.GetData() + At, Data, Count * sizeof(T));
        }

        template<typename T>
        bool ReadBytes(const TVector<uint8>& In, int64& Cursor, T* Data, size_t Count)
        {
            const int64 Bytes = int64(Count * sizeof(T));
            if (Cursor + Bytes > In.Num())
            {
                return false;
            }
            Memory::Memcpy(Data, In.GetData() + Cursor, size_t(Bytes));
            Cursor += Bytes;
            return true;
        }

        bool ReadWeights(const TVector<uint8>& In, int64& Cursor, TVector<uint64>& Out, bool bNarrow)
        {
            Out.SetNum(kBlockSamples);
            if (!bNarrow)
            {
                return ReadBytes(In, Cursor, Out.GetData(), size_t(kBlockSamples));
            }
            TVector<uint32> Narrow(kBlockSamples);
            const bool bOk = ReadBytes(In, Cursor, Narrow.GetData(), size_t(kBlockSamples));
            for (int32 i = 0; i < kBlockSamples; ++i)
            {
                Out[i] = Narrow[i];
            }
            return bOk;
        }
    }

    namespace
    {
        float Hash2D(int32 X, int32 Y)
        {
            uint32 H = uint32(X) * 0x8DA6B343u ^ uint32(Y) * 0xD8163841u;
            H ^= H >> 15;
            H *= 0x2C1B3C6Du;
            H ^= H >> 12;
            return float(H & 0xFFFFFFu) / float(0xFFFFFF);
        }
    }

    FVector3 TerrainModifier::Noise(const FVector2& Point)
    {
        const FVector2 Cell(std::floor(Point.x), std::floor(Point.y));
        const int32    X0 = int32(Cell.x);
        const int32    Y0 = int32(Cell.y);
        const FVector2 F  = Point - Cell;
        const FVector2 U  = F * F * (FVector2(3.0f) - 2.0f * F);
        const FVector2 Du = 6.0f * F * (FVector2(1.0f) - F);
        const float A = Hash2D(X0, Y0);
        const float B = Hash2D(X0 + 1, Y0);
        const float C = Hash2D(X0, Y0 + 1);
        const float D = Hash2D(X0 + 1, Y0 + 1);
        const float K = A - B - C + D;
        return FVector3(A + (B - A) * U.x + (C - A) * U.y + K * U.x * U.y, Du.x * ((B - A) + K * U.y), Du.y * ((C - A) + K * U.x));
    }

    void TerrainModifier::PaintLayer(uint64& Packed, int32 Layer, float Alpha)
    {
        uint8* Bytes = reinterpret_cast<uint8*>(&Packed);
        for (int32 Other = 1; Other < (int32)GTerrainMaxLayers; ++Other)
        {
            const float Goal = Other == Layer ? 255.0f : 0.0f;
            Bytes[Other] = uint8(Math::Clamp(Math::Mix(float(Bytes[Other]), Goal, Alpha) + 0.5f, 0.0f, 255.0f));
        }
    }

    bool TerrainModifier::CanPaint(const FTerrainModifierGrid& Grid, int32 Layer, float Amount)
    {
        return Layer >= 0 && Layer < Grid.LayerCount && Layer < (int32)GTerrainMaxLayers && Amount > 0.0f;
    }

    bool TerrainModifier::NearestOnPath(const FTerrainModifierGrid& Grid, const FIntVector2& RectMin, const FIntVector2& RectSize, TSpan<const FSplineSample> Path, float Far,
                                        TVector<float>& OutDistanceSq, TVector<float>& OutKey)
    {
        const int32 Count = RectSize.x * RectSize.y;
        OutDistanceSq.SetNum(Count);
        OutKey.SetNum(Count);
        for (int32 i = 0; i < Count; ++i)
        {
            OutDistanceSq[i] = TNumericLimits<float>::Max();
            OutKey[i]        = 0.0f;
        }

        const FVector2 RectLow  = Grid.OriginXZ + FVector2(RectMin) * Grid.Spacing;
        const FVector2 RectHigh = RectLow + FVector2(RectSize - FIntVector2(1)) * Grid.Spacing;
        bool bAnyNear = false;
        // A chord at a time, so a sample only pays for the chords near it.
        for (int32 i = 0; i + 1 < (int32)Path.Num(); ++i)
        {
            const FVector2 A(Path[i].Position.x, Path[i].Position.z);
            const FVector2 B(Path[i + 1].Position.x, Path[i + 1].Position.z);
            const FVector2 Low  = Math::Min(A, B) - FVector2(Far);
            const FVector2 High = Math::Max(A, B) + FVector2(Far);
            if (High.x < RectLow.x || High.y < RectLow.y || Low.x > RectHigh.x || Low.y > RectHigh.y)
            {
                continue;
            }

            const int32 X0 = Math::Max(int32(std::ceil((Low.x - Grid.OriginXZ.x) / Grid.Spacing)), RectMin.x);
            const int32 Y0 = Math::Max(int32(std::ceil((Low.y - Grid.OriginXZ.y) / Grid.Spacing)), RectMin.y);
            const int32 X1 = Math::Min(int32(std::floor((High.x - Grid.OriginXZ.x) / Grid.Spacing)), RectMin.x + RectSize.x - 1);
            const int32 Y1 = Math::Min(int32(std::floor((High.y - Grid.OriginXZ.y) / Grid.Spacing)), RectMin.y + RectSize.y - 1);
            const FVector2 Chord   = B - A;
            const float    ChordSq = Math::Max(Math::Dot(Chord, Chord), 1e-8f);
            for (int32 Y = Y0; Y <= Y1; ++Y)
            {
                for (int32 X = X0; X <= X1; ++X)
                {
                    const FVector2 P      = Grid.OriginXZ + FVector2(float(X), float(Y)) * Grid.Spacing;
                    const float    T      = Math::Clamp(Math::Dot(P - A, Chord) / ChordSq, 0.0f, 1.0f);
                    const FVector2 Off    = P - (A + Chord * T);
                    const float    DistSq = Math::Dot(Off, Off);
                    const int32    Index  = (Y - RectMin.y) * RectSize.x + (X - RectMin.x);
                    if (DistSq < OutDistanceSq[Index] && DistSq <= Far * Far)
                    {
                        OutDistanceSq[Index] = DistSq;
                        OutKey[Index]        = float(i) + T;
                        bAnyNear = true;
                    }
                }
            }
        }
        return bAnyNear;
    }

    bool FTerrainModifierStroke::SetRect(const FTerrainModifierGrid& Grid, const FVector2& Low, const FVector2& High)
    {
        Max = FIntVector2(-1);
        if (Grid.Resolution < 2)
        {
            return false;
        }
        const int32 Last = Grid.Resolution - 1;
        const FIntVector2 First(int32(std::floor((Low.x - Grid.Spacing - Grid.OriginXZ.x) / Grid.Spacing)), int32(std::floor((Low.y - Grid.Spacing - Grid.OriginXZ.y) / Grid.Spacing)));
        const FIntVector2 Final(int32(std::ceil((High.x + Grid.Spacing - Grid.OriginXZ.x) / Grid.Spacing)), int32(std::ceil((High.y + Grid.Spacing - Grid.OriginXZ.y) / Grid.Spacing)));
        if (Final.x < 0 || Final.y < 0 || First.x > Last || First.y > Last)
        {
            return false;
        }
        Min = Math::Max(First, FIntVector2(0));
        Max = Math::Min(Final, FIntVector2(Last));
        return true;
    }

    struct FTerrainModifierLayer::FWork
    {
        uint64          Key  = 0;
        FIntVector2     Min  = FIntVector2(0);
        FIntVector2     Size = FIntVector2(0);
        FBlock          Block;
        bool            bMoved = false;
        bool            bForce = false;
        // Set when the block's heights or weights differ from what the store holds.
        bool            bWriteHeights = false;
        bool            bWriteWeights = false;
        bool            bPainted      = false;
        TVector<float>  Heights;
        TVector<uint64> Weights;
        TVector<uint64> BaseWeights;
        TVector<uint64> StoredWeights;
        // False for an update too large to keep any stroke's scratch from.
        bool            bKeep = false;
        TVector<TPair<uint64, TVector<uint8>>> Kept;
    };

    bool FTerrainModifierLayer::Update(FTerrainStore& Store, const FTerrainModifierGrid& Grid, TSpan<FTerrainModifierStroke*> Strokes,
                                     FIntVector2& OutMin, FIntVector2& OutMax, bool& bOutWeights)
    {
        LUMINA_PROFILE_SCOPE();
        OutMin = FIntVector2(INT32_MAX);
        OutMax = FIntVector2(INT32_MIN);
        bOutWeights = false;
        // A hand edit in progress keeps what it replaces for undo, which the modifiers' own writes have no place in.
        if (bSealed || Store.IsEditing())
        {
            return false;
        }

        TVector<uint64> Dirty;
        const auto MarkRect = [&](const FIntVector2& Min, const FIntVector2& Max)
        {
            for (int32 Y = Min.y / kBlock; Y <= Max.y / kBlock; ++Y)
            {
                for (int32 X = Min.x / kBlock; X <= Max.x / kBlock; ++X)
                {
                    Dirty.Add(BlockKey(X, Y));
                }
            }
            OutMin = Math::Min(OutMin, Min);
            OutMax = Math::Max(OutMax, Max);
        };

        for (const FApplied& Was : Applied)
        {
            const bool bStill = Algo::AnyOf(Strokes.GetData(), Strokes.GetData() + Strokes.Num(), [&](const FTerrainModifierStroke* Stroke) { return Stroke->Hash == Was.Hash; });
            if (!bStill)
            {
                MarkRect(Was.Min, Was.Max);
            }
        }
        for (const FTerrainModifierStroke* Stroke : Strokes)
        {
            const bool bWas = Algo::AnyOf(Applied.GetData(), Applied.GetData() + Applied.Num(), [&](const FApplied& Was) { return Was.Hash == Stroke->Hash; });
            if (!bWas)
            {
                MarkRect(Stroke->Min, Stroke->Max);
            }
        }
        if (Dirty.IsEmpty() && Stale.IsEmpty())
        {
            return false;
        }
        const TVector<uint64> Forced = Move(Stale);
        Stale = {};
        const int32 LastSample = Store.GetResolution() - 1;
        for (const uint64 Key : Forced)
        {
            const FIntVector2 Low(int32(uint32(Key)) * kBlock, int32(uint32(Key >> 32)) * kBlock);
            if (Low.x <= LastSample && Low.y <= LastSample)
            {
                Dirty.Add(Key);
                OutMin = Math::Min(OutMin, Low);
                OutMax = Math::Max(OutMax, Math::Min(Low + FIntVector2(kBlock - 1), FIntVector2(LastSample)));
            }
        }

        // A fixed order, so a block reworked later lands on the heights it had the first time.
        Algo::Sort(Strokes.GetData(), Strokes.GetData() + Strokes.Num(), [](const FTerrainModifierStroke* A, const FTerrainModifierStroke* B)
        {
            return A->Priority != B->Priority ? A->Priority < B->Priority : A->Pass != B->Pass ? A->Pass < B->Pass : A->Hash < B->Hash;
        });

        // Blocks are shaped on every core and written one at a time, since neighbors share the samples along a tile's edge.
        TVector<FWork> Works;
        const auto Shape = [&](TVector<uint64>& Keys)
        {
            LUMINA_PROFILE_SECTION("Terrain Modifier Heights");
            Algo::Sort(Keys.GetData(), Keys.GetData() + Keys.Num());
            Keys.SetNum(int32(Algo::Unique(Keys.GetData(), Keys.GetData() + Keys.Num()) - Keys.GetData()));
            const int32 First = Works.Num();
            for (const uint64 Key : Keys)
            {
                FWork& Work = Works.EmplaceGetRef();
                Work.Key    = Key;
                Work.bForce = Algo::Contains(Forced, Key);
                Work.bKeep  = Keys.Num() <= kKeptBlocks;
            }
            Jobs::ParallelFor((uint32)Keys.Num(), [&](uint32 Index)
            {
                FWork& Work = Works[First + (int32)Index];
                Rework(Store, Grid, Strokes, int32(uint32(Work.Key)), int32(uint32(Work.Key >> 32)), Work);
            }, 1);
        };
        Shape(Dirty);

        // Surface paint reads the ground a sample past its own block, so a block beside one whose ground moved is reworked with it.
        if (Algo::AnyOf(Strokes.GetData(), Strokes.GetData() + Strokes.Num(), [](const FTerrainModifierStroke* Stroke) { return Stroke->bSurface; }))
        {
            const int32 LastBlock = (Store.GetResolution() - 1) / kBlock;
            TVector<uint64> Beside;
            for (const FWork& Work : Works)
            {
                const int32 BlockX = int32(uint32(Work.Key));
                const int32 BlockY = int32(uint32(Work.Key >> 32));
                for (int32 Y = Math::Max(BlockY - 1, 0); Work.bWriteHeights && Y <= Math::Min(BlockY + 1, LastBlock); ++Y)
                {
                    for (int32 X = Math::Max(BlockX - 1, 0); X <= Math::Min(BlockX + 1, LastBlock); ++X)
                    {
                        if (!Algo::BinarySearch(Dirty.GetData(), Dirty.GetData() + Dirty.Num(), BlockKey(X, Y)))
                        {
                            Beside.Add(BlockKey(X, Y));
                        }
                    }
                }
            }
            Shape(Beside);
            OutMin = Math::Max(OutMin - FIntVector2(kBlock), FIntVector2(0));
            OutMax = OutMax + FIntVector2(kBlock);
        }
        // One pass over the coarser mips per update, where a block at a time rebuilt the same coarse tiles again and again.
        Store.HoldRefresh();
        {
            LUMINA_PROFILE_SECTION("Terrain Modifier Write Heights");
            for (const FWork& Work : Works)
            {
                if (Work.bWriteHeights)
                {
                    Store.WriteHeights(Work.Min, Work.Size, Work.Heights.GetData());
                }
            }
        }
        // Every block's heights are in the store by now, which is what the surface strokes read.
        {
            LUMINA_PROFILE_SECTION("Terrain Modifier Surface");
            Jobs::ParallelFor((uint32)Works.Num(), [&](uint32 Index)
            {
                Finish(Store, Grid, Strokes, Works[(int32)Index]);
            }, 1);
        }
        Kept.Reset();
        for (FWork& Work : Works)
        {
            for (TPair<uint64, TVector<uint8>>& Entry : Work.Kept)
            {
                if (!Entry.Value.IsEmpty())
                {
                    Kept[Entry.Key] = Move(Entry.Value);
                }
            }
            if (Work.bWriteWeights)
            {
                Store.WriteWeights(Work.Min, Work.Size, Work.Weights.GetData());
                bOutWeights = true;
            }
            if (Work.Size.x <= 0 || Work.Size.y <= 0)
            {
                continue;
            }
            if (Work.bMoved || Work.bPainted)
            {
                Blocks[Work.Key] = Move(Work.Block);
            }
            else
            {
                Blocks.Remove(Work.Key);
            }
        }
        Store.ReleaseRefresh();

        Applied.Reset();
        for (const FTerrainModifierStroke* Stroke : Strokes)
        {
            Applied.Add({ Stroke->Hash, Stroke->Min, Stroke->Max });
        }
        bDirty = true;
        return true;
    }

    void FTerrainModifierLayer::Rework(const FTerrainStore& Store, const FTerrainModifierGrid& Grid, TSpan<FTerrainModifierStroke*> Strokes, int32 BlockX, int32 BlockY, FWork& Work) const
    {
        Work.Min  = FIntVector2(BlockX * kBlock, BlockY * kBlock);
        Work.Size = Math::Max(Math::Min(FIntVector2(kBlock), FIntVector2(Store.GetResolution()) - Work.Min), FIntVector2(0));
        const FIntVector2 Min  = Work.Min;
        const FIntVector2 Size = Work.Size;
        const int32 Count = Size.x * Size.y;
        if (Count <= 0)
        {
            return;
        }
        const FBlock* Old  = Blocks.Find(Work.Key);
        const auto InBlock = [&](int32 Index) { return (Index / Size.x) * kBlock + Index % Size.x; };

        bool bPaints = false;
        const FIntVector2 Max = Min + Size - FIntVector2(1);
        const auto Touches = [&](const FTerrainModifierStroke* Stroke) { return Stroke->Min.x <= Max.x && Stroke->Min.y <= Max.y && Stroke->Max.x >= Min.x && Stroke->Max.y >= Min.y; };
        for (const FTerrainModifierStroke* Stroke : Strokes)
        {
            bPaints = bPaints || (Touches(Stroke) && Stroke->bPaints);
        }
        const bool bHadPaint = Old != nullptr && !Old->BaseWeights.IsEmpty();

        TVector<float>& Heights = Work.Heights;
        Heights.SetNum(Count);
        Store.ReadHeights(0, Min, Size, Heights.GetData());
        const TVector<float> Stored = Heights;
        if (Old != nullptr)
        {
            for (int32 i = 0; i < Count; ++i)
            {
                Heights[i] -= Old->Delta[InBlock(i)];
            }
        }

        // A sample painted by hand since the modifiers last ran keeps that paint.
        if (bPaints || bHadPaint)
        {
            Work.Weights.SetNum(Count);
            Store.ReadWeights(0, Min, Size, Work.Weights.GetData());
            Work.StoredWeights = Work.Weights;
            for (int32 i = 0; bHadPaint && i < Count; ++i)
            {
                if (Work.Weights[i] == Old->PaintedWeights[InBlock(i)])
                {
                    Work.Weights[i] = Old->BaseWeights[InBlock(i)];
                }
            }
        }
        Work.BaseWeights = Work.Weights;

        const TVector<float> BaseHeights = Heights;
        for (const FTerrainModifierStroke* Stroke : Strokes)
        {
            if (Touches(Stroke) && !Stroke->bSurface)
            {
                TVector<uint8>* Scratch = nullptr;
                if (Work.bKeep)
                {
                    TPair<uint64, TVector<uint8>>& Entry = Work.Kept.EmplaceGetRef();
                    Entry.Key = Containers::CombineHash(Stroke->Hash, Work.Key);
                    if (const TVector<uint8>* Had = Kept.Find(Entry.Key))
                    {
                        Entry.Value = *Had;
                    }
                    Scratch = &Entry.Value;
                }
                Stroke->Apply(Grid, Min, Size, Heights.GetData(), bPaints ? Work.Weights.GetData() : nullptr, Scratch);
            }
        }

        Work.Block.Delta.SetNum(kBlockSamples);
        Memory::Memzero(Work.Block.Delta.GetData(), size_t(kBlockSamples) * sizeof(float));
        for (int32 i = 0; i < Count; ++i)
        {
            // The store holds no height past its range, and a delta that did would read back as raised base ground on the next rework.
            Heights[i] = Math::Saturate(Heights[i]);
            Work.Block.Delta[InBlock(i)] = Heights[i] - BaseHeights[i];
            Work.bMoved = Work.bMoved || Heights[i] != BaseHeights[i];
        }
        Work.bWriteHeights = Work.bForce || Heights != Stored;
    }

    void FTerrainModifierLayer::Finish(const FTerrainStore& Store, const FTerrainModifierGrid& Grid, TSpan<FTerrainModifierStroke*> Strokes, FWork& Work) const
    {
        const FIntVector2 Min  = Work.Min;
        const FIntVector2 Size = Work.Size;
        const int32 Count = Size.x * Size.y;
        if (Count <= 0)
        {
            return;
        }
        const FIntVector2 Max = Min + Size - FIntVector2(1);
        const auto InBlock = [&](int32 Index) { return (Index / Size.x) * kBlock + Index % Size.x; };

        TVector<float> Bordered;
        for (const FTerrainModifierStroke* Stroke : Strokes)
        {
            const bool bTouches = Stroke->Min.x <= Max.x && Stroke->Min.y <= Max.y && Stroke->Max.x >= Min.x && Stroke->Max.y >= Min.y;
            if (!Stroke->bSurface || !bTouches || Work.Weights.IsEmpty())
            {
                continue;
            }
            if (Bordered.IsEmpty())
            {
                Bordered.SetNum((Size.x + 2) * (Size.y + 2));
                Store.ReadHeights(0, Min - FIntVector2(1), Size + FIntVector2(2), Bordered.GetData());
            }
            Stroke->ApplySurface(Grid, Min, Size, Bordered.GetData(), Work.Weights.GetData());
        }

        bool bPainted = false;
        for (int32 i = 0; i < Work.Weights.Num(); ++i)
        {
            bPainted = bPainted || Work.Weights[i] != Work.BaseWeights[i];
        }
        if (bPainted)
        {
            Work.Block.BaseWeights.SetNum(kBlockSamples);
            Work.Block.PaintedWeights.SetNum(kBlockSamples);
            Memory::Memzero(Work.Block.BaseWeights.GetData(), size_t(kBlockSamples) * sizeof(uint64));
            Memory::Memzero(Work.Block.PaintedWeights.GetData(), size_t(kBlockSamples) * sizeof(uint64));
            for (int32 i = 0; i < Count; ++i)
            {
                Work.Block.BaseWeights[InBlock(i)]    = Work.BaseWeights[i];
                Work.Block.PaintedWeights[InBlock(i)] = Work.Weights[i];
            }
        }
        Work.bPainted      = bPainted;
        Work.bWriteWeights = !Work.Weights.IsEmpty() && (Work.bForce || Work.Weights != Work.StoredWeights);
    }

    void FTerrainModifierLayer::RemoveAll(FTerrainStore& Store)
    {
        if (IsEmpty())
        {
            return;
        }
        FTerrainModifierGrid Grid;
        Grid.Resolution = Store.GetResolution();
        FIntVector2 Min;
        FIntVector2 Max;
        bool bWeights = false;
        Update(Store, Grid, TSpan<FTerrainModifierStroke*>(), Min, Max, bWeights);
    }

    void FTerrainModifierLayer::Capture(int32 BlockX, int32 BlockY, FCapture& Out) const
    {
        const uint64 Key = BlockKey(BlockX, BlockY);
        const FBlock* Block = Blocks.Find(Key);
        Out.Keys.Add(Key);
        Out.Blocks.Add(Block != nullptr ? *Block : FBlock());
    }

    void FTerrainModifierLayer::Restore(const FCapture& Capture)
    {
        for (int32 Index = 0; Index < Capture.Keys.Num(); ++Index)
        {
            if (Capture.Blocks[Index].Delta.IsEmpty())
            {
                Blocks.Remove(Capture.Keys[Index]);
            }
            else
            {
                Blocks[Capture.Keys[Index]] = Capture.Blocks[Index];
            }
        }
        bDirty = bDirty || !Capture.Keys.IsEmpty();
    }

    void FTerrainModifierLayer::ReadBase(const FTerrainStore& Store, const FIntVector2& Min, const FIntVector2& Size, float* Out) const
    {
        Store.ReadHeights(0, Min, Size, Out);
        const FIntVector2 Max = Min + Size - FIntVector2(1);
        for (int32 BlockY = Math::Max(Min.y, 0) / kBlock; BlockY <= Max.y / kBlock; ++BlockY)
        {
            for (int32 BlockX = Math::Max(Min.x, 0) / kBlock; BlockX <= Max.x / kBlock; ++BlockX)
            {
                const FBlock* Block = Blocks.Find(BlockKey(BlockX, BlockY));
                if (Block == nullptr)
                {
                    continue;
                }
                const FIntVector2 Low  = Math::Max(FIntVector2(BlockX, BlockY) * kBlock, Min);
                const FIntVector2 High = Math::Min(FIntVector2(BlockX + 1, BlockY + 1) * kBlock - FIntVector2(1), Max);
                for (int32 Y = Low.y; Y <= High.y; ++Y)
                {
                    for (int32 X = Low.x; X <= High.x; ++X)
                    {
                        Out[(Y - Min.y) * Size.x + (X - Min.x)] -= Block->Delta[(Y - BlockY * kBlock) * kBlock + (X - BlockX * kBlock)];
                    }
                }
            }
        }
    }

    void FTerrainModifierLayer::MarkStale(int32 BlockX, int32 BlockY)
    {
        ++BaseVersion;
        if (!IsEmpty())
        {
            Stale.Add(BlockKey(BlockX, BlockY));
        }
    }

    bool FTerrainModifierLayer::Save(FStringView DiskPath, uint32& Stamp)
    {
        if (bSealed)
        {
            return true;
        }
        if (IsEmpty())
        {
            bDirty = false;
            Stamp  = 0u;
            return !Filesystem::Exists(DiskPath) || Filesystem::RemoveFile(DiskPath);
        }

        TVector<uint8> Out;
        const uint32 Header[4] = { kLayerMagic, kLayerVersion, uint32(Applied.Num()), uint32(Blocks.Num()) };
        AppendBytes(Out, Header, 4);
        AppendBytes(Out, Applied.GetData(), size_t(Applied.Num()));
        for (const auto& [Key, Block] : Blocks)
        {
            const uint32 bPainted = Block.BaseWeights.IsEmpty() ? 0u : 1u;
            AppendBytes(Out, &Key, 1);
            AppendBytes(Out, &bPainted, 1);
            AppendBytes(Out, Block.Delta.GetData(), size_t(kBlockSamples));
            if (bPainted != 0u)
            {
                AppendBytes(Out, Block.BaseWeights.GetData(), size_t(kBlockSamples));
                AppendBytes(Out, Block.PaintedWeights.GetData(), size_t(kBlockSamples));
            }
        }
        if (!FileHelper::SaveArrayToFile(Out, DiskPath))
        {
            LOG_ERROR("Terrain modifier layer could not write {}, so reopening this terrain would apply its modifiers a second time.", DiskPath);
            return false;
        }
        bDirty = false;
        Stamp  = StampOf(Out);
        return true;
    }

    void FTerrainModifierLayer::Load(FStringView DiskPath, int32 Resolution, uint32 Stamp)
    {
        Blocks.Reset();
        Applied.Reset();
        Stale.Reset();
        bDirty  = false;
        bSealed = false;

        TVector<uint8> In;
        const bool bRead = Filesystem::Exists(DiskPath) && FileHelper::LoadFileToArray(In, DiskPath);
        // A store saved before stamps existed carries none, and its file is taken on trust.
        if (Stamp != 0u && (!bRead || StampOf(In) != Stamp))
        {
            bSealed = true;
            #if USING(WITH_EDITOR)
            LOG_WARN("Terrain modifier record {} is missing or belongs to another save, so this terrain keeps its modifiers as saved and ignores further changes to them.", DiskPath);
            #endif
            return;
        }
        if (!bRead)
        {
            return;
        }

        int64  Cursor = 0;
        uint32 Header[4] = {};
        bool bOk = ReadBytes(In, Cursor, Header, 4) && Header[0] == kLayerMagic && (Header[1] == kLayerVersion || Header[1] == kLayerVersionNarrow);
        const bool bNarrow = Header[1] == kLayerVersionNarrow;
        if (bOk)
        {
            Applied.SetNum(int32(Header[2]));
            bOk = ReadBytes(In, Cursor, Applied.GetData(), size_t(Header[2]));
        }
        for (uint32 i = 0; bOk && i < Header[3]; ++i)
        {
            uint64 Key      = 0;
            uint32 bPainted = 0;
            FBlock Block;
            Block.Delta.SetNum(kBlockSamples);
            bOk = ReadBytes(In, Cursor, &Key, 1) && ReadBytes(In, Cursor, &bPainted, 1) && ReadBytes(In, Cursor, Block.Delta.GetData(), size_t(kBlockSamples));
            if (bOk && bPainted != 0u)
            {
                bOk = ReadWeights(In, Cursor, Block.BaseWeights, bNarrow) && ReadWeights(In, Cursor, Block.PaintedWeights, bNarrow);
            }
            const int32 Last = (Resolution - 1) / kBlock;
            if (bOk && int32(uint32(Key)) <= Last && int32(uint32(Key >> 32)) <= Last)
            {
                Blocks[Key] = Move(Block);
            }
        }
        if (!bOk)
        {
            LOG_ERROR("Terrain modifier layer {} is damaged, so this terrain's modifiers may apply a second time.", DiskPath);
            Blocks.Reset();
            Applied.Reset();
        }
    }
}
