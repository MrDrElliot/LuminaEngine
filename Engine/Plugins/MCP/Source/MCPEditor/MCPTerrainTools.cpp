#include "MCPTerrainTools.h"

#include "Agent/AgentAssetResolve.h"
#include "Agent/AgentEntityToken.h"
#include "Agent/AgentToolRegistry.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Core/Object/Cast.h"
#include "Session/SessionOps.h"
#include "Tools/Import/TextureImport.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "UI/Tools/TerrainEditMode.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/FoliageComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/TerrainComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Subsystems/TerrainSculptSystem.h"
#include "World/World.h"

namespace Lumina::MCP
{
    namespace MCPTerrainToolsInternal
    {
        constexpr int32 GTerrainMinResolution = 33;
        constexpr int32 GTerrainMaxResolution = 8193;

        bool IsValidTerrainResolution(int32 Value)
        {
            if (Value < GTerrainMinResolution || Value > GTerrainMaxResolution)
            {
                return false;
            }
            const int32 Quads = Value - 1;
            return (Quads & (Quads - 1)) == 0;
        }

        // Nearest-sampled onto the terrain grid, so any image size works and a matching size is exact.
        bool ImportTerrainLayerWeights(STerrainComponent& Terrain, const TVector<FString>& Paths, FString& OutError)
        {
            if (Paths.IsEmpty())
            {
                return true;
            }

            while (Terrain.Layers.Num() < Paths.Num())
            {
                Terrain.Layers.EmplaceGetRef().Name = Lumina::Format("Layer {}", Terrain.Layers.Num());
            }

            FTerrainStore* Store = Terrain.EnsureStore();
            const int32 Res = Store->GetResolution();
            TVector<uint64> Packed(GTerrainTileSamples * Res);
            for (int32 Layer = 0; Layer < Paths.Num(); ++Layer)
            {
                TOptional<Import::Textures::FTextureImportResult> Image = Import::Textures::ImportTexture(FStringView(Paths[Layer]), false);
                if (!Image.IsSet() || Image->Dimensions.x == 0 || Image->Dimensions.y == 0)
                {
                    OutError = Lumina::Format("Could not read the weightmap '{}'.", Paths[Layer]);
                    return false;
                }

                const uint32 Width = Image->Dimensions.x;
                const uint32 Height = Image->Dimensions.y;
                const int64 TexelBytes = Image->Pixels.Num() / (static_cast<int64>(Width) * Height);
                const bool b16Bit = Image->Format == EFormat::R16_UNORM || Image->Format == EFormat::RG16_UNORM || Image->Format == EFormat::RGBA16_UNORM;
                if (TexelBytes == 0)
                {
                    OutError = Lumina::Format("'{}' decoded to no pixels.", Paths[Layer]);
                    return false;
                }

                // Little-endian, so a 16-bit sample's high byte is the second one.
                const int64 ByteOffset = b16Bit ? 1 : 0;
                for (int32 Z0 = 0; Z0 < Res; Z0 += GTerrainTileSamples)
                {
                    const FIntVector2 Min(0, Z0), Size(Res, Math::Min(GTerrainTileSamples, Res - Z0));
                    Store->ReadWeights(0, Min, Size, Packed.GetData());
                    for (int32 Z = 0; Z < Size.y; ++Z)
                    {
                        const uint32 SrcY = Math::Min((uint32)((uint64)(Z0 + Z) * Height / Res), Height - 1);
                        for (int32 X = 0; X < Res; ++X)
                        {
                            const uint32 SrcX = Math::Min((uint32)((uint64)X * Width / Res), Width - 1);
                            const uint64 Weight = Image->Pixels[(static_cast<int64>(SrcY) * Width + SrcX) * TexelBytes + ByteOffset];
                            uint64& Texel = Packed[Z * Res + X];
                            Texel = (Texel & ~(0xFFull << (Layer * 8))) | (Weight << (Layer * 8));
                        }
                    }
                    Store->WriteWeights(Min, Size, Packed.GetData());
                }
            }

            Terrain.CPUState.bFullWeightsDirty = true;
            return true;
        }

        // Little-endian stream over a whole file, which reports overruns instead of reading past the end.
        class FFoliageFileReader
        {
        public:
            explicit FFoliageFileReader(const TVector<uint8>& InData) : Data(&InData) {}

