#include "RuntimePCH.h"
#include "Mesh.h"
#include "MeshBuildBatch.h"
#include <cfloat>
#include "Assets/AssetTypes/Material/Material.h"
#include "Containers/HashTable.h"
#include "Core/Console/ConsoleVariable.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/Cast.h"
#include "Core/Object/ObjectIteration.h"
#include "Core/Object/Package/Package.h"
#include "Memory/MemoryTracking.h"
#include "Renderer/MeshletHeaderSlab.h"
#include "Renderer/MeshQuantization.h"
#include "Renderer/RenderManager.h"
#include "Renderer/RHIUpload.h"
#include "Tools/Import/ImportHelpers.h"
#include "World/Scene/RenderScene/MeshResolveCache.h"

namespace Lumina
{
    namespace MeshGeometryStats
    {
        namespace
        {
            std::atomic<int64> GBlockBytes{ 0 };
            std::atomic<int64> GVertexBytes{ 0 };
            std::atomic<int64> GMeshCount{ 0 };
        }

        void Add(int64 BlockBytes, int64 VertexBytes)
        {
            GBlockBytes.fetch_add(BlockBytes, std::memory_order_relaxed);
            GVertexBytes.fetch_add(VertexBytes, std::memory_order_relaxed);
            GMeshCount.fetch_add(BlockBytes >= 0 ? 1 : -1, std::memory_order_relaxed);
        }

        void Log(const char* Context)
        {
            constexpr double kMiBDivisor = 1024.0 * 1024.0;
            LOG_DISPLAY("Mesh geometry ({}): {} meshes, {:.1f} MiB total, {:.1f} MiB vertex streams",
                Context, GMeshCount.load(std::memory_order_relaxed),
                (double)GBlockBytes.load(std::memory_order_relaxed) / kMiBDivisor,
                (double)GVertexBytes.load(std::memory_order_relaxed) / kMiBDivisor);
        }

        FAutoConsoleCommand GGeometryStatsCommand(
            "Mesh.GeometryStats",
            "Log the GPU bytes held by mesh geometry and how much of it is vertex streams.",
            [] { Log("console"); });
    }

    namespace
    {
        // A cooked mesh has dropped its Positions, so the meshlet streams and then the spheres stand in.
        SAABB ComputeMeshLocalBounds(const FMeshResource& Resource)
        {
            SAABB Bounds;
            Bounds.Min = { FLT_MAX, FLT_MAX, FLT_MAX };
            Bounds.Max = { -FLT_MAX, -FLT_MAX, -FLT_MAX };

            if (Resource.GetNumVertices() > 0)
            {
                for (const FVector3& P : Resource.Positions)
                {
                    Bounds.Min = Math::Min(Bounds.Min, P);
                    Bounds.Max = Math::Max(Bounds.Max, P);
                }
                return Bounds;
            }

            if (Resource.MeshletData.IsEmpty())
            {
                return Bounds;
            }

            const FMeshletData& MD = Resource.MeshletData;

            for (const FMeshVertexPosition& Packed : MD.VertexPositions)
            {
                const FVector3 P = DecodeMeshPosition(MD.PositionGrid, Packed);
                Bounds.Min = Math::Min(Bounds.Min, P);
                Bounds.Max = Math::Max(Bounds.Max, P);
            }

            for (const FMeshletSkinnedVertex& Skinned : MD.MeshletSkinnedVertices)
            {
                const FVector3 P = DecodeMeshPosition(MD.PositionGrid, Skinned.Position);
                Bounds.Min = Math::Min(Bounds.Min, P);
                Bounds.Max = Math::Max(Bounds.Max, P);
            }

            if (MD.VertexPositions.IsEmpty() && MD.MeshletSkinnedVertices.IsEmpty() && !MD.MeshletSpheres.IsEmpty())
            {
                // Conservative for culling but wildly loose for anything not roughly spherical.
                for (const FMeshletSphere& S : MD.MeshletSpheres)
                {
                    Bounds.Min = Math::Min(Bounds.Min, S.Center - FVector3(S.Radius));
                    Bounds.Max = Math::Max(Bounds.Max, S.Center + FVector3(S.Radius));
                }
            }

            return Bounds;
        }

        // Called from CreateForResource, so a mesh whose buffers rebuild refreshes the volume too.
        void CreateDistanceFieldTexture(FMeshResource& Resource)
        {
            LUMINA_MEMORY_SCOPE("Meshes");

            RHI::FManagedTexture& Texture = Resource.MeshBuffers.DistanceFieldTexture;

            // A rebuild that turned the field off must drop the old volume, and the sentinel stops shaders reading it.
            RHI::Textures::Release(Texture);

            const FDistanceFieldVolume& Volume = Resource.DistanceField;
            if (!Volume.IsValid())
            {
                return;
            }

            RHI::FManagedTextureDesc Desc;
            Desc.Type      = RHI::ETextureType::Tex3D;
            Desc.Width     = Volume.Dimensions.x;
            Desc.Height    = Volume.Dimensions.y;
            Desc.Depth     = Volume.Dimensions.z;
            Desc.Format    = EFormat::R8_UNORM;
            Desc.DebugName = "Mesh.DistanceField";

            Texture = RHI::Textures::Create(Desc);
            if (!Texture.IsValid())
            {
                LOG_ERROR("Distance field texture creation failed for mesh '{}'; SDF nodes will read as invalid.",
                          *Resource.Name);
                return;
            }

            RHI::Textures::Upload(Texture, 0, Volume.Distances.GetData(), Volume.Distances.Num());
        }

        RHI::FManagedTexture CreateImpostorAtlas(const FMeshImpostor& Impostor, const TVector<uint8>& Texels, const char* DebugName)
        {
            RHI::FManagedTextureDesc Desc;
            Desc.Width     = Impostor.GetAtlasSize();
            Desc.Height    = Impostor.GetAtlasSize();
            Desc.Mips      = Impostor.GetMipCount();
            Desc.Format    = Impostor.bCompressed ? EFormat::BC7_UNORM : EFormat::RGBA8_UNORM;
            Desc.DebugName = DebugName;

            RHI::FManagedTexture Texture = RHI::Textures::Create(Desc);
            if (!Texture.IsValid())
            {
                return Texture;
            }

            for (uint32 Mip = 0; Mip < Desc.Mips; ++Mip)
            {
                const uint32 Side  = Desc.Width >> Mip;
                const uint64 Bytes = (uint64)Side * Side * Impostor.GetBytesPerTexel();
                RHI::Textures::Upload(Texture, Mip, Texels.GetData() + Impostor.GetMipOffset(Mip), Bytes, Side, Side, Side);
            }
            return Texture;
        }

        // Called beside the distance field, so a rebuilt or rebaked mesh publishes its atlas on the same header.
        void CreateImpostorTextures(FMeshResource& Resource)
        {
            LUMINA_MEMORY_SCOPE("Meshes");

            FMeshResource::FMeshBuffers& MB = Resource.MeshBuffers;
            RHI::Textures::Release(MB.ImpostorBaseColorTexture);
            RHI::Textures::Release(MB.ImpostorNormalDepthTexture);
            RHI::Textures::Release(MB.ImpostorEmissiveTexture);
            if (!Resource.Impostor.IsValid() || Resource.bSkinnedMesh)
            {
                return;
            }

            MB.ImpostorBaseColorTexture   = CreateImpostorAtlas(Resource.Impostor, Resource.Impostor.BaseColor, "Mesh.ImpostorBaseColor");
            MB.ImpostorNormalDepthTexture = CreateImpostorAtlas(Resource.Impostor, Resource.Impostor.NormalDepth, "Mesh.ImpostorNormalDepth");
            if (Resource.Impostor.HasEmissive())
            {
                MB.ImpostorEmissiveTexture = CreateImpostorAtlas(Resource.Impostor, Resource.Impostor.Emissive, "Mesh.ImpostorEmissive");
            }
            if (!MB.ImpostorBaseColorTexture.IsValid() || !MB.ImpostorNormalDepthTexture.IsValid()
                || (Resource.Impostor.HasEmissive() && !MB.ImpostorEmissiveTexture.IsValid()))
            {
                LOG_ERROR("Impostor texture creation failed for mesh '{}', which draws its far proxies as splats.", *Resource.Name);
                RHI::Textures::Release(MB.ImpostorBaseColorTexture);
                RHI::Textures::Release(MB.ImpostorNormalDepthTexture);
                RHI::Textures::Release(MB.ImpostorEmissiveTexture);
            }
        }

