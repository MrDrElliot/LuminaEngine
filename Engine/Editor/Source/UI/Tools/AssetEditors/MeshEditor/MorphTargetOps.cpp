#include "EditorPCH.h"
#include "MorphTargetOps.h"

#include "Containers/Algorithm.h"
#include "Containers/HashTable.h"
#include "Core/Math/Hash/Hash.h"
#include "Renderer/MeshData.h"
#include "Renderer/MeshQuantization.h"
#include "Renderer/Vertex.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina
{
    namespace
    {
        // How much of the way a held brush gets in a second at full strength.
        constexpr float kSmoothPerSecond = 12.0f;
        constexpr float kErasePerSecond  = 6.0f;
        // In brush sizes.
        constexpr float kInflatePerSecond = 0.6f;
    }

    FMorphStroke::FMorphStroke(const FSkinnedSurface& InSurface, const FMorphFrame& Frame, TVector<FVector3>&& InRest, const FMorphBrushSettings& InSettings, const FVector3& Center)
        : Surface(InSurface)
        , Settings(InSettings)
        , Rest(Move(InRest))
    {
        Offsets.SetNum(Surface.Positions.Num(), FVector3(0.0f));
        for (const FMorphOffset& Offset : Frame.UnpackAll())
        {
            Offsets[Offset.Vertex] = Offset.Position;
        }
        Start = Offsets;
        GatherWeights(Center, Near);
        if (Settings.bSymmetric)
        {
            GatherWeights(FSkinnedSurface::Reflect(Center), Across);
        }
        else
        {
            Across.SetNum(Near.Num(), 0.0f);
        }
    }

    void FMorphStroke::GatherWeights(const FVector3& Center, TVector<float>& OutWeights) const
    {
        OutWeights.SetNum(static_cast<int32>(Surface.NumPoints()));
        Jobs::ParallelFor(Surface.NumPoints(), [&](uint32 Point)
        {
            const uint32   Vertex = Surface.PointVertices[Surface.PointStart[Point]];
            const FVector3 At     = Surface.Positions[Vertex] + Rest[Vertex] + Offsets[Vertex];
            OutWeights[Point] = FTerrainSculptSystem::FalloffWeight(Math::Length(At - Center) / Settings.Radius, 1.0f, Settings.Falloff, Settings.Curve);
        }, 4096);
    }

    void FMorphStroke::Drag(const FVector3& Move)
    {
        Jobs::ParallelFor(Surface.NumPoints(), [&](uint32 Point)
        {
            // Points on the middle hear both sides and must stay on it, so the two are blended rather than added.
            const float Sum = Near[Point] + Across[Point];
            if (Sum <= 0.0f)
            {
                return;
            }
            const FVector3 By = (Move * Near[Point] + FSkinnedSurface::Reflect(Move) * Across[Point]) * (Math::Max(Near[Point], Across[Point]) / Sum);
            for (uint32 i = Surface.PointStart[Point]; i < Surface.PointStart[Point + 1u]; ++i)
            {
                const uint32 Vertex = Surface.PointVertices[i];
                Offsets[Vertex] = Start[Vertex] + By;
            }
        }, 4096);
    }

    void FMorphStroke::Dab(const FVector3& Center, float Seconds, bool bInvert)
    {
        GatherWeights(Center, Near);
        if (Settings.bSymmetric)
        {
            GatherWeights(FSkinnedSurface::Reflect(Center), Across);
        }

        const TVector<FVector3> Before = Offsets;
        Jobs::ParallelFor(Surface.NumPoints(), [&](uint32 Point)
        {
            const float Weight = Math::Max(Near[Point], Across[Point]) * Settings.Strength;
            if (Weight <= 0.0f)
            {
                return;
            }

            FVector3 Target(0.0f);
            if (Settings.Brush == EMorphBrush::Smooth)
            {
                const uint32 First = Surface.NeighborStart[Point];
                const uint32 End   = Surface.NeighborStart[Point + 1u];
                for (uint32 i = First; i < End; ++i)
                {
                    Target += Before[Surface.PointVertices[Surface.PointStart[Surface.Neighbors[i]]]];
                }
                Target /= static_cast<float>(Math::Max(End - First, 1u));
            }

            for (uint32 i = Surface.PointStart[Point]; i < Surface.PointStart[Point + 1u]; ++i)
            {
                const uint32 Vertex = Surface.PointVertices[i];
                FVector3&    Offset = Offsets[Vertex];
                switch (Settings.Brush)
                {
                case EMorphBrush::Inflate:
                {
                    // The first vertex's normal for them all, since a hard edge would otherwise come apart.
                    const FVector3 Out = UnpackNormal(Surface.Normals[Surface.PointVertices[Surface.PointStart[Point]]]);
                    Offset += Out * (Weight * Seconds * kInflatePerSecond * Settings.Radius * (bInvert ? -1.0f : 1.0f));
                    break;
                }
                case EMorphBrush::Smooth:
                    Offset = Math::Mix(Offset, Target, Math::Min(Weight * Seconds * kSmoothPerSecond, 1.0f));
                    break;
                case EMorphBrush::Erase:
                    Offset *= 1.0f - Math::Min(Weight * Seconds * kErasePerSecond, 1.0f);
                    break;
                default:
                    break;
                }
            }
        }, 4096);
    }

    TVector<FMorphOffset> FMorphStroke::GetOffsets() const
    {
        TVector<FMorphOffset> Out;
        for (int32 v = 0; v < Offsets.Num(); ++v)
        {
            if (Offsets[v] != FVector3(0.0f))
            {
                Out.Add({ static_cast<uint32>(v), Offsets[v], FVector3(0.0f) });
            }
        }
        return Out;
    }

    namespace MorphOps
    {
        namespace
        {
            // Rebuilds every shape of a target from what Edit makes of its offsets.
            void EditFrames(FMorphTarget& Target, auto&& Edit)
            {
                for (FMorphFrame& Frame : Target.Frames)
                {
                    TVector<FMorphOffset> Offsets = Frame.UnpackAll();
                    Edit(Offsets);
                    Frame.Pack(Move(Offsets));
                }
            }

            struct FSideWord
            {
                const char* Left;
                const char* Right;
                // Whether it must stand at the end, since short ones are found inside other words.
                bool        bEndOnly;
            };

            constexpr FSideWord kSideWords[] = {
                { "Left", "Right", false }, { "left", "right", false }, { "LEFT", "RIGHT", false },
                { "_L", "_R", true }, { "_l", "_r", true }, { ".L", ".R", true }, { ".l", ".r", true }, { "-L", "-R", true },
            };
        }

        void SumOffsets(const FMorphTargetSet& Set, TSpan<const float> Weights, TVector<FVector3>& OutOffsets, int32 Skip)
        {
            Algo::Fill(OutOffsets, FVector3(0.0f));
            TInlineVector<float, 8> FrameWeights;
            for (int32 t = 0; t < Set.Targets.Num(); ++t)
            {
                const FMorphTarget& Target = Set.Targets[t];
                if (t == Skip || Weights[t] == 0.0f)
                {
                    continue;
                }
                FrameWeights.SetNum(Target.Frames.Num());
                Target.GetFrameWeights(Weights[t], FrameWeights.GetData());
                for (int32 f = 0; f < Target.Frames.Num(); ++f)
                {
                    const FMorphFrame& Frame = Target.Frames[f];
                    for (int32 i = 0; FrameWeights[f] != 0.0f && i < Frame.Vertices.Num(); ++i)
                    {
                        OutOffsets[Frame.Vertices[i]] += Frame.Unpack(i).Position * FrameWeights[f];
                    }
                }
            }
        }

        FMorphTarget Mirror(const FMorphTarget& Target, const FSkinnedSurface& Surface)
        {
            FMorphTarget Mirrored = Target;
            EditFrames(Mirrored, [&Surface](TVector<FMorphOffset>& Offsets)
            {
                TVector<FMorphOffset> Across;
                TVector<uint8> Done(static_cast<int32>(Surface.NumPoints()), 0);
                for (const FMorphOffset& Offset : Offsets)
                {
                    const uint32 Point = Surface.VertexPoint[Offset.Vertex];
                    const uint32 Other = Surface.MirrorPoint[Point];
                    if (Other == FSkinnedSurface::kNoPoint || Done[Point] != 0)
                    {
                        continue;
                    }
                    Done[Point] = 1;
                    for (uint32 i = Surface.PointStart[Other]; i < Surface.PointStart[Other + 1u]; ++i)
                    {
                        Across.Add({ Surface.PointVertices[i], FSkinnedSurface::Reflect(Offset.Position), FSkinnedSurface::Reflect(Offset.Normal) });
                    }
                }
                Offsets = Move(Across);
            });
            return Mirrored;
        }

        FMorphTarget KeepSide(const FMorphTarget& Target, const FSkinnedSurface& Surface, ESide Side, float Blend)
        {
            FMorphTarget Half = Target;
            EditFrames(Half, [&](TVector<FMorphOffset>& Offsets)
            {
                for (FMorphOffset& Offset : Offsets)
                {
                    const float X     = Surface.Positions[Offset.Vertex].x * (Side == ESide::Right ? 1.0f : -1.0f);
                    const float Along = Math::Saturate(0.5f + 0.5f * X / Math::Max(Blend, 1.0e-6f));
                    const float Keep  = Along * Along * (3.0f - 2.0f * Along);
                    Offset.Position *= Keep;
                    Offset.Normal   *= Keep;
                }
            });
            return Half;
        }

        void Scale(FMorphTarget& Target, float Factor)
        {
            EditFrames(Target, [Factor](TVector<FMorphOffset>& Offsets)
            {
                for (FMorphOffset& Offset : Offsets)
                {
                    Offset.Position *= Factor;
                    Offset.Normal   *= Factor;
                }
            });
        }

        FMorphFrame Combine(const FMorphTargetSet& Set, TSpan<const float> Weights)
        {
            TVector<FMorphOffset> Offsets;
            for (int32 t = 0; t < Set.Targets.Num(); ++t)
            {
                if (Weights[t] != 0.0f)
                {
                    Offsets.Append(Set.Targets[t].Sample(Weights[t]));
                }
            }
            FMorphFrame Frame;
            Frame.Pack(Move(Offsets));
            return Frame;
        }

        bool AddInBetween(FMorphTarget& Target, float Weight)
        {
            constexpr float kClosest = 0.01f;
            const bool bTaken = Algo::AnyOf(Target.Frames, [Weight](const FMorphFrame& Frame) { return Math::Abs(Frame.Weight - Weight) < kClosest; });
            if (bTaken || Weight < kClosest)
            {
                return false;
            }
            FMorphFrame Frame;
            Frame.Weight = Weight;
            Frame.Pack(Target.Sample(Weight));
            Target.Frames.Add(Move(Frame));
            Algo::StableSort(Target.Frames, [](const FMorphFrame& A, const FMorphFrame& B) { return A.Weight < B.Weight; });
            return true;
        }

        float LargestMove(const FMorphFrame& Frame)
        {
            float Largest = 0.0f;
            for (int32 i = 0; i < Frame.Vertices.Num(); ++i)
            {
                Largest = Math::Max(Largest, Math::Length(Frame.Unpack(i).Position));
            }
            return Largest;
        }

        FName OtherSide(FName Name)
        {
            const FString Text = Name.ToString();
            for (const FSideWord& Word : kSideWords)
            {
                for (const auto& [From, To] : { std::pair{ Word.Left, Word.Right }, std::pair{ Word.Right, Word.Left } })
                {
                    const FStringView Side(From);
                    const int32 At = Word.bEndOnly ? (Text.View().EndsWith(Side) ? Text.Len() - Side.Len() : Constants::kIndexNone) : Text.View().Find(Side);
                    if (At != Constants::kIndexNone)
                    {
                        return FName(FString(Text.View().Left(At)) + To + FString(Text.View().Mid(At + Side.Len())));
                    }
                }
            }
            return Name;
        }

        FStringView FirstWord(FStringView Name)
        {
            const auto IsUpper = [](char C) { return C >= 'A' && C <= 'Z'; };
            int32 End = 0;
            while (End < Name.Len() && Name[End] != '_' && Name[End] != ' ' && Name[End] != '-' && !(End > 0 && IsUpper(Name[End]) && !IsUpper(Name[End - 1])))
            {
                ++End;
            }
            return Name.Left(End);
        }
    }
}
