#include "RuntimePCH.h"
#include "Renderer/Cloth.h"

#include <cfloat>
#include <cmath>

#include "Containers/Algorithm.h"
#include "Containers/Grouping.h"
#include "Containers/HashTable.h"
#include "Containers/Queue.h"
#include "Core/Math/Intersect.h"
#include "Core/Math/PointGrid.h"
#include "Renderer/MeshData.h"
#include "Renderer/MeshQuantization.h"
#include "Renderer/SkinnedSurface.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina
{
    namespace
    {
        constexpr uint32 kNone = ~0u;

        // How far a point may have moved and still be the one that was painted, as a part of the mesh's size.
        constexpr float kTransferTolerance = 1.0e-2f;

        // A hub with more constraints than this goes without the rest, which it does not need to hold together.
        constexpr uint32 kMaxBatches = 64;

        uint64 EdgeKey(uint32 A, uint32 B)
        {
            return static_cast<uint64>(Math::Min(A, B)) << 32u | Math::Max(A, B);
        }

        // Which nodes each node is joined to.
        struct FClothGraph
        {
            void Build(uint32 NumNodes, TVector<FUIntVector2>&& Pairs)
            {
                Algo::Sort(Pairs, [](const FUIntVector2& A, const FUIntVector2& B) { return A.x != B.x ? A.x < B.x : A.y < B.y; });
                Pairs.SetNum(static_cast<int32>(Algo::Unique(Pairs) - Pairs.begin()));
                Algo::GroupPairs(NumNodes, Pairs, Start, Next);
            }

            NODISCARD TSpan<const uint32> From(uint32 Node) const
            {
                return TSpan<const uint32>(Next.GetData() + Start[Node], static_cast<int32>(Start[Node + 1u] - Start[Node]));
            }

            TVector<uint32> Start;
            TVector<uint32> Next;
        };

        void AddBothWays(TVector<FUIntVector2>& Pairs, uint32 A, uint32 B)
        {
            Pairs.Emplace(A, B);
            Pairs.Emplace(B, A);
        }

        // Finds how far every node is from the nearest of a set of starts, and which start that is, by walking the graph.
        struct FClothDistances
        {
            FClothDistances(const FClothGraph& InGraph, TSpan<const FVector3> InPositions)
                : Graph(InGraph)
                , Positions(InPositions)
                , Distance(static_cast<int32>(InPositions.Num()), FLT_MAX)
                , Nearest(static_cast<int32>(InPositions.Num()), kNone)
            {
            }

            void Start(uint32 Node, uint32 Name)
            {
                Distance[Node] = 0.0f;
                Nearest[Node]  = Name;
                Open.Enqueue(Node);
            }

            void Spread(float Limit)
            {
                for (; !Open.IsEmpty(); Open.Pop())
                {
                    const uint32 Node = Open.Peek();
                    for (const uint32 Other : Graph.From(Node))
                    {
                        const float Way = Distance[Node] + Math::Length(Positions[Other] - Positions[Node]);
                        if (Way < Limit && Way < Distance[Other])
                        {
                            Distance[Other] = Way;
                            Nearest[Other]  = Nearest[Node];
                            Open.Enqueue(Other);
                        }
                    }
                }
            }

            const FClothGraph&    Graph;
            TSpan<const FVector3> Positions;
            TVector<float>        Distance;
            TVector<uint32>       Nearest;
            TQueue<uint32>        Open;
        };

        // One painted piece on its way to becoming particles.
        class FClothPatch
        {
        public:

            FClothPatch(const FSkinnedSurface& InSurface, const FClothMap& Map, uint32 Piece)
                : Surface(InSurface)
            {
                Gather(Map, Piece);
                if (!Triangles.IsEmpty())
                {
                    Sample(Math::Clamp<uint32>(Map.Budgets[Piece], 3u, kMaxClothParticles));
                    Tether();
                }
            }

            NODISCARD bool IsEmpty() const { return Particles.IsEmpty(); }
            NODISCARD bool Holds(uint32 SurfacePoint) const { return PointOf[SurfacePoint] != kNone; }

            void Emit(uint32 Slot, FClothGpuData& Out)
            {
                FClothPiece& Piece = Out.Pieces.EmplaceGetRef();
                Piece               = {};
                Piece.Slot          = Slot;
                Piece.FirstParticle = FirstParticle = static_cast<uint32>(Out.Particles.Num());
                Piece.NumParticles  = static_cast<uint32>(Particles.Num());
                Piece.NumPinned     = NumPinned;
                Piece.Spacing       = std::sqrt(Area / (0.866f * static_cast<float>(Particles.Num())));
                Piece.FirstBatch    = static_cast<uint32>(Out.Batches.Num());

                TVector<FClothConstraint> Stretch;
                TVector<FClothConstraint> Bend;
                Constrain(Stretch, Bend);
                EmitBatches(Stretch, Out);
                Piece.NumStretchBatches = static_cast<uint32>(Out.Batches.Num()) - Piece.FirstBatch;
                EmitBatches(Bend, Out);
                Piece.NumBatches = static_cast<uint32>(Out.Batches.Num()) - Piece.FirstBatch;

                const uint32 FirstFan = static_cast<uint32>(Out.Fans.Num());
                Out.Fans.Append(Fans);
                for (FClothParticle Particle : Particles)
                {
                    Particle.FirstFan += FirstFan;
                    Out.Particles.Add(Particle);
                }
            }

            // Hangs a vertex on the triangle nearest to it, among those its own patch of cloth touches.
            NODISCARD FClothBinding Bind(uint32 SurfacePoint, const FVector3& At, float& InOutReach) const
            {
                FClothBinding Found;
                float  Nearest = FLT_MAX;
                uint32 Corners[3] = {};
                const auto Try = [&](uint32 Seed)
                {
                    const uint32 A = ParticleOf[Seed];
                    if (A == kNone)
                    {
                        return;
                    }
                    for (uint32 f = Particles[A].FirstFan; f < Particles[A].FirstFan + Particles[A].NumFans; ++f)
                    {
                        const FClothFan Fan = Fans[f];
                        float U = 0.0f;
                        float V = 0.0f;
                        const FVector3 On   = Math::ClosestPointOnTriangle(At, Particles[A].Position, Particles[Fan.B].Position, Particles[Fan.C].Position, U, V);
                        const float    Away = Math::Length(At - On);
                        if (Away < Nearest)
                        {
                            Nearest    = Away;
                            Corners[0] = A;
                            Corners[1] = Fan.B;
                            Corners[2] = Fan.C;
                            Found.Weights[0] = static_cast<uint16>(std::lround(U * 65535.0f));
                            Found.Weights[1] = static_cast<uint16>(std::lround(V * 65535.0f));
                        }
                    }
                };

                const uint32 Seed = SeedOf[PointOf[SurfacePoint]];
                Try(Seed);
                for (const uint32 Other : SeedGraph.From(Seed))
                {
                    Try(Other);
                }
                for (uint32 c = 0; c < 3u && Nearest < FLT_MAX; ++c)
                {
                    Found.Particles[c] = static_cast<uint16>(FirstParticle + Corners[c]);
                    InOutReach = Math::Max(InOutReach, Math::Length(At - Particles[Corners[c]].Position));
                }
                return Found;
            }

        private:

            // Every triangle with a loose corner is cloth, and the corners that are not loose hold it up.
            void Gather(const FClothMap& Map, uint32 Piece)
            {
                TVector<uint8> Painted(static_cast<int32>(Surface.NumPoints()), 0);
                for (uint32 v = 0; v < Surface.NumVertices(); ++v)
                {
                    uint8& Point = Painted[Surface.VertexPoint[v]];
                    Point = Map.Pieces[v] == Piece ? Math::Max(Point, Map.Looseness[v]) : Point;
                }

                PointOf.Init(kNone, static_cast<int32>(Surface.NumPoints()));
                for (int32 i = 0; i < Surface.Indices.Num(); i += 3)
                {
                    uint32 Corners[3];
                    uint8  Loosest = 0;
                    for (int32 c = 0; c < 3; ++c)
                    {
                        Corners[c] = Surface.VertexPoint[Surface.Indices[i + c]];
                        Loosest    = Math::Max(Loosest, Painted[Corners[c]]);
                    }
                    if (Loosest == 0 || Corners[0] == Corners[1] || Corners[1] == Corners[2] || Corners[2] == Corners[0])
                    {
                        continue;
                    }
                    for (const uint32 Corner : Corners)
                    {
                        if (PointOf[Corner] == kNone)
                        {
                            PointOf[Corner] = static_cast<uint32>(Points.Num());
                            Points.Add(Corner);
                            Positions.Add(Surface.PointPositions[Corner]);
                            Looseness.Add(Painted[Corner]);
                        }
                        Triangles.Add(PointOf[Corner]);
                    }
                }
            }

            // Picks points an even distance apart to stand for the cloth around them, spread wider until the budget holds them.
            void Sample(uint32 Budget)
            {
                TVector<FUIntVector2>    Pairs;
                THashMap<uint64, uint32> Uses;
                for (int32 t = 0; t < Triangles.Num(); t += 3)
                {
                    const uint32* T = &Triangles[t];
                    Area += 0.5f * Math::Length(Math::Cross(Positions[T[1]] - Positions[T[0]], Positions[T[2]] - Positions[T[0]]));
                    for (int32 c = 0; c < 3; ++c)
                    {
                        AddBothWays(Pairs, T[c], T[(c + 1) % 3]);
                        ++Uses.FindOrAdd(EdgeKey(T[c], T[(c + 1) % 3]));
                    }
                }
                FClothGraph Graph;
                Graph.Build(static_cast<uint32>(Points.Num()), Move(Pairs));

                // Pins first and then the hem, so what the cloth hangs from and its outline survive the thinning.
                TVector<uint8> Rank(Points.Num(), 2);
                for (const auto& [Edge, Count] : Uses)
                {
                    if (Count == 1u)
                    {
                        Rank[static_cast<uint32>(Edge >> 32u)] = 1;
                        Rank[static_cast<uint32>(Edge)]        = 1;
                    }
                }
                for (int32 p = 0; p < Points.Num(); ++p)
                {
                    Rank[p] = Looseness[p] == 0 ? 0 : Rank[p];
                }

                // An even sheet of triangles this far apart would fill the budget.
                float Spacing = static_cast<uint32>(Points.Num()) <= Budget ? 0.0f : std::sqrt(Area / (0.866f * static_cast<float>(Budget)));
                TVector<uint32> Seeds;
                while (true)
                {
                    Seeds.Reset();
                    FClothDistances Covered(Graph, Positions);
                    for (uint8 Pass = 0; Pass < 3; ++Pass)
                    {
                        for (int32 p = 0; p < Points.Num(); ++p)
                        {
                            if (Rank[p] == Pass && Covered.Nearest[p] == kNone)
                            {
                                Covered.Start(static_cast<uint32>(p), static_cast<uint32>(Seeds.Num()));
                                Covered.Spread(Spacing);
                                Seeds.Add(static_cast<uint32>(p));
                            }
                        }
                    }
                    if (static_cast<uint32>(Seeds.Num()) <= Budget)
                    {
                        SeedOf = Move(Covered.Nearest);
                        break;
                    }
                    Spacing = Math::Max(Spacing * 1.15f, 1.0e-5f);
                }

                // Where three patches meet is a triangle between the points that stand for them.
                TVector<FUIntVector2> Joined;
                THashSet<uint64>      Seen;
                TVector<uint32>       Coarse;
                for (int32 t = 0; t < Triangles.Num(); t += 3)
                {
                    uint32 S[3] = { SeedOf[Triangles[t]], SeedOf[Triangles[t + 1]], SeedOf[Triangles[t + 2]] };
                    for (int32 c = 0; c < 3; ++c)
                    {
                        if (S[c] != S[(c + 1) % 3])
                        {
                            AddBothWays(Joined, S[c], S[(c + 1) % 3]);
                        }
                    }
                    if (S[0] == S[1] || S[1] == S[2] || S[2] == S[0])
                    {
                        continue;
                    }
                    const uint32 Low  = Math::Min(S[0], Math::Min(S[1], S[2]));
                    const uint32 High = Math::Max(S[0], Math::Max(S[1], S[2]));
                    const uint32 Mid  = S[0] + S[1] + S[2] - Low - High;
                    if (Seen.TryAdd(static_cast<uint64>(Low) << 40u | static_cast<uint64>(Mid) << 20u | High))
                    {
                        Coarse.Append(S, 3);
                    }
                }
                SeedGraph.Build(static_cast<uint32>(Seeds.Num()), Move(Joined));
                Triangles = Move(Coarse);
                SeedPoints = Move(Seeds);
            }

            // Keeps what hangs from a pin, pins numbered first, and measures how far each particle can ever get from one.
            void Tether()
            {
                const uint32 NumSeeds = static_cast<uint32>(SeedPoints.Num());
                TVector<FVector3>     At;
                TVector<FUIntVector2> Pairs;
                for (const uint32 Point : SeedPoints)
                {
                    At.Add(Positions[Point]);
                }
                for (int32 i = 0; i < Triangles.Num(); ++i)
                {
                    AddBothWays(Pairs, Triangles[i], Triangles[i - i % 3 + (i + 1) % 3]);
                }
                FClothGraph Graph;
                Graph.Build(NumSeeds, Move(Pairs));

                FClothDistances Pins(Graph, At);
                for (uint32 Seed = 0; Seed < NumSeeds; ++Seed)
                {
                    if (IsPinned(Seed) && !Graph.From(Seed).IsEmpty())
                    {
                        Pins.Start(Seed, Seed);
                    }
                }
                Pins.Spread(FLT_MAX);

                ParticleOf.Init(kNone, static_cast<int32>(NumSeeds));
                bool bAnyFree = false;
                for (int32 Pass = 0; Pass < 2; ++Pass)
                {
                    for (uint32 Seed = 0; Seed < NumSeeds; ++Seed)
                    {
                        if (Pins.Nearest[Seed] != kNone && IsPinned(Seed) == (Pass == 0))
                        {
                            ParticleOf[Seed] = NumPinned + NumFree;
                            ++(Pass == 0 ? NumPinned : NumFree);
                            bAnyFree |= Pass == 1;
                        }
                    }
                }
                if (!bAnyFree)
                {
                    ParticleOf.Init(kNone, static_cast<int32>(NumSeeds));
                    return;
                }

                Particles.SetNum(static_cast<int32>(NumPinned + NumFree));
                for (uint32 Seed = 0; Seed < NumSeeds; ++Seed)
                {
                    if (ParticleOf[Seed] == kNone)
                    {
                        continue;
                    }
                    const uint32 Vertex = Surface.PointVertices[Surface.PointStart[Points[SeedPoints[Seed]]]];
                    const FU16Vector4& Joints = Surface.Joints[Vertex];
                    FClothParticle& Particle = Particles[ParticleOf[Seed]];
                    Particle              = {};
                    Particle.Position     = At[Seed];
                    Particle.Looseness    = Looseness[SeedPoints[Seed]] / 255.0f;
                    Particle.Joints[0]    = Joints[0] | static_cast<uint32>(Joints[1]) << 16u;
                    Particle.Joints[1]    = Joints[2] | static_cast<uint32>(Joints[3]) << 16u;
                    memcpy(&Particle.Weights, &Surface.Weights[Vertex], sizeof(uint32));
                    Particle.Tether       = ParticleOf[Pins.Nearest[Seed]];
                    Particle.TetherLength = Pins.Distance[Seed];
                }

                TVector<uint32> Kept;
                for (int32 t = 0; t < Triangles.Num(); t += 3)
                {
                    // Joined all the way round, so one corner hanging from a pin means all three do.
                    if (ParticleOf[Triangles[t]] != kNone)
                    {
                        Kept.Append({ ParticleOf[Triangles[t]], ParticleOf[Triangles[t + 1]], ParticleOf[Triangles[t + 2]] });
                    }
                }
                Triangles = Move(Kept);
                Fan();
            }

            void Fan()
            {
                TVector<uint32> Start;
                TVector<uint32> Corners;
                Algo::GroupByKey(static_cast<uint32>(Particles.Num()), static_cast<uint32>(Triangles.Num()), [&](uint32 Corner) { return Triangles[Corner]; }, Start, Corners);
                for (const uint32 Corner : Corners)
                {
                    const uint32 First = Corner - Corner % 3u;
                    Fans.Add({ static_cast<uint16>(Triangles[First + (Corner + 1u) % 3u]), static_cast<uint16>(Triangles[First + (Corner + 2u) % 3u]) });
                }
                for (int32 p = 0; p < Particles.Num(); ++p)
                {
                    FClothParticle& Particle = Particles[p];
                    Particle.FirstFan = Start[p];
                    Particle.NumFans  = Start[p + 1] - Start[p];

                    // The farthest neighbor gives the steadiest direction.
                    float Farthest = -1.0f;
                    for (uint32 f = Start[p]; f < Start[p + 1]; ++f)
                    {
                        const float Away = Math::Length(Particles[Fans[f].B].Position - Particle.Position);
                        if (Away > Farthest)
                        {
                            Farthest         = Away;
                            Particle.Heading = Fans[f].B;
                        }
                    }
                }
            }

            // An edge keeps its length, and the corners facing each other across it keep their distance so the cloth resists folding there.
            void Constrain(TVector<FClothConstraint>& Stretch, TVector<FClothConstraint>& Bend) const
            {
                const auto Add = [this](TVector<FClothConstraint>& To, uint32 A, uint32 B)
                {
                    if (A != B && (A >= NumPinned || B >= NumPinned))
                    {
                        To.Add({ static_cast<uint16>(A), static_cast<uint16>(B), Math::Length(Particles[A].Position - Particles[B].Position) });
                    }
                };

                THashMap<uint64, uint32> Facing;
                for (int32 i = 0; i < Triangles.Num(); ++i)
                {
                    const int32  First    = i - i % 3;
                    const uint32 A        = Triangles[i];
                    const uint32 B        = Triangles[First + (i + 1) % 3];
                    const uint32 Opposite = Triangles[First + (i + 2) % 3];
                    if (const uint32* Across = Facing.Find(EdgeKey(A, B)))
                    {
                        Add(Bend, *Across, Opposite);
                        continue;
                    }
                    Facing.TryAdd(EdgeKey(A, B), Opposite);
                    Add(Stretch, A, B);
                }
            }

            // Pins never move, so any number of a batch's constraints may share one.
            void EmitBatches(const TVector<FClothConstraint>& Constraints, FClothGpuData& Out) const
            {
                TVector<uint64> Taken(Particles.Num(), 0ull);
                TVector<uint32> BatchOf;
                uint32 NumBatches = 0;
                for (const FClothConstraint& Constraint : Constraints)
                {
                    const uint64 Used  = (Constraint.A >= NumPinned ? Taken[Constraint.A] : 0ull) | (Constraint.B >= NumPinned ? Taken[Constraint.B] : 0ull);
                    const uint32 Batch = ~Used != 0ull ? static_cast<uint32>(Math::CountTrailingZeros64(~Used)) : kMaxBatches;
                    BatchOf.Add(Batch);
                    if (Batch < kMaxBatches)
                    {
                        Taken[Constraint.A] |= 1ull << Batch;
                        Taken[Constraint.B] |= 1ull << Batch;
                        NumBatches = Math::Max(NumBatches, Batch + 1u);
                    }
                }

                TVector<uint32> Start;
                TVector<uint32> Members;
                Algo::GroupByKey(kMaxBatches + 1u, static_cast<uint32>(Constraints.Num()), [&](uint32 c) { return BatchOf[c]; }, Start, Members);
                for (uint32 Batch = 0; Batch < NumBatches; ++Batch)
                {
                    Out.Batches.Add({ static_cast<uint32>(Out.Constraints.Num()), Start[Batch + 1u] - Start[Batch] });
                    for (uint32 m = Start[Batch]; m < Start[Batch + 1u]; ++m)
                    {
                        Out.Constraints.Add(Constraints[Members[m]]);
                    }
                }
            }

            NODISCARD bool IsPinned(uint32 Seed) const { return Looseness[SeedPoints[Seed]] == 0; }

            const FSkinnedSurface&  Surface;

            // The painted part of the surface, numbered on its own.
            TVector<uint32>         PointOf;
            TVector<uint32>         Points;
            TVector<FVector3>       Positions;
            TVector<uint8>          Looseness;

            // The points that were picked, and which of them stands for each point.
            TVector<uint32>         SeedPoints;
            TVector<uint32>         SeedOf;
            FClothGraph             SeedGraph;

            // Between points, then between seeds, and in the end between particles.
            TVector<uint32>         Triangles;

            TVector<uint32>         ParticleOf;
            TVector<FClothParticle> Particles;
            TVector<FClothFan>      Fans;
            float                   Area          = 0.0f;
            uint32                  NumPinned     = 0;
            uint32                  NumFree       = 0;
            uint32                  FirstParticle = 0;
        };
    }

    void FClothMap::Resize(uint32 NumVertices)
    {
        Looseness.SetNum(static_cast<int32>(NumVertices), 0);
        Pieces.SetNum(static_cast<int32>(NumVertices), kNoPiece);
    }

    void FClothMap::Remap(TSpan<const uint32> OldToNew, uint32 NewCount)
    {
        FClothMap Out;
        Out.Budgets = Move(Budgets);
        Out.Resize(NewCount);
        for (uint32 Old = 0; Old < Math::Min(NumVertices(), static_cast<uint32>(OldToNew.Num())); ++Old)
        {
            const uint32 New = OldToNew[Old];
            if (New < NewCount && Pieces[Old] != kNoPiece && Looseness[Old] >= Out.Looseness[New])
            {
                Out.Looseness[New] = Looseness[Old];
                Out.Pieces[New]    = Pieces[Old];
            }
        }
        *this = Move(Out);
    }

    void FClothMap::Append(const FClothMap& Source, uint32 FirstVertex)
    {
        if (Source.IsEmpty())
        {
            return;
        }
        const uint32 FirstPiece = static_cast<uint32>(Budgets.Num());
        Resize(FirstVertex);
        if (FirstPiece + static_cast<uint32>(Source.Budgets.Num()) > kMaxClothPieces)
        {
            // Left to the bones, since a mesh has no numbers for more.
            Resize(FirstVertex + Source.NumVertices());
            return;
        }
        Looseness.Append(Source.Looseness);
        for (const uint8 Piece : Source.Pieces)
        {
            Pieces.Add(Piece == kNoPiece ? kNoPiece : static_cast<uint8>(FirstPiece + Piece));
        }
        Budgets.Append(Source.Budgets);
    }

    void FClothMap::RemovePiece(uint32 Piece)
    {
        for (int32 v = 0; v < Pieces.Num(); ++v)
        {
            if (Pieces[v] == Piece)
            {
                Looseness[v] = 0;
                Pieces[v]    = kNoPiece;
            }
            else if (Pieces[v] > Piece && Pieces[v] != kNoPiece)
            {
                --Pieces[v];
            }
        }
        Budgets.RemoveAt(static_cast<int32>(Piece));
    }

    uint32 FClothMap::Transfer(const FSkinnedSurface& From, const FClothMap& Source, const FSkinnedSurface& To)
    {
        Budgets = Source.Budgets;
        Resize(0);
        Resize(To.NumVertices());

        const FPointGrid Grid(To.PointPositions, Math::Max(From.Size * kTransferTolerance, 1.0e-6f));
        uint32 NumLost = 0;
        for (uint32 Point = 0; Point < From.NumPoints(); ++Point)
        {
            const uint32 Painted = From.PointVertices[From.PointStart[Point]];
            if (Painted >= Source.NumVertices() || Source.Pieces[Painted] == kNoPiece)
            {
                continue;
            }
            const uint32 Found = Grid.FindNearest(From.PointPositions[Point]);
            NumLost += Found == FPointGrid::kNoPoint ? 1u : 0u;
        }

        // Asked from the new mesh's side, so one with more vertices than before has no gaps in its paint.
        const FPointGrid Before(From.PointPositions, Math::Max(From.Size * kTransferTolerance, 1.0e-6f));
        for (uint32 Point = 0; Point < To.NumPoints(); ++Point)
        {
            const uint32 Found   = Before.FindNearest(To.PointPositions[Point]);
            const uint32 Painted = Found != FPointGrid::kNoPoint ? From.PointVertices[From.PointStart[Found]] : kNone;
            for (uint32 v = To.PointStart[Point]; v < To.PointStart[Point + 1u] && Painted < Source.NumVertices(); ++v)
            {
                Looseness[To.PointVertices[v]] = Source.Looseness[Painted];
                Pieces[To.PointVertices[v]]    = Source.Pieces[Painted];
            }
        }
        return NumLost;
    }

    bool FClothMap::IsConsistent(const FMeshletData& Meshlets, const char*& OutReason) const
    {
        if (IsEmpty())
        {
            return true;
        }
        if (static_cast<uint32>(Budgets.Num()) > kMaxClothPieces)
        {
            OutReason = "more pieces of cloth than a mesh can have";
            return false;
        }
        if (Looseness.Num() != Pieces.Num() || Algo::AnyOf(Pieces, [this](uint8 Piece) { return Piece != kNoPiece && Piece >= Budgets.Num(); }))
        {
            OutReason = "a vertex of cloth names no piece";
            return false;
        }
        return Meshlets.NamesSourceVertices(NumVertices(), OutReason);
    }

    FArchive& operator<<(FArchive& Ar, FClothMap& Data)
    {
        Ar << Data.Looseness;
        Ar << Data.Pieces;
        Ar << Data.Budgets;
        return Ar;
    }

    FClothGpuData BakeCloth(const FMeshResource& Resource)
    {
        LUMINA_PROFILE_SCOPE();

        FClothGpuData Out;
        const FClothMap& Map = Resource.Cloth;
        const FMeshletData& MD = Resource.MeshletData;
        const char* Reason = nullptr;
        if (!Resource.bSkinnedMesh || Map.IsEmpty() || !Map.IsConsistent(MD, Reason))
        {
            return Out;
        }
        const FSkinnedSurface Surface(Resource);
        if (Surface.IsEmpty())
        {
            return Out;
        }

        TVector<TUniquePtr<FClothPatch>> Patches(Map.Budgets.Num());
        Jobs::ParallelFor(static_cast<uint32>(Patches.Num()), [&](uint32 Piece) { Patches[Piece] = MakeUnique<FClothPatch>(Surface, Map, Piece); });
        for (int32 Piece = 0; Piece < Patches.Num(); ++Piece)
        {
            if (!Patches[Piece]->IsEmpty())
            {
                Patches[Piece]->Emit(static_cast<uint32>(Piece), Out);
            }
        }

        TVector<uint8> Unpinned(static_cast<int32>(Surface.NumVertices()), 0);
        Out.Ranges.SetNum(MD.Meshlets.Num());
        for (int32 m = 0; m < MD.Meshlets.Num(); ++m)
        {
            const FMeshlet& Meshlet = MD.Meshlets[m];
            FClothRange&    Range   = Out.Ranges[m];
            const uint32    First   = static_cast<uint32>(Out.Bindings.Num());
            bool bAny = false;
            Out.Bindings.SetNum(static_cast<int32>(First + Meshlet.VertexCount), FClothBinding{});
            for (uint32 Local = 0; Local < Meshlet.VertexCount; ++Local)
            {
                const uint32 Vertex = MD.MeshletSourceVertices[Meshlet.VertexOffset + Local];
                if (Map.Looseness[Vertex] == 0 || Vertex >= Surface.NumVertices() || !Patches.IsValidIndex(Map.Pieces[Vertex]))
                {
                    continue;
                }
                const FClothPatch& Patch = *Patches[Map.Pieces[Vertex]];
                if (!Patch.Holds(Surface.VertexPoint[Vertex]))
                {
                    continue;
                }
                const FVector3 At = DecodeMeshPosition(MD.PositionGrid, MD.MeshletSkinnedVertices[Meshlet.VertexOffset + Local].Position);
                FClothBinding& Binding = Out.Bindings[static_cast<int32>(First + Local)];
                Binding = Patch.IsEmpty() ? FClothBinding{} : Patch.Bind(Surface.VertexPoint[Vertex], At, Range.Reach);
                if (Binding.Particles[0] == FClothBinding::kNone)
                {
                    Unpinned[Vertex] = 1;
                    continue;
                }
                bAny = true;
            }
            if (bAny)
            {
                Range.FirstBinding = First;
            }
            else
            {
                Out.Bindings.SetNum(static_cast<int32>(First));
            }
        }
        Out.NumUnpinned = static_cast<uint32>(Algo::Count(Unpinned, static_cast<uint8>(1)));

        for (const FClothPiece& Piece : Out.Pieces)
        {
            for (uint32 p = Piece.FirstParticle; p < Piece.FirstParticle + Piece.NumParticles; ++p)
            {
                const FClothParticle& Particle = Out.Particles[p];
                const FVector3 Pin   = Out.Particles[Piece.FirstParticle + Particle.Tether].Position;
                const FVector3 Reach = FVector3(Particle.TetherLength);
                Out.Bounds = p == 0u ? SAABB(Pin - Reach, Pin + Reach) : SAABB(Math::Min(Out.Bounds.Min, Pin - Reach), Math::Max(Out.Bounds.Max, Pin + Reach));
            }
        }
        return Out;
    }
}