        // Meshes built by the importer already carry palettes and are left alone.
        void BuildBonePalettes(FMeshletData& MData)
        {
            if (MData.MeshletBonePalettes.Num() == MData.Meshlets.Num())
            {
                return;
            }

            LUMINA_PROFILE_SCOPE();

            MData.MeshletBonePalettes.Reset();
            MData.MeshletBonePalettes.Reserve(MData.Meshlets.Num());
            MData.MeshletBoneIndices.Reset();
            MData.MeshletBoneIndices.Reserve(MData.Meshlets.Num() * 16);

            const uint32 VertexTotal = static_cast<uint32>(MData.MeshletSkinnedVertices.Num());

            FMeshletPaletteScratch Palette;

            for (const FMeshlet& Meshlet : MData.Meshlets)
            {
                // Vertices past MESHLET_MAX_VERTICES are skipped because no shader path reads them.
                const uint32 Begin = Meshlet.VertexOffset;
                const uint32 End   = Math::Min(Begin + Math::Min(Meshlet.VertexCount, (uint32)MESHLET_MAX_VERTICES),
                                               VertexTotal);

                Palette.Reset();

                for (uint32 v = Begin; v < End; ++v)
                {
                    FMeshletSkinnedVertex& Vertex = MData.MeshletSkinnedVertices[v];

                    uint32 Local = 0;
                    for (uint32 b = 0; b < 4u; ++b)
                    {
                        const uint32 Shift  = b * 8u;
                        const uint32 Weight = (Vertex.JointWeights >> Shift) & 0xFFu;

                        // A zero-weight influence contributes nothing, so it costs no palette entry.
                        const uint32 Slot = (Weight != 0u)
                            ? FindOrAddPaletteBone(Palette, (Vertex.JointIndices >> Shift) & 0xFFu)
                            : 0u;
                        Local |= Slot << Shift;
                    }
                    Vertex.JointIndices = Local;
                }

                AppendMeshletBonePalette(MData, Palette);
            }
        }

        // Shared by the header and the CPU swap test, so both agree on when the mesh swaps.
        float ImpostorTransitionScale(const FMeshResource& Resource)
        {
            return Lumina::Impostor::TransitionScale(Resource.GetSourceTriangleCount()) * Resource.Impostor.TransitionMultiplier;
        }

        // Split out so a texture refresh can rewrite the header without rebuilding anything else.
        FMeshletHeaderGPU MakeMeshletHeader(const FMeshResource& Resource)
        {
            const FMeshResource::FMeshBuffers& MB = Resource.MeshBuffers;
            const FDistanceFieldVolume& Volume    = Resource.DistanceField;

            const bool bHasField = MB.DistanceFieldTexture.IsValid()
                                && MB.DistanceFieldTexture.SampledSlot != RHI::kInvalidHeapSlot;
            const bool bHasImpostor = MB.ImpostorBaseColorTexture.IsValid() && MB.ImpostorNormalDepthTexture.IsValid();

            FMeshletHeaderGPU Header = {};
            Header.MeshletsAddress          = MB.MeshletBuffer;
            Header.SpheresAddress           = MB.MeshletSphereBuffer;
            Header.VerticesAddress          = MB.MeshletVertexBuffer;
            Header.PositionsAddress         = MB.MeshletPositionBuffer;
            Header.VertexRefsAddress        = MB.MeshletVertexRefBuffer;
            Header.VertexUV1sAddress        = MB.VertexUV1Buffer;
            Header.VertexColorsAddress      = MB.VertexColorBuffer;
            Header.VertexStreamFlags        = (MB.VertexUV1Buffer   != 0 ? MESH_VERTEX_STREAM_UV1   : 0u)
                                            | (MB.VertexColorBuffer != 0 ? MESH_VERTEX_STREAM_COLOR : 0u)
                                            | (Resource.UsesDerivedTangents() ? MESH_VERTEX_STREAM_DERIVED_TANGENT : 0u);
            Header.PositionGridAnchorX      = Resource.MeshletData.PositionGrid.AnchorX;
            Header.PositionGridAnchorY      = Resource.MeshletData.PositionGrid.AnchorY;
            Header.PositionGridAnchorZ      = Resource.MeshletData.PositionGrid.AnchorZ;
            Header.PositionGridExponent     = Resource.MeshletData.PositionGrid.Exponent;
            Header.TrianglesAddress         = MB.MeshletTriangleBuffer;
            Header.DistanceFieldIndex       = bHasField ? MB.DistanceFieldTexture.SampledSlot : DistanceField::kInvalidIndex;
            Header.DistanceFieldFlags       = Volume.bTwoSided ? (uint32)EDistanceFieldFlags::TwoSided : 0u;
            Header.DistanceFieldMinX        = Volume.VolumeMin.x;
            Header.DistanceFieldMinY        = Volume.VolumeMin.y;
            Header.DistanceFieldMinZ        = Volume.VolumeMin.z;
            Header.DistanceFieldSizeX       = Volume.VolumeSize.x;
            Header.DistanceFieldSizeY       = Volume.VolumeSize.y;
            Header.DistanceFieldSizeZ       = Volume.VolumeSize.z;
            Header.DistanceFieldMaxDistance = Volume.MaxDistance;
            Header.ConesAddress             = MB.MeshletConeBuffer;
            Header.LODBoundsAddress         = MB.MeshletLODBoundsBuffer;
            Header.Flags                    = (MB.MeshletLODBoundsBuffer != 0 ? MESH_HEADER_FLAG_CLUSTER_LOD : 0u)
                                            | (Resource.Impostor.bFullSphere ? MESH_HEADER_FLAG_IMPOSTOR_FULL_SPHERE : 0u)
                                            | (MB.MorphBlock.Gpu != 0 ? MESH_HEADER_FLAG_MORPHS : 0u)
                                            | (MB.ClothBlock.Gpu != 0 ? MESH_HEADER_FLAG_CLOTH : 0u);
            Header.BonePalettesAddress      = MB.MeshletBonePaletteBuffer;
            Header.BoneIndicesAddress       = MB.MeshletBoneIndexBuffer;
            Header.MeshletCount             = MB.MeshletCount;
            Header.BonePaletteCount         = (MB.MeshletBonePaletteBuffer != 0 && MB.MeshletBoneIndexBuffer != 0)
                                            ? MB.MeshletCount : 0u;

            // Zero when the bounds could not be derived; the shader reads that as a degenerate box.
            const SAABB& Local = Resource.LocalBounds;
            Header.LocalMinX                = Local.Min.x;
            Header.LocalMinY                = Local.Min.y;
            Header.LocalMinZ                = Local.Min.z;
            Header.LocalMaxX                = Local.Max.x;
            Header.LocalMaxY                = Local.Max.y;
            Header.LocalMaxZ                = Local.Max.z;

            const FMeshImpostor& Impostor   = Resource.Impostor;
            Header.ImpostorBaseColorIndex   = bHasImpostor ? MB.ImpostorBaseColorTexture.SampledSlot : 0u;
            Header.ImpostorNormalDepthIndex = bHasImpostor ? MB.ImpostorNormalDepthTexture.SampledSlot : 0u;
            Header.ImpostorFrames           = bHasImpostor ? Impostor.Frames : 0u;
            Header.ImpostorCenterX          = Impostor.Center.x;
            Header.ImpostorCenterY          = Impostor.Center.y;
            Header.ImpostorCenterZ          = Impostor.Center.z;
            Header.ImpostorRadius           = Impostor.Radius;
            Header.ImpostorFrameSize        = Impostor.FrameSize;
            Header.ImpostorTransitionScale  = ImpostorTransitionScale(Resource);
            Header.ImpostorEmissiveIndex    = bHasImpostor && MB.ImpostorEmissiveTexture.IsValid() ? MB.ImpostorEmissiveTexture.SampledSlot : 0u;
            Header.ImpostorEmissiveScale    = Impostor.EmissiveScale;
            Header.MorphAddress             = MB.MorphBlock.Gpu;
            Header.ClothAddress             = MB.ClothBlock.Gpu;
            return Header;
        }