            template<typename T>
            bool Read(T& Out)
            {
                if (Offset + sizeof(T) > static_cast<size_t>(Data->Num()))
                {
                    return false;
                }
                Memory::Memcpy(&Out, Data->GetData() + Offset, sizeof(T));
                Offset += sizeof(T);
                return true;
            }

            bool ReadString(FString& Out, uint16 Length)
            {
                if (Offset + Length > static_cast<size_t>(Data->Num()))
                {
                    return false;
                }
                Out = FStringView(reinterpret_cast<const char*>(Data->GetData()) + Offset, Length);
                Offset += Length;
                return true;
            }

            size_t Remaining() const { return static_cast<size_t>(Data->Num()) - Offset; }

        private:
            const TVector<uint8>* Data;
            size_t Offset = 0;
        };

        constexpr uint32 GFoliageFileMagic   = 0x4C4F464Cu;
        constexpr uint32 GFoliageFileVersion = 1u;
        constexpr int32  GFoliageInstanceFloats = 10;
        constexpr uint64 GFoliageTypeMinBytes   = sizeof(uint16) + sizeof(uint8) + sizeof(float);
        constexpr uint64 GFoliageInstanceBytes  = GFoliageInstanceFloats * sizeof(float) + sizeof(uint32);
    }
}

namespace Lumina
{
    FString CTerrainToolset::Create(const SCreateTerrainParams& In, SCreateTerrainResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPTerrainToolsInternal;
        const bool bRawHeightmap = In.HeightmapPath.EndsWith(".r16") || In.HeightmapPath.EndsWith(".raw");
        if (!bRawHeightmap && !IsValidTerrainResolution(In.Resolution))
        {
            return Lumina::Format("Resolution must be a power of two plus one, from {} to {}.",
                GTerrainMinResolution, GTerrainMaxResolution);
        }
        if (In.LayerWeightmapPaths.Num() > (int32)GTerrainMaxLayers)
        {
            return Lumina::Format("LayerWeightmapPaths has {} entries; terrain supports at most {} layers.",
                In.LayerWeightmapPaths.Num(), GTerrainMaxLayers);
        }
        if (In.TileWorldSize <= 0.0f || In.MaxHeight <= 0.0f)
        {
            return "TileWorldSize and MaxHeight must be positive.";
        }

        FString SceneError;
        ECS::FRegistry* Registry = SessionOps::GetSceneRegistry(SceneError);
        CWorld* World = SessionOps::GetSceneWorld(SceneError);
        if (Registry == nullptr || World == nullptr)
        {
            return SceneError;
        }

        ECS::FEntity Created = ECS::NullEntity;
        FString ImportError;

        SessionOps::RunCreationTransacted("Create Terrain (agent)", [&]()
        {
            Created = FTerrainEditMode::CreateDefaultTerrain(World);
            if (Created == ECS::NullEntity)
            {
                return;
            }

            if (SNameComponent* Name = World->TryGetComponent<SNameComponent>(Created); Name != nullptr && !In.Name.IsEmpty())
            {
                Name->Name = FName(*In.Name);
            }
            World->SetEntityLocation(Created, FVector3(In.Center.X, In.Center.Y, In.Center.Z));

            STerrainComponent& Terrain = World->GetComponent<STerrainComponent>(Created);
            Terrain.Resolution    = In.Resolution;
            Terrain.TileWorldSize = In.TileWorldSize;
            Terrain.MaxHeight     = In.MaxHeight;

            if (!FTerrainEditMode::ImportHeightmap(Terrain, *In.HeightmapPath, ImportError, Out.SourceWidth, Out.SourceHeight)
                || !ImportTerrainLayerWeights(Terrain, In.LayerWeightmapPaths, ImportError))
            {
                // Destroyed inside the transaction, so it sees no net creation and records no undo step.
                World->DestroyEntity(Created);
                return;
            }

            if (In.bCollision)
            {
                World->EmplaceComponent<STerrainColliderComponent>(Created);
            }
        }, SceneError);

        if (!ImportError.IsEmpty())
        {
            return ImportError;
        }
        if (Created == ECS::NullEntity)
        {
            return SceneError.IsEmpty() ? FString("The world refused to create the terrain.") : SceneError;
        }

        Out.Entity = Agent::FEntityTokens::Mint(*Registry, Created);
        return {};
    }

