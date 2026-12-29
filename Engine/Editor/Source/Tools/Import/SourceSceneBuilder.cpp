#include "EditorPCH.h"
#include "SourceSceneBuilder.h"

#include "Containers/StringFormat.h"
#include "Core/Progress/SlowTask.h"
#include "Core/Threading/Atomic.h"
#include "FileSystem/FileSystem.h"
#include "Paths/Paths.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina::Import
{
    using namespace Mesh;

    namespace
    {
        constexpr float kGeometryProgress = 0.6f;

        // Coarse enough that authored duplicates collapse, and fine enough that a deliberate difference never does.
        constexpr float kKeySteps = 10000.0f;

        uint32 KeyWord(float Value)
        {
            const float Scaled = Value * kKeySteps;
            return static_cast<uint32>(static_cast<int32>(Scaled + (Scaled >= 0.0f ? 0.5f : -0.5f)));
        }

        template <typename T> requires (std::is_enum_v<T> || std::is_integral_v<T>)
        uint32 KeyWord(T Value)
        {
            return static_cast<uint32>(Value);
        }

        template <typename... TValues>
        void AddToKey(FSourceKey& Key, TValues... Values)
        {
            (Key.Add(KeyWord(Values)), ...);
        }

        FSourceKey MaterialKey(const FMeshImportMaterial& Material)
        {
            FSourceKey Key;
            Key.Reserve(80);
            AddToKey(Key, Material.BaseColorFactor.x, Material.BaseColorFactor.y, Material.BaseColorFactor.z, Material.BaseColorFactor.w,
                     Material.EmissiveColor.x, Material.EmissiveColor.y, Material.EmissiveColor.z,
                     Material.MetallicFactor, Material.RoughnessFactor, Material.IOR, Material.SpecularFactor,
                     Material.NormalScale, Material.OcclusionStrength, Material.ClearcoatFactor, Material.ClearcoatRoughness);
            AddToKey(Key, Material.AlphaMode, Material.AlphaCutoff, Material.bTwoSided, Material.bUnlit);
            AddToKey(Key, Material.BaseColorImage, Material.MetallicRoughnessImage, Material.MetallicImage, Material.RoughnessImage,
                     Material.NormalImage, Material.EmissiveImage, Material.OcclusionImage);
            for (const FTextureUVTransform& Transform : Material.UVTransforms)
            {
                AddToKey(Key, Transform.TexCoordSet, Transform.Offset.x, Transform.Offset.y, Transform.Scale.x, Transform.Scale.y, Transform.Rotation);
            }
            for (const EImportSampler Sampler : Material.Samplers)
            {
                AddToKey(Key, Sampler);
            }
            return Key;
        }

        // A suffix only where two meshes share a name, counted in slot order so it is the same on every import.
        FFixedString ClaimName(FFixedString&& MeshName, THashMap<FFixedString, uint32>& Uses)
        {
            uint32& Count = Uses[MeshName];
            if (Count++ > 0)
            {
                MeshName.Append("_").Append(Format("{}", Count - 1));
            }
            return Move(MeshName);
        }

        int32 KeepResource(TVector<TUniquePtr<FMeshResource>>& Resources, TUniquePtr<FMeshResource>&& Resource)
        {
            if (Resource == nullptr || Resource->GetNumVertices() == 0)
            {
                return Constants::kIndexNone;
            }
            return Resources.Add(Move(Resource));
        }
    }

    FName SourceNameOr(FStringView Name, const char* Kind, uint32 Index)
    {
        return Name.IsEmpty() ? FName(Kind, Index) : FName(Name);
    }

    FFixedString CleanSourceName(FStringView Raw)
    {
        FFixedString Clean(Raw);
        for (char& C : Clean)
        {
            C = C == '.' || C == '/' || C == '\\' ? '_' : C;
        }
        return Clean;
    }

    FSourceSceneBuilder::FSourceSceneBuilder(FMeshImportData& InData, FStringView SourcePath, FScopedSlowTask* InProgress)
        : Data(InData)
        , Name(VFS::FileName(SourcePath, true))
        , Directory(VFS::Parent(SourcePath))
        , Progress(InProgress)
    {
    }

    FFixedString FSourceSceneBuilder::PathBesideSource(FStringView Relative) const
    {
        return Paths::Combine(Directory, Relative);
    }

    FFixedString FSourceSceneBuilder::UnnamedSource(FStringView Kind, int32 Index) const
    {
        return FormatAs<FFixedString>("{}_{}{}", Name, Kind, Index);
    }

    void FSourceSceneBuilder::Step(float Work, FStringView Message) const
    {
        if (Progress != nullptr)
        {
            Progress->EnterProgressFrame(Work, Message);
        }
    }

    int32 FSourceSceneBuilder::AddImage(FSourceImage&& Image)
    {
        const int32 Index = ImageByKey.FindOrAdd(Image.Key, Data.Images.Num());
        if (Index == Data.Images.Num())
        {
            Data.Images.Add(Move(Image));
        }
        return Index;
    }

    void FSourceSceneBuilder::MarkImageRoles(const FMeshImportMaterial& Material)
    {
        // Taken from how a material uses the image rather than guessed from its file name.
        auto Mark = [this](int32 Image, ETextureColorSpace Role)
        {
            if (Data.Images.IsValidIndex(Image))
            {
                Data.Images[Image].IntendedColorSpace = Role;
            }
        };
        Mark(Material.BaseColorImage,         ETextureColorSpace::SRGB);
        Mark(Material.MetallicRoughnessImage, ETextureColorSpace::PackedData);
        Mark(Material.MetallicImage,          ETextureColorSpace::Linear);
        Mark(Material.RoughnessImage,         ETextureColorSpace::Linear);
        Mark(Material.OcclusionImage,         ETextureColorSpace::Linear);
        Mark(Material.EmissiveImage,          ETextureColorSpace::SRGB);
        Mark(Material.NormalImage,            ETextureColorSpace::NormalMap);
    }

    void FSourceSceneBuilder::AddMaterial(FMeshImportMaterial&& Material, bool bDeduplicate)
    {
        MarkImageRoles(Material);

        const int32 Next = Data.Materials.Num();
        const int32 Index = bDeduplicate ? MaterialByKey.FindOrAdd(MaterialKey(Material), Next) : Next;
        if (Index == Next)
        {
            Data.Materials.Add(Move(Material));
        }
        SourceToMaterial.Add(Index);
    }

    int16 FSourceSceneBuilder::MaterialSlot(int32 SourceMaterial) const
    {
        return static_cast<int16>(SourceToMaterial.IsValidIndex(SourceMaterial) ? SourceToMaterial[SourceMaterial] : Constants::kIndexNone);
    }

    int32 FSourceSceneBuilder::AddNode(FSourceSceneNode&& Node)
    {
        return Data.SceneNodes.Add(Move(Node));
    }

    void FSourceSceneBuilder::PlaceMesh(int32 Node, int32 SourceMesh, const FMatrix4& World)
    {
        // Both hold the source mesh until FinishScene turns it into a slot.
        Data.SceneNodes[Node].Kind     = ESourceNodeKind::Mesh;
        Data.SceneNodes[Node].MeshSlot = SourceMesh;
        Data.MeshInstances.Emplace(static_cast<uint32>(SourceMesh), static_cast<uint32>(Node), World);
    }

    void FSourceSceneBuilder::AddLight(int32 Node, FName LightName, ESourceNodeKind Kind, const FSourceLight& Light)
    {
        if (Kind == ESourceNodeKind::Empty)
        {
            return;
        }

        if (Data.SceneNodes[Node].Kind == ESourceNodeKind::Mesh)
        {
            QueuedLights.Emplace(Node, LightName, Kind, Light);
            return;
        }
        Data.SceneNodes[Node].Kind  = Kind;
        Data.SceneNodes[Node].Light = Light;
    }

    void FSourceSceneBuilder::FinishScene(int32 SourceMeshCount, bool bDeduplicateMeshes, TFunctionRef<void(int32, FSourceKey&)> WriteKey)
    {
        Data.SourceNodeCount = static_cast<uint32>(Data.SceneNodes.IsEmpty() ? SourceMeshCount : Data.SceneNodes.Num());

        for (const FQueuedLight& Queued : QueuedLights)
        {
            FSourceSceneNode& Node = Data.SceneNodes.AddDefaultedGetRef();
            Node.Name        = Queued.Name;
            Node.ParentIndex = Queued.Parent;
            Node.Kind        = Queued.Kind;
            Node.Light       = Queued.Light;
        }

        if (Data.MeshInstances.IsEmpty())
        {
            for (int32 i = 0; i < SourceMeshCount; ++i)
            {
                Data.MeshInstances.Emplace(static_cast<uint32>(i), static_cast<uint32>(Constants::kIndexNone), FMatrix4(1.0f));
            }
        }

        TVector<uint8> Placed(SourceMeshCount, 0);
        for (const FSourceMeshInstance& Instance : Data.MeshInstances)
        {
            Placed[Instance.SlotIndex] = 1;
        }

        TVector<int32> MeshToSlot(SourceMeshCount, Constants::kIndexNone);
        THashMap<FSourceKey, int32, FSourceKeyHash> SlotByKey;
        for (int32 i = 0; i < SourceMeshCount; ++i)
        {
            if (Placed[i] == 0)
            {
                continue;
            }

            MeshToSlot[i] = SlotToMesh.Num();
            if (bDeduplicateMeshes)
            {
                FSourceKey Key;
                WriteKey(i, Key);
                MeshToSlot[i] = SlotByKey.FindOrAdd(Move(Key), SlotToMesh.Num());
            }
            if (MeshToSlot[i] == SlotToMesh.Num())
            {
                SlotToMesh.Add(i);
            }
        }

        for (FSourceMeshInstance& Instance : Data.MeshInstances)
        {
            Instance.SlotIndex = static_cast<uint32>(MeshToSlot[Instance.SlotIndex]);
        }
        for (FSourceSceneNode& Node : Data.SceneNodes)
        {
            if (Node.Kind == ESourceNodeKind::Mesh)
            {
                Node.MeshSlot = MeshToSlot[Node.MeshSlot];
            }
        }
    }

    int32 FSourceSceneBuilder::FirstPlacement(int32 SourceMesh) const
    {
        const uint32 Slot  = static_cast<uint32>(Algo::IndexOf(SlotToMesh, SourceMesh));
        const auto   Found = Algo::FindIf(Data.MeshInstances, [Slot](const FSourceMeshInstance& Instance) { return Instance.SlotIndex == Slot; });
        return Found != Data.MeshInstances.end() ? static_cast<int32>(Found->NodeIndex) : Constants::kIndexNone;
    }

    void FSourceSceneBuilder::BuildMeshes(TFunctionRef<FStringView(int32)> NameOf,
                                          TFunctionRef<void(int32, FStringView, FMeshResource&, FMeshResource&)> Build)
    {
        struct FSlot
        {
            FFixedString              Name;
            TUniquePtr<FMeshResource> Static;
            TUniquePtr<FMeshResource> Skinned;
        };

        const int32 Count = SlotToMesh.Num();
        TVector<FSlot> Slots(Count);
        THashMap<FFixedString, uint32> Uses;
        for (int32 i = 0; i < Count; ++i)
        {
            const FStringView MeshName = NameOf(SlotToMesh[i]);
            Slots[i].Name = ClaimName(MeshName.IsEmpty() ? UnnamedSource("", SlotToMesh[i]) : CleanSourceName(MeshName), Uses);
        }

        TAtomic<uint32> Completed{0};
        Jobs::ParallelFor(static_cast<uint32>(Count), [&](uint32 Index)
        {
            FSlot& Slot = Slots[Index];
            Slot.Static  = MakeUnique<FMeshResource>();
            Slot.Skinned = MakeUnique<FMeshResource>();
            Slot.Static->Name          = FName(*(FString(Slot.Name) + "_Mesh"));
            Slot.Skinned->Name         = FName(*(FString(Slot.Name) + "_SkeletalMesh"));
            Slot.Skinned->bSkinnedMesh = true;

            Build(SlotToMesh[Index], Slot.Name.View(), *Slot.Static, *Slot.Skinned);
            Slot.Skinned->Morphs.NumVertices = static_cast<uint32>(Slot.Skinned->GetNumVertices());

            const uint32 Done = Completed.fetch_add(1) + 1;
            Step(kGeometryProgress / static_cast<float>(Count), FormatAs<FFixedString>("Processing geometry ({}/{} meshes)...", Done, Count));
        });

        Data.Resources.Reserve(Count);
        for (FSlot& Slot : Slots)
        {
            const int32 Static = KeepResource(Data.Resources, Move(Slot.Static));
            Data.MeshSlots.Emplace(Static, KeepResource(Data.Resources, Move(Slot.Skinned)));
        }
    }
}