        // One array of a block, whose address goes into the block's header.
        struct FBlockArray
        {
            uint64&     Address;
            const void* Data;
            uint64      Bytes;
        };

        template <typename T>
        FBlockArray BlockArray(uint64& Address, const TVector<T>& Elements)
        {
            return { Address, Elements.GetData(), sizeof(T) * static_cast<uint64>(Elements.Num()) };
        }

        // Replaces a block that starts with a header and holds the arrays it points at, leaving it empty when the GPU has no room.
        template <typename THeader>
        void UploadBlock(RHI::FGPUAllocation& Block, THeader& Header, std::initializer_list<FBlockArray> Arrays, const char* What, const FName& Mesh)
        {
            uint64 Bytes = Math::AlignUp(sizeof(THeader), (uint64)RHI::kDefaultAlign);
            for (const FBlockArray& Array : Arrays)
            {
                Array.Address = Bytes;
                Bytes = Math::AlignUp(Bytes + Array.Bytes, (uint64)RHI::kDefaultAlign);
            }

            const RHI::FGPUAllocation Made = RHI::Malloc(Bytes, RHI::kDefaultAlign, RHI::EMemoryType::GPUOnly);
            if (Made.Gpu == 0)
            {
                LOG_ERROR("The {} of '{}' needs {} KiB the GPU could not give, so the mesh draws without it.", What, Mesh, Bytes / 1024);
                return;
            }
            RHI::SetDebugName(Made.Gpu, What);

            bool bQueued = true;
            for (const FBlockArray& Array : Arrays)
            {
                bQueued &= Array.Bytes == 0 || RHI::UploadBuffer(Made, Array.Data, Array.Bytes, Array.Address);
                Array.Address += Made.Gpu;
            }
            if (!bQueued || !RHI::UploadBuffer(Made, &Header, sizeof(Header), 0))
            {
                LOG_ERROR("The {} upload of '{}' was dropped, so the mesh draws without it.", What, Mesh);
                RHI::Retire(Made);
                return;
            }
            Block = Made;
        }

        // Replaces the blend shapes on the GPU. The caller rewrites the header, which is what makes them live.
        void UploadMorphs(FMeshResource& Resource)
        {
            RHI::FGPUAllocation& Block = Resource.MeshBuffers.MorphBlock;
            RHI::RetireAfterExtract(Block);
            Block = {};

            const FMorphGpuData Morphs = BakeMorphTargets(Resource.Morphs, Resource.MeshletData);
            if (Morphs.Blocks.IsEmpty())
            {
                return;
            }

            FMorphHeaderGPU Header{};
            Header.NumShapes     = Resource.Morphs.GetNumShapes();
            Header.WeightRecords = GetMorphWeightRecords(Header.NumShapes);
            UploadBlock(Block, Header,
            {
                BlockArray(Header.RangesAddress, Morphs.Ranges),
                BlockArray(Header.BlocksAddress, Morphs.Blocks),
                BlockArray(Header.DeltasAddress, Morphs.Deltas),
            }, "Mesh.MorphTargets", Resource.Name);
        }

        // Replaces the cloth on the GPU, live once the caller rewrites the header.
        void UploadCloth(FMeshResource& Resource)
        {
            FMeshResource::FMeshBuffers& MB = Resource.MeshBuffers;
            RHI::RetireAfterExtract(MB.ClothBlock);
            MB.ClothBlock        = {};
            MB.ClothBounds       = {};
            MB.NumClothParticles = 0;
            MB.ClothSlots.Reset();

            const FClothGpuData Cloth = BakeCloth(Resource);
            if (Cloth.IsEmpty())
            {
                return;
            }

            FClothHeaderGPU Header{};
            Header.NumPieces    = static_cast<uint32>(Cloth.Pieces.Num());
            Header.NumParticles = static_cast<uint32>(Cloth.Particles.Num());
            UploadBlock(MB.ClothBlock, Header,
            {
                BlockArray(Header.PiecesAddress, Cloth.Pieces),
                BlockArray(Header.ParticlesAddress, Cloth.Particles),
                BlockArray(Header.ConstraintsAddress, Cloth.Constraints),
                BlockArray(Header.BatchesAddress, Cloth.Batches),
                BlockArray(Header.FansAddress, Cloth.Fans),
                BlockArray(Header.RangesAddress, Cloth.Ranges),
                BlockArray(Header.BindingsAddress, Cloth.Bindings),
            }, "Mesh.Cloth", Resource.Name);
            if (MB.ClothBlock.Gpu == 0)
            {
                return;
            }
            MB.ClothBounds       = Cloth.Bounds;
            MB.NumClothParticles = Header.NumParticles;
            for (const FClothPiece& Piece : Cloth.Pieces)
            {
                MB.ClothSlots.Add(static_cast<uint8>(Piece.Slot));
            }
        }

        // Grows Center and Radius to enclose the other sphere.
        void EncloseSphere(FVector3& Center, float& Radius, bool& bEmpty, const FVector3& OtherCenter, float OtherRadius)
        {
            if (bEmpty)
            {
                Center = OtherCenter;
                Radius = OtherRadius;
                bEmpty = false;
                return;
            }
            const float Distance = Math::Length(OtherCenter - Center);
            if (Distance + OtherRadius <= Radius)
            {
                return;
            }
            if (Distance + Radius <= OtherRadius)
            {
                Center = OtherCenter;
                Radius = OtherRadius;
                return;
            }
            const float Grown = (Radius + Distance + OtherRadius) * 0.5f;
            Center += (OtherCenter - Center) * ((Grown - Radius) / Distance);
            Radius  = Grown;
        }

        // Two entries per run of MESHLET_CULL_GROUP_SIZE meshlets, the cut's widest bounds and the run's sphere, which IsMeshletRunCulled reads after the per-meshlet ones.
        void BuildMeshletRunBounds(const FMeshletData& MD, TVector<FMeshletLODBounds>& Out)
        {
            const int32 NumMeshlets = MD.Meshlets.Num();
            const int32 NumRuns     = (NumMeshlets + MESHLET_CULL_GROUP_SIZE - 1) / MESHLET_CULL_GROUP_SIZE;
            Out.SetNum(NumRuns * 2);
            for (int32 Run = 0; Run < NumRuns; ++Run)
            {
                FMeshletLODBounds Lod    = {};
                FMeshletLODBounds Extent = {};
                Lod.SelfError   = kMeshletLODErrorInfinite;
                Lod.ParentError = 0.0f;
                bool bSelfEmpty   = true;
                bool bParentEmpty = true;
                bool bExtentEmpty = true;

                const int32 End = Math::Min((Run + 1) * MESHLET_CULL_GROUP_SIZE, NumMeshlets);
                for (int32 m = Run * MESHLET_CULL_GROUP_SIZE; m < End; ++m)
                {
                    const FMeshletLODBounds& B = MD.MeshletLODBounds[m];
                    EncloseSphere(Lod.SelfCenter, Lod.SelfRadius, bSelfEmpty, B.SelfCenter, B.SelfRadius);
                    EncloseSphere(Lod.ParentCenter, Lod.ParentRadius, bParentEmpty, B.ParentCenter, B.ParentRadius);
                    EncloseSphere(Extent.SelfCenter, Extent.SelfRadius, bExtentEmpty, MD.MeshletSpheres[m].Center, MD.MeshletSpheres[m].Radius);
                    Lod.SelfError   = Math::Min(Lod.SelfError, B.SelfError);
                    Lod.ParentError = Math::Max(Lod.ParentError, B.ParentError);
                }
                Out[Run * 2]     = Lod;
                Out[Run * 2 + 1] = Extent;
            }
        }