    FString CTerrainToolset::Sculpt(const STerrainSculptParams& In, STerrainSculptResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPTerrainToolsInternal;
        // Ramp is left out, since it needs a drag from one point to another rather than a dab.
        constexpr ETerrainBrushMode Modes[] = { ETerrainBrushMode::Sculpt, ETerrainBrushMode::Smooth, ETerrainBrushMode::Flatten, ETerrainBrushMode::Noise,
                                                ETerrainBrushMode::Erode, ETerrainBrushMode::Terrace, ETerrainBrushMode::Paint };
        constexpr const char* ModeNames[] = { "Sculpt", "Smooth", "Flatten", "Noise", "Erode", "Terrace", "Paint" };
        int32 ModeIndex = -1;
        for (int32 i = 0; i < int32(std::size(ModeNames)); ++i)
        {
            if (In.Mode == ModeNames[i])
            {
                ModeIndex = i;
            }
        }
        if (ModeIndex < 0)
        {
            return Lumina::Format("Mode '{}' is not one of Sculpt, Smooth, Flatten, Noise, Erode, Terrace or Paint.", In.Mode);
        }

        FString Error;
        CWorld* World = SessionOps::GetSceneWorld(Error);
        if (World == nullptr)
        {
            return Error;
        }

        ECS::FEntity Entity = ECS::NullEntity;
        if (In.Entity.IsEmpty())
        {
            for (ECS::FEntity Candidate : World->View<STerrainComponent>())
            {
                Entity = Candidate;
                break;
            }
        }
        else if (!Agent::FEntityTokens::Resolve(World->GetEntityRegistry(), FStringView(In.Entity), Entity, Error))
        {
            return Error;
        }
        STerrainComponent* Terrain = Entity != ECS::NullEntity ? World->TryGetComponent<STerrainComponent>(Entity) : nullptr;
        if (Terrain == nullptr)
        {
            return "No terrain to sculpt.";
        }

        FTerrainSculptDab Dab;
        Dab.Mode          = Modes[ModeIndex];
        Dab.TerrainOrigin = World->GetEntityTransform(Entity).GetLocation();
        Dab.WorldPosition = FVector3(In.X, Dab.TerrainOrigin.y, In.Z);
        Dab.Radius        = Math::Max(In.Radius, 1.0f);
        Dab.Strength      = Math::Saturate(In.Strength);
        Dab.DeltaSeconds  = Math::Clamp(In.Seconds, 0.0f, 10.0f);
        Dab.SculptSign    = In.bInvert ? int8(-1) : int8(1);
        Dab.FlattenHeight = In.FlattenHeight;

        const FName Label("Sculpt Terrain (agent)");
        const auto Sculpt = [&]
        {
            Terrain->EnsureStore();
            const TSharedPtr<FTerrainStore> Store = Terrain->Store;
            Store->BeginEdit();
            FTerrainSculptSystem::ApplyDab(*Terrain, Dab);
            SessionOps::RecordCommand(FTerrainEditMode::MakeStoreEditCommand(Label, Store, Store->EndEdit()));
        };
        if (!SessionOps::RunTransacted(Label, Sculpt, Error, { Entity }))
        {
            return Error;
        }

        FTerrainSculptSystem::SampleHeight(*Terrain, Dab.TerrainOrigin, In.X, In.Z, Out.Height);
        return {};
    }