        // A skinned meshlet stores its own vertex copies, so the finest level's copies are welded back into one stream per vertex.
        bool RestoreSkinnedSourceStreams(const FMeshResource& Source, FMeshResource& Resource)
        {
            const FMeshletData& MD = Source.MeshletData;
            const bool bPalettes = MD.MeshletBonePalettes.Num() == MD.Meshlets.Num();

            // Blend shapes and cloth tell vertices apart that look alike at rest, so a mesh with either kept which was which.
            TVector<uint32> WeldedVertices;
            const uint32 NumSources = MD.MeshletSourceVertices.IsEmpty() ? WeldMeshletVertices(MD, WeldedVertices) : Source.GetNumSourceVertices();
            const TVector<uint32>& SourceOf = MD.MeshletSourceVertices.IsEmpty() ? WeldedVertices : MD.MeshletSourceVertices;
            TVector<uint32> SourceToRestored(NumSources, ~0u);

            TVector<uint32> Indices;
            auto Restore = [&](uint32 MeshletIdx, const FMeshlet& M, uint32 Local) -> uint32
            {
                uint32& Restored = SourceToRestored[SourceOf[M.VertexOffset + Local]];
                if (Restored != ~0u)
                {
                    return Restored;
                }
                Restored = (uint32)Resource.Positions.Num();

                // Palette slots resolve to skeleton bones, and a mesh saved before palettes already holds the bones.
                const FMeshletSkinnedVertex& V = MD.MeshletSkinnedVertices[M.VertexOffset + Local];
                const FMeshletBonePalette Palette = bPalettes ? MD.MeshletBonePalettes[MeshletIdx] : FMeshletBonePalette{};
                FU16Vector4 Joints;
                for (uint32 b = 0; b < 4u; ++b)
                {
                    const uint32 Slot = (V.JointIndices >> (b * 8u)) & 0xFFu;
                    Joints[b] = (uint16)(bPalettes && Slot < Palette.Count ? MD.MeshletBoneIndices[Palette.Offset + Slot] : Slot);
                }

                Resource.Positions.Add(DecodeMeshPosition(MD.PositionGrid, V.Position));
                Resource.Normals.Add(V.Normal);
                Resource.Tangents.Add(V.Tangent);
                Resource.UVs.Add(V.UV);
                Resource.UVs1.Add(V.UV1);
                Resource.Colors.Add(V.Color);
                Resource.JointIndices.Add(Joints);
                FU8Vector4 Weights;
                memcpy(&Weights, &V.JointWeights, sizeof(uint32));
                Resource.JointWeights.Add(Weights);
                return Restored;
            };

            for (FGeometrySurface& Surface : Resource.GeometrySurfaces)
            {
                Surface.StartIndex = (uint32)Indices.Num();
                const uint32 Begin = Surface.LODMeshletOffset[0];
                const uint32 End   = Math::Min(Begin + Surface.FinestMeshletCount(MD), (uint32)MD.Meshlets.Num());
                for (uint32 m = Begin; m < End; ++m)
                {
                    const FMeshlet& M = MD.Meshlets[m];
                    for (uint32 t = 0; t < M.TriangleCount; ++t)
                    {
                        const uint32 Packed = MD.MeshletTriangles[M.TriangleOffset + t];
                        Indices.Add(Restore(m, M, Packed & 0xFFu));
                        Indices.Add(Restore(m, M, (Packed >> 8) & 0xFFu));
                        Indices.Add(Restore(m, M, (Packed >> 16) & 0xFFu));
                    }
                }
                Surface.IndexCount = (uint32)Indices.Num() - Surface.StartIndex;
            }

            Resource.Indices = Move(Indices);
            Resource.Morphs = Source.Morphs;
            Resource.Morphs.Remap(SourceToRestored, (uint32)Resource.Positions.Num());
            Resource.Cloth = Source.Cloth;
            Resource.Cloth.Remap(SourceToRestored, (uint32)Resource.Positions.Num());
            return !Resource.Indices.IsEmpty();
        }

        // Saved before every mesh carried a hierarchy, or with the voxel levels whose flags nothing reads anymore.
        bool NeedsHierarchyRebuild(const FMeshResource& Resource)
        {
            if (Resource.MeshletData.IsEmpty())
            {
                return false;
            }
            if (Resource.MeshletData.MeshletLODBounds.IsEmpty())
            {
                return true;
            }
            for (const FGeometrySurface& Surface : Resource.GeometrySurfaces)
            {
                if ((Surface.LODMeshletCount[0] > 0u && !Surface.HasClusterLOD()) || (Surface.LODFlags & ~SURFACE_DESC_CLUSTER_LOD) != 0u)
                {
                    return true;
                }
            }
            return Algo::AnyOf(Resource.MeshletData.MeshletLODBounds, [](const FMeshletLODBounds& Bounds) { return Bounds.Flags != 0u; });
        }

        // Reads Source's finest baked level back into build streams on Resource, false when Source kept no CPU meshlets.
        bool RestoreSourceStreamsFromMeshlets(const FMeshResource& Source, FMeshResource& Resource)
        {
            const FMeshletData& MD = Source.MeshletData;
            if (MD.IsEmpty() || (Source.bSkinnedMesh ? MD.MeshletSkinnedVertices.IsEmpty() : MD.VertexPositions.IsEmpty()))
            {
                return false;
            }

            // Surfaces and the field carry over, and the build inputs the importer set keep steering the rebuild.
            Resource.Name                = Source.Name;
            Resource.GeometrySurfaces    = Source.GeometrySurfaces;
            Resource.DistanceField       = Source.DistanceField;
            Resource.bSkinnedMesh        = Source.bSkinnedMesh;
            Resource.bLODHierarchy       = Source.bLODHierarchy;
            Resource.bMeshletConeCulling = Source.bMeshletConeCulling;
            Resource.bOptimizeMeshlets   = Source.bOptimizeMeshlets;
            Resource.bFastMeshletBuild   = Source.bFastMeshletBuild;

            if (Source.bSkinnedMesh)
            {
                return RestoreSkinnedSourceStreams(Source, Resource);
            }

            const int32 NumVertices = MD.VertexPositions.Num();
            if (MD.VertexAttributes.Num() != NumVertices)
            {
                return false;
            }

            // Only the finest slot's vertices come back, since coarser levels hold vertices the source never had.
            constexpr uint32 kUnused = ~0u;
            TVector<uint32>  Compact(NumVertices, kUnused);
            TVector<uint32>  Indices;
            uint32           Used = 0;
            auto Remap = [&](uint32 Vertex)
            {
                uint32& Slot = Compact[Vertex];
                if (Slot == kUnused)
                {
                    Slot = Used++;
                }
                Indices.Add(Slot);
            };

            for (FGeometrySurface& Surface : Resource.GeometrySurfaces)
            {
                Surface.StartIndex = (uint32)Indices.Num();
                const uint32 Begin = Surface.LODMeshletOffset[0];
                const uint32 End   = Math::Min(Begin + Surface.FinestMeshletCount(MD), (uint32)MD.Meshlets.Num());
                for (uint32 m = Begin; m < End; ++m)
                {
                    const FMeshlet& M = MD.Meshlets[m];
                    for (uint32 t = 0; t < M.TriangleCount; ++t)
                    {
                        const uint32 Packed = MD.MeshletTriangles[M.TriangleOffset + t];
                        Remap(GetStaticVertexIndex(MD, M, Packed & 0xFFu));
                        Remap(GetStaticVertexIndex(MD, M, (Packed >> 8) & 0xFFu));
                        Remap(GetStaticVertexIndex(MD, M, (Packed >> 16) & 0xFFu));
                    }
                }
                Surface.IndexCount = (uint32)Indices.Num() - Surface.StartIndex;
            }

            Resource.ResizeVertices(Used);
            Resource.Indices = Move(Indices);

            const bool bHasUV1   = MD.VertexUV1s.Num()   == NumVertices;
            const bool bHasColor = MD.VertexColors.Num() == NumVertices;
            for (int32 v = 0; v < NumVertices; ++v)
            {
                const uint32 Slot = Compact[v];
                if (Slot == kUnused)
                {
                    continue;
                }
                Resource.Positions[Slot] = DecodeMeshPosition(MD.PositionGrid, MD.VertexPositions[v]);
                Resource.Normals[Slot]   = MD.VertexAttributes[v].Normal;
                Resource.Tangents[Slot]  = MD.VertexAttributes[v].Tangent;
                Resource.UVs[Slot]       = MD.VertexAttributes[v].UV;
                Resource.UVs1[Slot]      = bHasUV1 ? MD.VertexUV1s[v] : MD.VertexAttributes[v].UV;
                Resource.Colors[Slot]    = bHasColor ? MD.VertexColors[v] : 0xFFFFFFFFu;
            }
            return !Resource.Indices.IsEmpty();
        }

        // The finest baked level is all a cooked or old mesh keeps of its source, so every rebuild starts there.
        TUniquePtr<FMeshResource> BuildHierarchyFromFinest(const FMeshResource& Source)
        {
            TUniquePtr<FMeshResource> Rebuilt = MakeUnique<FMeshResource>();
            if (!RestoreSourceStreamsFromMeshlets(Source, *Rebuilt))
            {
                return nullptr;
            }

            // Normals and UVs survived the bake, and MikkTSpace rebuilds tangents from those.
            Rebuilt->bGenerateTangents = true;
            Import::Mesh::GenerateMeshlets(*Rebuilt);

            // The surface is unchanged, so what was baked from it still holds.
            Rebuilt->DistanceField = Source.DistanceField;
            Rebuilt->Impostor      = Source.Impostor;
            return Rebuilt;
        }
    }

    TUniquePtr<FMeshResource> CopyFinestLevel(const FMeshResource& Source)
    {
        TUniquePtr<FMeshResource> Copy = MakeUnique<FMeshResource>();
        return RestoreSourceStreamsFromMeshlets(Source, *Copy) ? Move(Copy) : nullptr;
    }

    TUniquePtr<FMeshResource> MakeOneBoneMesh(const FMeshResource& Source)
    {
        TUniquePtr<FMeshResource> Skinned = Source.bSkinnedMesh ? nullptr : CopyFinestLevel(Source);
        if (Skinned == nullptr)
        {
            return nullptr;
        }
        Skinned->bSkinnedMesh  = true;
        Skinned->DistanceField = {};
        Skinned->JointIndices.SetNum(Skinned->GetNumVertices(), FU16Vector4(0, 0, 0, 0));
        Skinned->JointWeights.SetNum(Skinned->GetNumVertices(), FU8Vector4(255, 0, 0, 0));
        Import::Mesh::GenerateMeshlets(*Skinned);
        return Skinned;
    }

    void MeshBuffers::CreateForResource(FMeshResource& Resource)
    {
        LUMINA_MEMORY_SCOPE("Meshes");

        if (Resource.MeshletData.IsEmpty())
        {
            return;
        }

        // CMesh hands its own box down; a procedural resource has none, so derive one for the header.
        if (!Resource.LocalBounds.IsValid())
        {
            Resource.LocalBounds = ComputeMeshLocalBounds(Resource);
        }

        LUMINA_PROFILE_SCOPE();

        const bool bSkinned = Resource.bSkinnedMesh;
        if (bSkinned)
        {
            BuildBonePalettes(Resource.MeshletData);
        }

        const FMeshletData& MData = Resource.MeshletData;
        FMeshResource::FMeshBuffers& MB = Resource.MeshBuffers;

        // The GPU bone fetch is unbounded, so a mesh outrunning its skeleton reads garbage matrices.
        if (bSkinned)
        {
            uint32 MaxJoint = 0;
            for (uint32 GlobalBone : MData.MeshletBoneIndices)
            {
                MaxJoint = Math::Max(MaxJoint, GlobalBone + 1u);
            }
            Resource.RequiredBoneCount = MaxJoint;
        }

        TVector<FMeshVertexNormalUV> NormalUVs;
        if (Resource.UsesDerivedTangents())
        {
            NormalUVs.SetNum(MData.VertexAttributes.Num());
            for (int32 i = 0; i < NormalUVs.Num(); ++i)
            {
                NormalUVs[i] = { MData.VertexAttributes[i].Normal, MData.VertexAttributes[i].UV };
            }
        }

        const void*  VertSrc    = bSkinned ? (const void*)MData.MeshletSkinnedVertices.GetData()
                                : !NormalUVs.IsEmpty() ? (const void*)NormalUVs.GetData() : (const void*)MData.VertexAttributes.GetData();
        const uint64 VertStride = bSkinned ? sizeof(FMeshletSkinnedVertex)
                                : Resource.UsesDerivedTangents() ? sizeof(FMeshVertexNormalUV) : sizeof(FMeshVertexAttributes);
        const uint64 VertCount  = bSkinned ? MData.MeshletSkinnedVertices.Num() : MData.VertexAttributes.Num();

        const uint64 MeshletBytes  = sizeof(FMeshlet)       * MData.Meshlets.Num();
        const uint64 SphereBytes   = sizeof(FMeshletSphere) * MData.MeshletSpheres.Num();
        const uint64 ConeBytes     = sizeof(FMeshletCone)   * MData.MeshletCones.Num();
        const uint64 VertexBytes   = VertCount              * VertStride;
        const uint64 PositionBytes = sizeof(FMeshVertexPosition) * MData.VertexPositions.Num();
        const uint64 RefBytes      = sizeof(uint32)         * MData.MeshletVertexRefs.Num();
        const uint64 UV1Bytes      = sizeof(uint32)         * MData.VertexUV1s.Num();
        const uint64 ColorBytes    = sizeof(uint32)         * MData.VertexColors.Num();
        const uint64 TriangleBytes = sizeof(uint32)         * MData.MeshletTriangles.Num();
        const uint64 PaletteBytes  = sizeof(FMeshletBonePalette) * MData.MeshletBonePalettes.Num();
        const uint64 BoneIdxBytes  = sizeof(uint32)         * MData.MeshletBoneIndices.Num();
        // Only a complete array is published; a partial one would be indexed past its end by the cull.
        const bool bLODBounds = MData.MeshletLODBounds.Num() == MData.Meshlets.Num() && MData.MeshletSpheres.Num() == MData.Meshlets.Num();
        TVector<FMeshletLODBounds> RunBounds;
        if (bLODBounds && !MData.MeshletLODBounds.IsEmpty())
        {
            BuildMeshletRunBounds(MData, RunBounds);
        }
        const uint64 MeshletLODBytes = bLODBounds ? sizeof(FMeshletLODBounds) * MData.MeshletLODBounds.Num() : 0u;
        const uint64 LODBoundsBytes  = MeshletLODBytes + sizeof(FMeshletLODBounds) * RunBounds.Num();

        const bool bMissingStaticStream = !bSkinned && (PositionBytes == 0 || RefBytes == 0);
        if (MeshletBytes == 0 || SphereBytes == 0 || ConeBytes == 0 || VertexBytes == 0 || TriangleBytes == 0 || bMissingStaticStream)
        {
            LOG_ERROR("Mesh rebuild failed: {} meshlets with an empty geometry stream "
                      "(meshlets {}, spheres {}, cones {}, vertices {}, positions {}, refs {}, triangles {} bytes). Previous geometry kept.",
                      MData.Meshlets.Num(), MeshletBytes, SphereBytes, ConeBytes, VertexBytes, PositionBytes, RefBytes, TriangleBytes);
            return;
        }

        uint64 Cursor = 0;
        auto Reserve = [&Cursor](uint64 Bytes)
        {
            const uint64 Offset = Math::AlignUp(Cursor, (uint64)RHI::kDefaultAlign);
            Cursor = Offset + Bytes;
            return Offset;
        };

        const uint64 MeshletOffset  = Reserve(MeshletBytes);
        const uint64 SphereOffset   = Reserve(SphereBytes);
        const uint64 ConeOffset     = Reserve(ConeBytes);
        const uint64 VertexOffset   = Reserve(VertexBytes);
        const uint64 PositionOffset = Reserve(PositionBytes);
        const uint64 RefOffset      = Reserve(RefBytes);
        const uint64 UV1Offset      = Reserve(UV1Bytes);
        const uint64 ColorOffset    = Reserve(ColorBytes);
        const uint64 TriangleOffset = Reserve(TriangleBytes);
        const uint64 PaletteOffset  = Reserve(PaletteBytes);
        const uint64 BoneIdxOffset  = Reserve(BoneIdxBytes);
        const uint64 LODBoundsOffset = Reserve(LODBoundsBytes);

        const RHI::FGPUAllocation Block = RHI::Malloc(Cursor, RHI::kDefaultAlign, RHI::EMemoryType::GPUOnly);

        if (Block.Gpu == 0)
        {
            LOG_ERROR("Mesh rebuild failed: {} KiB GPU allocation for {} meshlets. Previous geometry kept.",
                      Cursor / 1024, MData.Meshlets.Num());
            return;
        }

        RHI::SetDebugName(Block.Gpu, bSkinned ? "Mesh.SkinnedGeometry" : "Mesh.Geometry");

        // A stream the staging ring could not take leaves raw Malloc bytes behind the header, so none may be skipped.
        bool bQueued = true;
        auto UploadIfPresent = [&Block, &bQueued](const void* Source, uint64 Bytes, uint64 Offset)
        {
            if (Bytes != 0)
            {
                bQueued &= RHI::UploadBuffer(Block, Source, Bytes, Offset);
            }
        };
        UploadIfPresent(MData.Meshlets.GetData(),          MeshletBytes,  MeshletOffset);
        UploadIfPresent(MData.MeshletSpheres.GetData(),    SphereBytes,   SphereOffset);
        UploadIfPresent(MData.MeshletCones.GetData(),      ConeBytes,     ConeOffset);
        UploadIfPresent(VertSrc,                           VertexBytes,   VertexOffset);
        UploadIfPresent(MData.MeshletTriangles.GetData(),  TriangleBytes, TriangleOffset);
        UploadIfPresent(MData.VertexPositions.GetData(),   PositionBytes, PositionOffset);
        UploadIfPresent(MData.MeshletVertexRefs.GetData(), RefBytes,      RefOffset);
        UploadIfPresent(MData.VertexUV1s.GetData(),        UV1Bytes,      UV1Offset);
        UploadIfPresent(MData.VertexColors.GetData(),      ColorBytes,    ColorOffset);
        UploadIfPresent(MData.MeshletLODBounds.GetData(),  MeshletLODBytes, LODBoundsOffset);
        UploadIfPresent(RunBounds.GetData(),               LODBoundsBytes - MeshletLODBytes, LODBoundsOffset + MeshletLODBytes);

        if (PaletteBytes != 0 && BoneIdxBytes != 0)
        {
            UploadIfPresent(MData.MeshletBonePalettes.GetData(), PaletteBytes, PaletteOffset);
            UploadIfPresent(MData.MeshletBoneIndices.GetData(),  BoneIdxBytes, BoneIdxOffset);
        }

        if (!bQueued)
        {
            LOG_ERROR("Mesh rebuild failed: a geometry upload of {} meshlets was dropped. Previous geometry kept.",
                      MData.Meshlets.Num());
            RHI::Retire(Block);
            return;
        }

        MB.ReleaseGeometryBuffers();

        MB.GeometryBlock         = Block;
        MB.VertexStreamBytes     = VertexBytes + PositionBytes + RefBytes + UV1Bytes + ColorBytes;
        MeshGeometryStats::Add((int64)Block.Size, (int64)MB.VertexStreamBytes);
        MB.MeshletBuffer         = Block.Gpu + MeshletOffset;
        MB.MeshletSphereBuffer   = Block.Gpu + SphereOffset;
        MB.MeshletConeBuffer     = Block.Gpu + ConeOffset;
        MB.MeshletVertexBuffer   = Block.Gpu + VertexOffset;
        MB.MeshletPositionBuffer  = PositionBytes != 0 ? Block.Gpu + PositionOffset : 0;
        MB.MeshletVertexRefBuffer = RefBytes      != 0 ? Block.Gpu + RefOffset      : 0;
        MB.VertexUV1Buffer        = UV1Bytes      != 0 ? Block.Gpu + UV1Offset      : 0;
        MB.VertexColorBuffer      = ColorBytes    != 0 ? Block.Gpu + ColorOffset    : 0;
        MB.MeshletTriangleBuffer  = Block.Gpu + TriangleOffset;
        MB.MeshletLODBoundsBuffer = LODBoundsBytes != 0 ? Block.Gpu + LODBoundsOffset : 0;

        // Null for a static mesh; SkinVertex reads that as bind pose rather than misreading the indices.
        MB.MeshletBonePaletteBuffer = (PaletteBytes != 0 && BoneIdxBytes != 0) ? Block.Gpu + PaletteOffset : 0;
        MB.MeshletBoneIndexBuffer   = (PaletteBytes != 0 && BoneIdxBytes != 0) ? Block.Gpu + BoneIdxOffset : 0;
        MB.MeshletCount          = (uint32)MData.Meshlets.Num();

        // The header publishes the heap slot, and a failed allocation leaves the sentinel every SDF path gates on.
        CreateDistanceFieldTexture(Resource);
        CreateImpostorTextures(Resource);
        UploadMorphs(Resource);
        UploadCloth(Resource);

        if (MB.MeshletHeaderSlot == MeshletHeaderSlab::kNullSlot)
        {
            MB.MeshletHeaderSlot = MeshletHeaderSlab::Acquire();
        }
        MeshletHeaderSlab::Write(MB.MeshletHeaderSlot, MakeMeshletHeader(Resource));

        // Read after the header write is queued, so it names that write's batch or a later one.
        MB.UploadBatch = RHI::Upload::BatchForQueuedOps();
    }