    FString CTerrainToolset::ImportFoliage(const SImportFoliageParams& In, SImportFoliageResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPTerrainToolsInternal;
        TVector<uint8> Bytes;
        if (!Filesystem::ReadFile(Bytes, FStringView(In.Path)))
        {
            return Lumina::Format("Could not read '{}'.", In.Path);
        }

        FFoliageFileReader Reader(Bytes);
        uint32 Magic = 0, Version = 0, TypeCount = 0, InstanceCount = 0;
        if (!Reader.Read(Magic) || !Reader.Read(Version) || !Reader.Read(TypeCount) || !Reader.Read(InstanceCount)
            || Magic != GFoliageFileMagic || Version != GFoliageFileVersion)
        {
            return "Not a version 1 LFOL file.";
        }
        if (TypeCount * GFoliageTypeMinBytes + InstanceCount * GFoliageInstanceBytes > Reader.Remaining())
        {
            return "The file ends early for the type and instance counts in its header.";
        }

        FString SceneError;
        ECS::FRegistry* Registry = SessionOps::GetSceneRegistry(SceneError);
        CWorld* World = SessionOps::GetSceneWorld(SceneError);
        if (Registry == nullptr || World == nullptr)
        {
            return SceneError;
        }

        TVector<SFoliageType> Types;
        TVector<int32> Remap(TypeCount, Constants::kIndexNone);
        for (uint32 t = 0; t < TypeCount; ++t)
        {
            uint16 Length = 0;
            FString MeshPath;
            uint8 bCastShadow = 1;
            float CullDistance = 0.0f;
            if (!Reader.Read(Length) || !Reader.ReadString(MeshPath, Length) || !Reader.Read(bCastShadow) || !Reader.Read(CullDistance))
            {
                return "The type table ends early.";
            }

            CObject* Object = nullptr;
            FString Ignored;
            CStaticMesh* Mesh = Agent::ResolveAssetObject(FStringView(MeshPath), Object, Ignored) ? Cast<CStaticMesh>(Object) : nullptr;
            if (Mesh == nullptr)
            {
                Out.MissingMeshes.Add(MeshPath);
                continue;
            }

            Remap[t] = Types.Num();
            SFoliageType& Type = Types.EmplaceGetRef();
            Type.Name           = Mesh->GetName().ToString();
            Type.Mesh           = Mesh;
            Type.bCastShadow    = bCastShadow != 0;
            Type.CullDistance   = CullDistance;
            Type.bFollowTerrain = false;
            Type.bRandomYaw     = false;
        }

        TVector<SFoliageInstance> Instances;
        Instances.Reserve(InstanceCount);
        for (uint32 i = 0; i < InstanceCount; ++i)
        {
            float V[GFoliageInstanceFloats];
            uint32 TypeIndex = 0;
            for (float& Component : V)
            {
                if (!Reader.Read(Component))
                {
                    return "The instance table ends early.";
                }
            }
            if (!Reader.Read(TypeIndex))
            {
                return "The instance table ends early.";
            }
            if (TypeIndex >= TypeCount || Remap[TypeIndex] == Constants::kIndexNone)
            {
                continue;
            }

            SFoliageInstance& Instance = Instances.EmplaceGetRef();
            Instance.Position  = FVector3(V[0], V[1], V[2]);
            Instance.Rotation  = FVector4(V[3], V[4], V[5], V[6]);
            Instance.Scale     = FVector3(V[7], V[8], V[9]);
            Instance.TypeIndex = Remap[TypeIndex];
        }

        const FName EntityName(In.Name.IsEmpty() ? "Foliage" : *In.Name);
        TVector<ECS::FEntity> Stale;
        World->View<ECS::Read<SFoliageComponent>>().ForEach([&](ECS::FEntity Entity, const SFoliageComponent&)
        {
            const SNameComponent* Name = World->TryGetComponent<ECS::Read<SNameComponent>>(Entity);
            if (Name != nullptr && Name->Name == EntityName)
            {
                Stale.Add(Entity);
            }
        });

        // A creation transaction cannot restore what it destroys, so the replaced foliage gets its own undo step.
        if (!Stale.IsEmpty())
        {
            SessionOps::RunDestroyTransacted("Replace Foliage (agent)", Stale, [&]()
            {
                for (ECS::FEntity Entity : Stale)
                {
                    World->DestroyEntity(Entity);
                }
            }, SceneError);
        }

        ECS::FEntity Created = ECS::NullEntity;

        // Transacted like any other creation, so the level is marked dirty and the import survives a save.
        SessionOps::RunCreationTransacted("Import Foliage (agent)", [&]()
        {
            Created = World->ConstructEntity(EntityName);
            SFoliageComponent& Foliage = World->EmplaceComponent<SFoliageComponent>(Created);
            Foliage.Types     = Move(Types);
            Foliage.Instances = Move(Instances);
            MarkFoliageChanged(*World, Created, Foliage);
        }, SceneError);

        if (Created == ECS::NullEntity)
        {
            return SceneError.IsEmpty() ? FString("The world refused to create the foliage.") : SceneError;
        }

        const SFoliageComponent& Foliage = World->GetComponent<ECS::Read<SFoliageComponent>>(Created);
        Out.Entity    = Agent::FEntityTokens::Mint(*Registry, Created);
        Out.Types     = Foliage.Types.Num();
        Out.Instances = Foliage.Instances.Num();
        return {};
    }
}