    void MeshBuffers::RefreshTextures(FMeshResource& Resource)
    {
        LUMINA_MEMORY_SCOPE("Meshes");

        // The mesh never got its buffers, so the next CreateForResource picks the textures up anyway.
        if (Resource.MeshBuffers.MeshletHeaderSlot == MeshletHeaderSlab::kNullSlot)
        {
            return;
        }

        CreateDistanceFieldTexture(Resource);
        CreateImpostorTextures(Resource);

        // Rewritten into the same slot, and the replaced textures retire a frame late so the old indices still resolve.
        MeshletHeaderSlab::Write(Resource.MeshBuffers.MeshletHeaderSlot, MakeMeshletHeader(Resource));
    }

    static void NameSourceVertices(FMeshletData& Meshlets)
    {
        if (Meshlets.MeshletSourceVertices.IsEmpty())
        {
            WeldMeshletVertices(Meshlets, Meshlets.MeshletSourceVertices);
        }
    }

    bool PaintCloth(FMeshResource& Resource, FClothMap&& Cloth)
    {
        if (!Cloth.IsEmpty())
        {
            NameSourceVertices(Resource.MeshletData);
        }

        const char* Reason = nullptr;
        if (!Cloth.IsConsistent(Resource.MeshletData, Reason))
        {
            LOG_ERROR("The new cloth of '{}' does not fit the mesh ({}), so it keeps what it has.", Resource.Name, Reason);
            return false;
        }
        Resource.Cloth = Move(Cloth);
        return true;
    }

    void CMesh::SetMorphTargets(FMorphTargetSet&& Morphs)
    {
        if (MeshResources == nullptr)
        {
            return;
        }

        if (!Morphs.IsEmpty())
        {
            NameSourceVertices(MeshResources->MeshletData);
        }

        const char* Reason = nullptr;
        if (!Morphs.IsConsistent(MeshResources->MeshletData, Reason))
        {
            LOG_ERROR("The new blend shapes of '{}' do not fit the mesh ({}), so it keeps the ones it has.", GetName(), Reason);
            return;
        }
        MeshResources->Morphs = Move(Morphs);
        MeshBuffers::RefreshMorphs(*MeshResources);

        // The cull bounds and every instance's weight layout follow the shapes.
        FMeshResolveCache::InvalidateDependency(this);
    }

    void CMesh::SetCloth(FClothMap&& Cloth)
    {
        if (MeshResources != nullptr && PaintCloth(*MeshResources, Move(Cloth)))
        {
            MeshBuffers::RefreshCloth(*MeshResources);
            FMeshResolveCache::InvalidateDependency(this);
        }
    }

    void MeshBuffers::RefreshCloth(FMeshResource& Resource)
    {
        LUMINA_MEMORY_SCOPE("Meshes");

        if (Resource.MeshBuffers.MeshletHeaderSlot != MeshletHeaderSlab::kNullSlot)
        {
            UploadCloth(Resource);
            RefreshHeader(Resource);
        }
    }

    void MeshBuffers::RefreshMorphs(FMeshResource& Resource)
    {
        LUMINA_MEMORY_SCOPE("Meshes");

        if (Resource.MeshBuffers.MeshletHeaderSlot != MeshletHeaderSlab::kNullSlot)
        {
            UploadMorphs(Resource);
            RefreshHeader(Resource);
        }
    }

    void MeshBuffers::RefreshHeader(FMeshResource& Resource)
    {
        if (Resource.MeshBuffers.MeshletHeaderSlot != MeshletHeaderSlab::kNullSlot)
        {
            MeshletHeaderSlab::Write(Resource.MeshBuffers.MeshletHeaderSlot, MakeMeshletHeader(Resource));
        }
    }

    void CMesh::Serialize(FArchive& Ar)
    {
        // A save that lands before the staged resource publishes still writes the newest geometry, and the box that goes with it.
        FMeshResource* Staged = Ar.IsWriting() ? PendingMeshResources.get() : nullptr;
        if (Staged != nullptr)
        {
            const TGuardValue<SAABB> StagedBounds(BoundingBox, Staged->LocalBounds.IsValid() ? Staged->LocalBounds : ComputeMeshLocalBounds(*Staged));
            Super::Serialize(Ar);
        }
        else
        {
            Super::Serialize(Ar);
        }

        LUMINA_MEMORY_SCOPE("Meshes");
        if (!MeshResources)
        {
            MeshResources = MakeUnique<FMeshResource>();
        }
        Ar << (Staged != nullptr ? *Staged : *MeshResources);
    }

    void CMesh::PostLoad()
    {
        LUMINA_MEMORY_SCOPE("Meshes");

        // A cooked mesh has no Positions, so regenerating would replace the baked box with a lossy decode.
        if (!BoundingBox.IsValid())
        {
            GenerateBoundingBox();
        }

        // Fallback for procedurally-generated meshes that bypass the import finalize pass.
        if (MeshResources && MeshResources->MeshletData.IsEmpty() && !MeshResources->Indices.IsEmpty())
        {
            Import::Mesh::GenerateMeshlets(*MeshResources);
        }

        // Rebuilt before the first upload, so nothing ever draws the old layout and a resave keeps the hierarchy.
        if (MeshResources && NeedsHierarchyRebuild(*MeshResources))
        {
            if (TUniquePtr<FMeshResource> Rebuilt = BuildHierarchyFromFinest(*MeshResources))
            {
                MeshResources = Move(Rebuilt);
                MarkPackageDirty();
                LOG_INFO("Mesh '{}' had an outdated cluster hierarchy and was rebuilt from its finest level. Save it to keep the rebuild.", GetName().ToString());
            }
        }

        GenerateGPUBuffers();
    }

    void CMesh::OnReferencesReplaced()
    {
        // A slot material that was nulled is still what every resolve entry for this mesh draws with.
        FMeshResolveCache::InvalidateDependency(this);
    }

    void CMesh::OnDestroy()
    {
        Super::OnDestroy();

        // Copies of the header address live on in resolve entries, so the next cull would fault the device.
        FMeshResolveCache::InvalidateDependency(this);
    }

    bool CMesh::IsReadyForRender() const
    {
        LUMINA_PROFILE_SCOPE();

        if (HasAnyFlag(OF_NeedsLoad))
        {
            return false;
        }

        // Zero when GPU buffer creation failed; the header address is fetched through unguarded.
        if (MeshResources == nullptr || MeshResources->MeshBuffers.MeshletHeaderSlot == MeshletHeaderSlab::kNullSlot)
        {
            return false;
        }

        const bool bMaterialsReady = Algo::AllOf(Materials, [](const TStrongObjectPtr<CMaterialInterface>& Material)
        {
            return Material != nullptr && Material->IsReadyForRender();
        });

        return bMaterialsReady && !Materials.IsEmpty();
    }

    bool CMesh::IsGeometryResident() const
    {
        return !HasAnyFlag(OF_NeedsLoad) && MeshResources != nullptr && MeshResources->MeshBuffers.MeshletHeaderSlot != MeshletHeaderSlab::kNullSlot;
    }

    CMaterialInterface* CMesh::GetMaterialAtSlot(int32 Slot) const
    {
        return Materials.IsValidIndex(Slot) ? Materials[Slot].Get() : nullptr;
    }

    void CMesh::SetMaterialAtSlot(int32 Slot, CMaterialInterface* NewMaterial)
    {
        if (Materials.Num() <= Slot)
        {
            Materials.Add(NewMaterial);
        }
        else
        {
            Materials[Slot] = NewMaterial;
        }

        // Only this mesh's resolve entries re-resolve, not every mesh component in every world.
        FMeshResolveCache::InvalidateDependency(this);
    }

    void CMesh::PostPropertyChange(FProperty* ChangedProperty)
    {
        Super::PostPropertyChange(ChangedProperty);

        if (MeshResources != nullptr && MeshResources->Impostor.TransitionMultiplier != ImpostorSettings.TransitionScale)
        {
            MeshResources->Impostor.TransitionMultiplier = ImpostorSettings.TransitionScale;
            MeshBuffers::RefreshHeader(*MeshResources);
        }
    }

    void CMesh::GenerateBoundingBox()
    {
        BoundingBox = MeshResources ? ComputeMeshLocalBounds(*MeshResources) : SAABB();
    }

    void CMesh::GenerateGPUBuffers()
    {
        // A process with no renderer has no RHI, and it keeps the CPU streams a mesh collider still reads.
        if (TryRender() == nullptr)
        {
            return;
        }

        // The box is already computed by PostLoad, and the header publishes it for the LocalBounds node.
        MeshResources->LocalBounds = BoundingBox;
        MeshResources->Impostor.TransitionMultiplier = ImpostorSettings.TransitionScale;

        // Same meshlet layout as before, and the header rides the same upload batch as the block it names.
        UploadGeometry(*MeshResources);

        // Only this mesh's resolve entries re-resolve, so loading one mesh leaves every other component alone.
        FMeshResolveCache::InvalidateDependency(this);
    }

    void CMesh::UploadGeometry(FMeshResource& Resource)
    {
        MeshBuffers::CreateForResource(Resource);

        // The CPU streams were only build inputs, which the GPU copy replaces.
        Resource.ClearVertices();
        Resource.Indices.Reset();
        Resource.Indices.Shrink();
    }

    void CMesh::SetMeshResource(TUniquePtr<FMeshResource>&& NewResource)
    {
        // ThumbnailManager's primitive meshes arrive without baked meshlets.
        if (NewResource && NewResource->MeshletData.IsEmpty() && !NewResource->Indices.IsEmpty())
        {
            Import::Mesh::GenerateMeshlets(*NewResource);
        }

        StageMeshResource(Move(NewResource));

        // With no renderer nothing is drawing the current resource, so the staged one publishes at once.
        FRenderManager* RenderManager = TryRender();
        if (RenderManager != nullptr && PendingMeshResources != nullptr)
        {
            RenderManager->WatchMeshPublish(this);
        }
        else
        {
            PublishPendingMeshResource();
        }
    }

    void CMesh::SetMeshResourceBatched(TUniquePtr<FMeshResource>&& NewResource)
    {
        if (!FMeshBuildBatchScope::IsOpen())
        {
            SetMeshResource(Move(NewResource));
            return;
        }

        // A first resource replaces nothing that draws, so code later in the scope can read it at once.
        if (MeshResources == nullptr)
        {
            ReplaceMeshResources(Move(NewResource));
            GenerateBoundingBox();
        }
        else
        {
            PendingMeshResources = Move(NewResource);
        }
        FMeshBuildBatchScope::DeferMeshlets(this);
    }

    void CMesh::StageMeshResource(TUniquePtr<FMeshResource>&& NewResource)
    {
        PendingMeshResources = Move(NewResource);
        if (PendingMeshResources)
        {
            // Measured while the raw positions are still around, since the upload drops them.
            PendingMeshResources->LocalBounds = ComputeMeshLocalBounds(*PendingMeshResources);
            if (TryRender() != nullptr)
            {
                UploadGeometry(*PendingMeshResources);
            }
        }

        // Nothing draws the current resource, or ever will in a headless process with no renderer, so there is no previous geometry to keep live.
        if (MeshResources == nullptr || (Global::GIsHeadless && TryRender() == nullptr))
        {
            PublishPendingMeshResource();
        }
    }

    void CMesh::ReplaceMeshResources(TUniquePtr<FMeshResource>&& NewResource)
    {
        // The first geometry a mesh gets replaces nothing, so it keeps the version anything built from a loaded mesh saw.
        if (MeshResources != nullptr)
        {
            ++GeometryVersion;
        }
        MeshResources = Move(NewResource);
    }

    bool CMesh::PublishPendingMeshResource()
    {
        if (PendingMeshResources == nullptr)
        {
            return true;
        }
        if (!RHI::Upload::IsBatchComplete(PendingMeshResources->MeshBuffers.UploadBatch))
        {
            return false;
        }

        // The replaced resource's destructor retires its block and slot behind the frames still recording them.
        ReplaceMeshResources(Move(PendingMeshResources));
        BoundingBox = MeshResources->LocalBounds;

        // The surfaces' LOD tables and header slot changed, which every instance of this mesh reads through its resolve entry.
        FMeshResolveCache::InvalidateDependency(this);
        return true;
    }

    void CMesh::BuildDeferredMeshlets()
    {
        FMeshResource* Resource = PendingMeshResources ? PendingMeshResources.get() : MeshResources.get();
        if (Resource && Resource->MeshletData.IsEmpty() && !Resource->Indices.IsEmpty())
        {
            Import::Mesh::GenerateMeshlets(*Resource);
        }
    }

    void CMesh::UploadDeferredBuffers()
    {
        if (PendingMeshResources)
        {
            TUniquePtr<FMeshResource> Resource = Move(PendingMeshResources);
            SetMeshResource(Move(Resource));
        }
        else if (MeshResources)
        {
            GenerateGPUBuffers();
        }
    }

    bool CMesh::HasDistanceField() const
    {
        return MeshResources != nullptr && MeshResources->DistanceField.IsValid();
    }

    void CMesh::BuildDistanceField()
    {
        if (MeshResources == nullptr)
        {
            return;
        }

        // Build clears its output on every failure path, which would destroy a good field on a failed rebuild.
        FDistanceFieldVolume NewVolume;
        const bool bBuilt = DistanceField::Build(*MeshResources, DistanceFieldSettings, NewVolume);

        // A disabled setting is a real instruction to drop the field rather than a failure.
        if (!bBuilt && DistanceFieldSettings.bEnabled && MeshResources->DistanceField.IsValid())
        {
            return;
        }

        MeshResources->DistanceField = Move(NewVolume);

        // GenerateGPUBuffers would rebuild the whole meshlet set to publish a volume the header can carry.
        MeshBuffers::RefreshTextures(*MeshResources);

        // Instances carry whether their mesh has a field, so they re-resolve to pick the change up.
        FMeshResolveCache::InvalidateDependency(this);
    }

    bool CMesh::HasImpostor() const
    {
        return MeshResources != nullptr && MeshResources->Impostor.IsValid();
    }

    float CMesh::GetImpostorTransitionPixels(float BasePixels) const
    {
        if (MeshResources == nullptr)
        {
            return BasePixels;
        }
        return Lumina::Impostor::TransitionPixels(BasePixels, ImpostorTransitionScale(*MeshResources), MeshResources->Impostor.FrameSize);
    }

    void CMesh::SetImpostor(FMeshImpostor&& Impostor)
    {
        if (MeshResources == nullptr)
        {
            return;
        }
        MeshResources->Impostor = Move(Impostor);
        MeshResources->Impostor.TransitionMultiplier = ImpostorSettings.TransitionScale;
        Lumina::Impostor::Compress(MeshResources->Impostor);
        MeshBuffers::RefreshTextures(*MeshResources);

        // Instances carry whether their mesh has an impostor, so they re-resolve to pick the change up.
        FMeshResolveCache::InvalidateDependency(this);
    }

    bool CMesh::RebuildVirtualGeometry()
    {
        if (MeshResources == nullptr)
        {
            return false;
        }

        LUMINA_MEMORY_SCOPE("Meshes");

        // Built beside the live resource, so instances keep drawing it until the rebuild has uploaded.
        TUniquePtr<FMeshResource> Rebuilt = BuildHierarchyFromFinest(*MeshResources);
        if (!Rebuilt)
        {
            LOG_WARN("Virtual geometry rebuild skipped for '{}', it has no finest level to rebuild from.", GetName().ToString());
            return false;
        }

        SetMeshResource(Move(Rebuilt));
        return true;
    }

    namespace
    {
        // Rebuilds every loaded mesh with the current builder, which otherwise needs each mesh reimported by hand.
        void RebuildAllVirtualGeometry()
        {
            // Collected first, since a rebuild creates GPU objects while the object array is walked.
            TVector<CMesh*> Meshes;
            ForEachObject([&Meshes](CObjectBase* Object, int32)
            {
                CMesh* Mesh = Object != nullptr ? Cast<CMesh>(static_cast<CObject*>(Object)) : nullptr;
                if (Mesh != nullptr && !Mesh->HasAnyFlag(OF_NeedsLoad | OF_MarkedDestroy) && Mesh->GetPackage() != nullptr
                    && !Mesh->GetPackage()->IsTransientPackage())
                {
                    Meshes.Add(Mesh);
                }
            });

            uint32 Rebuilt = 0;
            for (CMesh* Mesh : Meshes)
            {
                if (Mesh->RebuildVirtualGeometry())
                {
                    Mesh->MarkPackageDirty();
                    ++Rebuilt;
                }
            }
            LOG_INFO("Mesh.RebuildVirtualGeometry: rebuilt {} of {} loaded meshes. Save to keep them.", Rebuilt, Meshes.Num());
        }

        FAutoConsoleCommand GRebuildVirtualGeometryCommand(
            "Mesh.RebuildVirtualGeometry",
            "Rebuild every loaded mesh's cluster hierarchy from its finest level, leaving their packages dirty.",
            &RebuildAllVirtualGeometry);

        void DumpVirtualGeometry()
        {
            ForEachObject([](CObjectBase* Object, int32)
            {
                CMesh* Mesh = Object != nullptr ? Cast<CMesh>(static_cast<CObject*>(Object)) : nullptr;
                const FMeshResource* Resource = Mesh != nullptr && !Mesh->HasAnyFlag(OF_NeedsLoad) ? Mesh->TryGetMeshResource() : nullptr;
                if (Resource == nullptr || Resource->GeometrySurfaces.IsEmpty())
                {
                    return;
                }

                const SAABB& Box = Mesh->GetAABB();
                LOG_INFO("VG '{}': {} meshlets, {} LOD bounds, LOD distance scale {:.2f}, extent ({:.2f} {:.2f} {:.2f})", Mesh->GetName().ToString(),
                    Resource->MeshletData.Meshlets.Num(), Resource->MeshletData.MeshletLODBounds.Num(), Mesh->LODDistanceScale,
                    Box.Max.x - Box.Min.x, Box.Max.y - Box.Min.y, Box.Max.z - Box.Min.z);

                for (int32 SurfaceIdx = 0; SurfaceIdx < Resource->GeometrySurfaces.Num(); ++SurfaceIdx)
                {
                    const FGeometrySurface& Surface = Resource->GeometrySurfaces[SurfaceIdx];
                    LOG_INFO("  surface {} '{}' flags={:#x} slots={}", SurfaceIdx, Surface.ID.ToString(), Surface.LODFlags, Surface.NumLODs);
                    for (uint32 Slot = 0; Slot < Surface.NumLODs; ++Slot)
                    {
                        LOG_INFO("    slot {} meshlets={} error={:.4f} parent={:.4f}", Slot,
                            Surface.LODMeshletCount[Slot], Surface.LODError[Slot], Surface.LODParentError[Slot]);

                        const uint32 First = Surface.LODMeshletOffset[Slot];
                        if (Surface.LODMeshletCount[Slot] > 0u && First < (uint32)Resource->MeshletData.MeshletLODBounds.Num())
                        {
                            const FMeshletLODBounds& B = Resource->MeshletData.MeshletLODBounds[First];
                            LOG_INFO("      first meshlet self=({:.2f} {:.2f} {:.2f}) r={:.2f} e={:.4f} parent=({:.2f} {:.2f} {:.2f}) r={:.2f} e={:.4f} flags={}",
                                B.SelfCenter.x, B.SelfCenter.y, B.SelfCenter.z, B.SelfRadius, B.SelfError,
                                B.ParentCenter.x, B.ParentCenter.y, B.ParentCenter.z, B.ParentRadius, B.ParentError, B.Flags);
                        }
                    }
                }
            });
        }

        FAutoConsoleCommand GDumpVirtualGeometryCommand(
            "Mesh.DumpVirtualGeometry",
            "Log every loaded mesh's per-surface LOD slots, their errors and parent errors.",
            &DumpVirtualGeometry);
    }
}
