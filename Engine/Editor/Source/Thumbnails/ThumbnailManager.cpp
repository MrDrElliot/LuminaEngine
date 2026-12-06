#include "Core/Threading/Thread.h"
#include "World/ECS/Registry.h"
#include "ThumbnailManager.h"
#include "Memory/MemoryTracking.h"
#include "ThumbnailCache.h"
#include "ThumbnailScene.h"
#include "ThumbnailUtils.h"
#include "Assets/AssetRegistry/AssetData.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/Material/MaterialInstance.h"
#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Containers/Algorithm.h"
#include "Assets/AssetTypes/ParticleSystem/ParticleSystem.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectFlags.h"
#include "Core/Object/Package/Package.h"
#include "Core/Object/Package/Thumbnail/PackageThumbnail.h"
#include "Paths/Paths.h"
#include "Renderer/RHITexture.h"

#include "TaskSystem/TaskSystem.h"
#include "TaskSystem/ThreadedCallback.h"
#include "Tools/PrimitiveManager/PrimitiveManager.h"
#include "World/Entity/Components/EnvironmentComponent.h"
#include "World/Entity/Components/SkyLightComponent.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/Entity/Components/ParticleSystemComponent.h"
#include "World/Entity/Components/PostProcessComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Scene/RenderScene/SceneMeshes.h"


namespace Lumina
{

    static CThumbnailManager* ThumbnailManagerSingleton = nullptr;

    // Callers key records by the asset path with or without its extension, so both spellings name one package.
    static bool IsSamePackagePath(FStringView A, FStringView B)
    {
        constexpr FStringView Extension = ".lasset";
        auto Stem = [&](FStringView Path)
        {
            return Path.EndsWith(Extension) ? Path.Mid(0, Path.Len() - Extension.Len()) : Path;
        };
        return Stem(A) == Stem(B);
    }

    namespace
    {
        uint64 MixHash(uint64 Value)
        {
            Value ^= Value >> 30; Value *= 0xBF58476D1CE4E5B9ull;
            Value ^= Value >> 27; Value *= 0x94D049BB133111EBull;
            return Value ^ (Value >> 31);
        }

        // A mesh is drawn with its materials and their textures, so its thumbnail key folds in every hard dependency's content.
        uint64 ThumbnailKey(const FAssetData& Asset)
        {
            uint64 Key = Asset.ContentHash;
            TVector<FGuid> Visited = { Asset.AssetGUID };
            TVector<FGuid> Pending;
            auto Follow = [&](const FAssetData& Data)
            {
                for (const FAssetDependency& Dependency : Data.Dependencies)
                {
                    if (Dependency.Type == EDependencyType::Hard && !Algo::Contains(Visited, Dependency.TargetGUID))
                    {
                        Visited.Add(Dependency.TargetGUID);
                        Pending.Add(Dependency.TargetGUID);
                    }
                }
            };
            Follow(Asset);
            while (!Pending.IsEmpty())
            {
                const FGuid GUID = Pending.Last();
                Pending.Pop();
                if (const FAssetDataPtr Dependency = FAssetRegistry::Get().GetAssetByGUID(GUID))
                {
                    // Summed, so the order dependencies are visited in never changes the key.
                    Key += MixHash(Dependency->ContentHash);
                    Follow(*Dependency);
                }
            }
            return Key;
        }

        // A material still compiling its shaders captures as the default material, as does a mesh drawn with one.
        bool AreMaterialsReady(CObject* Asset)
        {
            if (CMaterialInterface* Material = Cast<CMaterialInterface>(Asset))
            {
                return Material->IsReadyForRender();
            }
            if (CMesh* Mesh = Cast<CMesh>(Asset))
            {
                for (uint32 Slot = 0; Slot < Mesh->GetNumMaterials(); ++Slot)
                {
                    const CMaterialInterface* Material = Mesh->GetMaterialAtSlot(static_cast<int32>(Slot));
                    if (Material != nullptr && !Material->IsReadyForRender())
                    {
                        return false;
                    }
                }
            }
            return true;
        }
    }

    CThumbnailManager::CThumbnailManager()
    {
    }

    CThumbnailManager::~CThumbnailManager() = default;

    void CThumbnailManager::Initialize()
    {
        (void)CPackage::OnPackageDestroyed.AddMember(this, &ThisClass::OnPackageDestroyed);

        // Any registry change may have altered content hashes, so flag a sweep for stale records.
        (void)FAssetRegistry::Get().GetOnAssetRegistryUpdated().AddLambda([this]()
        {
            bRegistryDirty.store(true, std::memory_order_relaxed);
        });

        constexpr float kThumbnailFOV       = 35.0f;
        constexpr float kMeshFramingScale   = 3.2f;   // Margin around bounds
        constexpr float kSphereFramingScale = 2.75f;   // Sphere fills ~60% of frame

        auto SetupStudioLighting = [](FThumbnailScene& Scene)
        {
            CWorld* World = Scene.GetWorld();
            ECS::FEntity Light = Scene.SpawnEntity("StudioLight");
            World->EmplaceComponent<SDirectionalLightComponent>(Light);
            World->EmplaceComponent<SEnvironmentComponent>(Light);
            World->EmplaceComponent<SSkyLightComponent>(Light);
        };

        // Bounding-sphere framing so wide-flat and tall-narrow meshes frame the same as cubes.
        auto FrameBounds = [](FThumbnailScene& Scene, const SAABB& Bounds)
        {
            const FVector3 Center  = Bounds.GetCenter();
            const float    Radius  = Math::Max(Math::Length(Bounds.GetSize() * 0.5f), 0.5f);
            const FVector3 Dir     = Math::Normalize(FVector3(1.0f, 0.6f, 1.0f));
            const FVector3 CamPos  = Center + Dir * (Radius * kMeshFramingScale);
            Scene.SetCameraTransform(CamPos, Center, kThumbnailFOV);
        };

        auto RenderSkeletalMesh = [SetupStudioLighting, FrameBounds](FThumbnailScene& Scene, CSkeletalMesh* Mesh)
        {
            if (Mesh == nullptr)
            {
                return;
            }

            CWorld* World = Scene.GetWorld();

            SetupStudioLighting(Scene);

            ECS::FEntity MeshEntity = Scene.SpawnEntity("SkeletalMesh");
            SSkeletalMeshComponent& MeshComponent = World->EmplaceComponent<SSkeletalMeshComponent>(MeshEntity);
            MeshComponent.SetSkeletalMesh(Mesh);

            SAABB Bounds = Mesh->GetAABB();
            if (Mesh->Skeleton.IsValid())
            {
                Mesh->Skeleton->ComputeBindPoseSkinningMatrices(MeshComponent.BoneTransforms);
                MeshComponent.bRenderBonesDirty = true;

                if (const FMeshResource* Resource = Mesh->TryGetMeshResource())
                {
                    const TVector<uint32>& BoneIndices = Resource->MeshletData.MeshletBoneIndices;
                    if (!BoneIndices.IsEmpty() && BoneIndices[0] < static_cast<unsigned int>(MeshComponent.BoneTransforms.Num()))
                    {
                        Bounds = Bounds.ToWorld(MeshComponent.BoneTransforms[BoneIndices[0]]);
                    }
                }
            }

            FrameBounds(Scene, Bounds);
        };

        RegisterThumbnailRenderer(CStaticMesh::StaticClass(), [SetupStudioLighting, FrameBounds](FThumbnailScene& Scene, CObject* Asset)
            {
                CStaticMesh* Mesh = Cast<CStaticMesh>(Asset);
                if (Mesh == nullptr)
                {
                    return;
                }

                CWorld* World = Scene.GetWorld();

                SetupStudioLighting(Scene);

                ECS::FEntity MeshEntity = Scene.SpawnEntity("Mesh");
                World->EmplaceComponent<SStaticMeshComponent>(MeshEntity).SetStaticMesh(Mesh);

                FrameBounds(Scene, Mesh->GetAABB());
            });

        RegisterThumbnailRenderer(CSkeletalMesh::StaticClass(), [RenderSkeletalMesh](FThumbnailScene& Scene, CObject* Asset)
            {
                RenderSkeletalMesh(Scene, Cast<CSkeletalMesh>(Asset));
            });

        // A skeleton shows its preview mesh (the only renderable it carries).
        RegisterThumbnailRenderer(CSkeleton::StaticClass(), [RenderSkeletalMesh](FThumbnailScene& Scene, CObject* Asset)
            {
                CSkeleton* Skeleton = Cast<CSkeleton>(Asset);
                if (Skeleton == nullptr)
                {
                    return;
                }
                RenderSkeletalMesh(Scene, Skeleton->PreviewMesh.Get());
            });

        // An animation shows its skeleton's preview mesh in bind pose (posing would need the anim system ticked).
        RegisterThumbnailRenderer(CAnimation::StaticClass(), [RenderSkeletalMesh](FThumbnailScene& Scene, CObject* Asset)
            {
                CAnimation* Animation = Cast<CAnimation>(Asset);
                if (Animation == nullptr || !Animation->Skeleton.IsValid())
                {
                    return;
                }
                RenderSkeletalMesh(Scene, Animation->Skeleton->PreviewMesh.Get());
            });

        RegisterThumbnailRenderer(CMaterialInterface::StaticClass(), [SetupStudioLighting](FThumbnailScene& Scene, CObject* Asset)
            {
                CMaterialInterface* Material = Cast<CMaterialInterface>(Asset);
                if (Material == nullptr)
                {
                    return;
                }

                CWorld* World = Scene.GetWorld();

                SetupStudioLighting(Scene);

                // PP materials are screen-space; mesh override falls back to default. Use a volume.
                CMaterial* BaseMaterial = Material->GetMaterial();
                const bool bIsPostProcess = BaseMaterial != nullptr && BaseMaterial->GetMaterialType() == EMaterialType::PostProcess;

                ECS::FEntity MeshEntity = Scene.SpawnEntity("PreviewSphere");
                SStaticMeshComponent& MeshComp = World->EmplaceComponent<SStaticMeshComponent>(MeshEntity);
                MeshComp.SetStaticMesh(CPrimitiveManager::Get().SphereMesh.Get());
                if (!bIsPostProcess)
                {
                    MeshComp.MaterialOverrides.Add(Material);
                }

                if (bIsPostProcess)
                {
                    ECS::FEntity VolumeEntity = Scene.SpawnEntity("PreviewPostProcessVolume");
                    SPostProcessComponent& Volume = World->EmplaceComponent<SPostProcessComponent>(VolumeEntity);
                    Volume.bInfiniteExtent = true;
                    Volume.PostProcessMaterials.Add(Material);
                }

                // Sphere mesh has a half-meter radius.
                const FVector3 Dir = Math::Normalize(FVector3(0.0f, 0.25f, 1.0f));
                Scene.SetCameraTransform(Dir * kSphereFramingScale, FVector3(0.0f), kThumbnailFOV);
            });

        RegisterThumbnailRenderer(CParticleSystem::StaticClass(), [SetupStudioLighting](FThumbnailScene& Scene, CObject* Asset)
            {
                CParticleSystem* PS = Cast<CParticleSystem>(Asset);
                if (PS == nullptr)
                {
                    return;
                }

                CWorld* World = Scene.GetWorld();

                SetupStudioLighting(Scene);

                ECS::FEntity ParticleEntity = Scene.SpawnEntity("ParticleSystem");
                World->EmplaceComponent<SParticleSystemComponent>(ParticleEntity).ParticleSystem = PS;

                // No AABB on a particle system; fixed pull-back for typical spawn radius.
                const FVector3 Dir = Math::Normalize(FVector3(0.0f, 0.25f, 1.0f));
                Scene.SetCameraTransform(Dir * 4.0f, FVector3(0.0f), kThumbnailFOV);
            });
    }

    CThumbnailManager& CThumbnailManager::Get()
    {
        static FOnceFlag Flag;
        CallOnce(Flag, []()
        {
            ThumbnailManagerSingleton = NewRootedObject<CThumbnailManager>();
            ThumbnailManagerSingleton->Initialize();
        });

        return *ThumbnailManagerSingleton;
    }

    FPackageThumbnail* CThumbnailManager::GetThumbnailForPackage(const FName& Package)
    {
        {
            FReadScopeLock Lock(ThumbnailLock);
            auto It = Thumbnails.Find(Package);
            if (It != nullptr)
            {
                FThumbnailRecord* Record = It->get();
                if (Record != nullptr && Record->Thumbnail.IsReadyForRender())
                {
                    return &Record->Thumbnail;
                }
                // In-flight or failed, so show the generic icon and do not re-enqueue.
                return nullptr;
            }
        }

        // First sighting, so insert a placeholder to dedup concurrent callers and resolve asynchronously.
        {
            FWriteScopeLock Lock(ThumbnailLock);
            if (Thumbnails.Contains(Package))
            {
                return nullptr;   // another caller raced us in; let its resolve run
            }
            auto Record = MakeUnique<FThumbnailRecord>();
            Record->Thumbnail.LoadState.store(FPackageThumbnail::EState::Requested, std::memory_order_release);
            Thumbnails.Add(Package, Move(Record));
        }

        ResolveThumbnailAsync(Package);
        return nullptr;
    }

    void CThumbnailManager::ResolveThumbnailAsync(FName Package)
    {
        LUMINA_MEMORY_SCOPE("Thumbnails");
        Jobs::Spawn(Jobs::EJobPriority::Normal, [](CThumbnailManager* Self, FName PackageName) -> Jobs::TTask<void>
        {
            // The returned pointer is only valid under the registry's momentary lock, so snapshot it now.
            FGuid        GUID;
            uint64       Key = 0;
            FName        ClassName;
            FFixedString PackagePath;
            {
                const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(*PackageName);
                if (Data == nullptr)
                {
                    Self->SetRecordState(PackageName, FPackageThumbnail::EState::Failed);
                    co_return;
                }
                GUID        = Data->AssetGUID;
                Key         = ThumbnailKey(*Data);
                ClassName   = Data->AssetClass;
                PackagePath = Data->Path;
            }

            // Through a member, because the same map lookup written in this coroutine body never found the record.
            Self->SetRecordIdentity(PackageName, GUID, Key);

            // 1. Sidecar cache (fast path; no package load once warm).
            {
                FPackageThumbnail Cached;
                if (ThumbnailCache::Load(GUID, Key, Cached))
                {
                    Self->UploadAndStore(PackageName, Cached);
                    co_return;
                }
            }

            // An embedded image is only refreshed when an asset editor saves, so anything that can be rendered is rendered instead.
            CClass* Klass = FindObject<CClass>(ClassName);
            const bool bCanRender = Klass != nullptr && Self->CanGenerateFor(Klass);
            if (!bCanRender)
            {
                CPackage* Pkg = CPackage::LoadPackage(PackagePath);
                if (Pkg != nullptr)
                {
                    if (FPackageThumbnail* Embedded = Pkg->GetPackageThumbnail())
                    {
                        if (!Embedded->ImageData.IsEmpty())
                        {
                            ThumbnailCache::Save(GUID, Key, *Embedded);
                            Self->UploadAndStore(PackageName, *Embedded);
                            co_return;
                        }
                    }
                }
            }

            // Never load the object here, since that would race the editor's own loader on the same object.
            if (!bCanRender)
            {
                Self->SetRecordState(PackageName, FPackageThumbnail::EState::Failed);
                co_return;
            }

            FRenderRequest Request;
            Request.Package     = PackageName;
            Request.GUID        = GUID;
            Request.Key         = Key;

            {
                FScopeLock Lock(Self->RenderQueueMutex);
                Self->RenderQueue.Add(Move(Request));
            }
            co_return;
        }, this, Package);
    }

    bool CThumbnailManager::StageThumbnail(FThumbnailScene& Scene, CObject* Asset)
    {
        FThumbnailRendererFn* Renderer = Asset != nullptr ? FindRenderer(Asset->GetClass()) : nullptr;
        if (Renderer == nullptr)
        {
            return false;
        }

        Scene.ResetContents();
        (*Renderer)(Scene, Asset);
        return true;
    }

    RHI::FManagedTexture CThumbnailManager::CreateThumbnailTexture(const FPackageThumbnail& Thumbnail, const FString& DebugName)
    {
        const uint32 Width  = Thumbnail.ImageWidth;
        const uint32 Height = Thumbnail.ImageHeight;
        RHI::FManagedTexture Image = RHI::Textures::Create(RHI::FTexture2DDesc
        {
            .Width  = Width,
            .Height = Height,
            .Format = EFormat::RGBA8_UNORM,
            .DebugName = *DebugName,
        });

        // Stored bottom-up; flip back to top-down for display (matches ThumbnailUtils::StoreDownsampledRGBA).
        const uint32 RowBytes = Width * 4u;
        TVector<uint8> Flipped(Thumbnail.ImageData.Num());
        for (uint32 y = 0; y < Height; ++y)
        {
            const uint32 FlippedY = Height - 1 - y;
            Memory::Memcpy(Flipped.GetData() + FlippedY * RowBytes, Thumbnail.ImageData.GetData() + y * RowBytes, RowBytes);
        }
        RHI::Textures::Upload(Image, 0, Flipped.GetData(), Flipped.Num(), Width);
        return Image;
    }

    void CThumbnailManager::UploadAndStore(const FName& Package, const FPackageThumbnail& Source)
    {
        LUMINA_MEMORY_SCOPE("Thumbnails");
        const uint32 Width  = Source.ImageWidth;
        const uint32 Height = Source.ImageHeight;
        if (Width == 0 || Height == 0 || static_cast<size_t>(Source.ImageData.Num()) < (size_t)Width * Height * 4u)
        {
            SetRecordState(Package, FPackageThumbnail::EState::Failed);
            return;
        }

        RHI::FManagedTexture Image = CreateThumbnailTexture(Source, FString("Thumbnail.") + Package.ToString());

        FWriteScopeLock Lock(ThumbnailLock);
        auto It = Thumbnails.Find(Package);
        if (It == nullptr || (*It) == nullptr)
        {
            RHI::Textures::Release(Image);   // record vanished (invalidated) while we uploaded
            return;
        }

        FPackageThumbnail& Dest = (*It)->Thumbnail;
        if (Dest.LoadedImage.IsValid())
        {
            RHI::Textures::Release(Dest.LoadedImage);
        }
        Dest.ImageWidth  = Width;
        Dest.ImageHeight = Height;
        Dest.ImageData.Reset();   // the GPU texture is what displays; drop the CPU copy to save memory
        Dest.LoadedImage = Image;
        Dest.LoadState.store(FPackageThumbnail::EState::Loaded, std::memory_order_release);
    }

    void CThumbnailManager::SetRecordIdentity(const FName& Package, const FGuid& GUID, uint64 Key)
    {
        FWriteScopeLock Lock(ThumbnailLock);
        auto It = Thumbnails.Find(Package);
        if (It != nullptr && (*It))
        {
            (*It)->GUID = GUID;
            (*It)->Key  = Key;
        }
    }

    void CThumbnailManager::SetRecordState(const FName& Package, FPackageThumbnail::EState State)
    {
        FWriteScopeLock Lock(ThumbnailLock);
        auto It = Thumbnails.Find(Package);
        if (It != nullptr && (*It))
        {
            (*It)->Thumbnail.LoadState.store(State, std::memory_order_release);
        }
    }

    void CThumbnailManager::CompleteRequest(const FRenderRequest& Request, bool bCaptured, FPackageThumbnail& Captured)
    {
        if (bCaptured)
        {
            ThumbnailCache::Save(Request.GUID, Request.Key, Captured);
            UploadAndStore(Request.Package, Captured);
        }
        else
        {
            SetRecordState(Request.Package, FPackageThumbnail::EState::Failed);
        }
    }

    template<typename TFn>
    static TFn* FindInClassHierarchy(THashMap<CClass*, TFn>& Map, CClass* AssetClass)
    {
        for (CClass* Klass = AssetClass; Klass != nullptr; Klass = Cast<CClass>(Klass->GetSuperClass()))
        {
            if (auto It = Map.Find(Klass))
            {
                return &(*It);
            }
        }
        return nullptr;
    }

    CThumbnailManager::FThumbnailRendererFn* CThumbnailManager::FindRenderer(CClass* AssetClass)
    {
        return FindInClassHierarchy(ThumbnailRenderers, AssetClass);
    }

    CThumbnailManager::FThumbnailPainterFn* CThumbnailManager::FindPainter(CClass* AssetClass)
    {
        return FindInClassHierarchy(ThumbnailPainters, AssetClass);
    }

    bool CThumbnailManager::CanGenerateFor(CClass* AssetClass)
    {
        return FindPainter(AssetClass) != nullptr || FindRenderer(AssetClass) != nullptr;
    }

    bool CThumbnailManager::RenderThumbnail(CObject* Asset, FPackageThumbnail& Out)
    {
        LUMINA_MEMORY_SCOPE("Thumbnails");
        if (Asset == nullptr)
        {
            return false;
        }

        // Painted first, since a class that can be drawn should never pay for a scene capture.
        if (FThumbnailPainterFn* Painter = FindPainter(Asset->GetClass()))
        {
            return (*Painter)(Asset, ThumbnailUtils::kThumbnailResolution, Out);
        }

        FThumbnailRendererFn* Renderer = FindRenderer(Asset->GetClass());
        if (Renderer == nullptr)
        {
            return false;
        }

        // One preview world is reused, since a scene per thumbnail made browsing a folder feel locked up.
        if (!AcquireScene())
        {
            return false;
        }

        // This path waits on the GPU, so an in-flight browser capture must be collected before the target is reused.
        FlushPendingCapture();

        PersistentScene->ResetContents();
        (*Renderer)(*PersistentScene, Asset);
        return PersistentScene->Capture(Out);
    }

    bool CThumbnailManager::AcquireScene()
    {
        if (PersistentScene == nullptr)
        {
            PersistentScene = MakeUnique<FThumbnailScene>(512);
        }

        PersistentScene->Begin();
        if (PersistentScene->GetWorld() == nullptr)
        {
            PersistentScene    = nullptr;   // failed init, so do not cache a dead scene for every later capture
            ClearPendingRequest();
            return false;
        }
        return true;
    }

    bool CThumbnailManager::BeginThumbnailRender(CObject* Asset)
    {
        FThumbnailRendererFn* Renderer = FindRenderer(Asset->GetClass());
        if (Renderer == nullptr || !AcquireScene())
        {
            return false;
        }

        PersistentScene->ResetContents();
        (*Renderer)(*PersistentScene, Asset);
        return PersistentScene->BeginCapture();
    }

    void CThumbnailManager::FlushPendingCapture()
    {
        if (!bHasPendingRequest)
        {
            return;
        }

        FPackageThumbnail Captured;
        CompleteRequest(PendingRequest, PersistentScene != nullptr && PersistentScene->WaitAndFinishCapture(Captured), Captured);
        ClearPendingRequest();
    }

    void CThumbnailManager::ClearPendingRequest()
    {
        PendingRequest     = FRenderRequest{};
        bHasPendingRequest = false;
    }

    void CThumbnailManager::ProcessRenderQueue(uint32 Budget)
    {
        LUMINA_MEMORY_SCOPE("Thumbnails");
        if (bRegistryDirty.exchange(false, std::memory_order_acquire))
        {
            SweepInvalidatedRecords();
        }

        // Nothing else may start while one is in flight, because the render target it reads is shared.
        if (bHasPendingRequest)
        {
            if (PersistentScene == nullptr || !PersistentScene->HasPendingCapture())
            {
                ClearPendingRequest();   // scene went away underneath it
            }
            else if (!PersistentScene->IsCaptureReady())
            {
                return;                       // still on the GPU, so check again next frame
            }
            else
            {
                FPackageThumbnail Captured;
                CompleteRequest(PendingRequest, PersistentScene->FinishCapture(Captured), Captured);
                ClearPendingRequest();
            }
        }

        TVector<FRenderRequest> Work;
        {
            FScopeLock Lock(RenderQueueMutex);
            swap(Work, RenderQueue);
        }
        if (Work.IsEmpty())
        {
            // Releasing while idle also keeps the scene from outliving the RHI at shutdown.
            constexpr uint32 kSceneIdleFramesBeforeRelease = 240;   // ~4s at 60fps
            if (PersistentScene != nullptr && !PersistentScene->HasPendingCapture()
                && ++SceneIdleFrames >= kSceneIdleFramesBeforeRelease)
            {
                PersistentScene = nullptr;
                SceneIdleFrames = 0;
            }
            return;
        }

        SceneIdleFrames = 0;

        constexpr uint32 kMaxDeferChecks = 900;   // ~15s at 60fps
        constexpr uint32 kLoadsPerFrame  = 1;
        uint32 Rendered = 0;
        uint32 Loaded   = 0;
        TVector<FRenderRequest> Keep;
        Keep.Reserve(Work.Num());

        auto DeferOrDrop = [&](FRenderRequest& Request)
        {
            if (++Request.DeferChecks < kMaxDeferChecks)
            {
                Keep.Add(Move(Request));
            }
            else
            {
                SetRecordState(Request.Package, FPackageThumbnail::EState::Failed);   // gave up -> generic icon
            }
        };

        // Newest first so visible/just-scrolled tiles win.
        for (int32 Index = Work.Num(); Index-- > 0; )
        {
            FRenderRequest& Request = Work[Index];

            // bHasPendingRequest gates as hard as the budget, since only one capture can be in flight.
            if (Rendered >= Budget || bHasPendingRequest)
            {
                Keep.Add(Move(Request));   // budget spent this frame; re-check next frame
                continue;
            }

            CObject* Asset = FindObject<CObject>(Request.GUID);

            // Loaded here on the game thread, where the editor loads too, since a worker load tears objects the editor is loading.
            if (Asset == nullptr && !Request.bLoadAttempted && Loaded < kLoadsPerFrame)
            {
                Request.bLoadAttempted = true;
                Request.Pin = LoadObject<CObject>(Request.GUID);
                ++Loaded;
                Asset = Request.Pin.Get();
                if (Asset == nullptr)
                {
                    SetRecordState(Request.Package, FPackageThumbnail::EState::Failed);
                    continue;
                }
            }
            else if (Asset != nullptr && !Request.Pin)
            {
                Request.Pin = Asset;
            }

            const bool bResident = Asset != nullptr
                && !Asset->HasAnyFlag(OF_NeedsLoad | OF_Loading | OF_NeedsPostLoad | OF_MarkedDestroy);
            if (!bResident)
            {
                DeferOrDrop(Request);   // not loaded yet -> keep watching (bounded)
                continue;
            }

            if (!AreMaterialsReady(Asset))
            {
                DeferOrDrop(Request);
                continue;
            }

            // Painted classes need no world, no GPU and no readback, so they still complete inline.
            if (FThumbnailPainterFn* Painter = FindPainter(Asset->GetClass()))
            {
                FPackageThumbnail Captured;
                CompleteRequest(Request, (*Painter)(Asset, ThumbnailUtils::kThumbnailResolution, Captured), Captured);
                ++Rendered;
                continue;
            }

            // Rendered classes submit here and complete on a later frame.
            if (BeginThumbnailRender(Asset))
            {
                PendingRequest     = Request;
                bHasPendingRequest = true;
                ++Rendered;
            }
            else
            {
                SetRecordState(Request.Package, FPackageThumbnail::EState::Failed);
            }
        }

        if (!Keep.IsEmpty())
        {
            FScopeLock Lock(RenderQueueMutex);   // fresh resolves may have arrived during the scan; keep both
            for (FRenderRequest& R : Keep)
            {
                RenderQueue.Add(Move(R));
            }
        }
    }

    void CThumbnailManager::SweepInvalidatedRecords()
    {
        FWriteScopeLock Lock(ThumbnailLock);
        for (auto It = Thumbnails.begin(); It != Thumbnails.end(); )
        {
            FThumbnailRecord* Record = It->Value.get();
            bool bDrop = (Record == nullptr);

            if (!bDrop)
            {
                const auto State = Record->Thumbnail.LoadState.load(std::memory_order_acquire);
                if (State == FPackageThumbnail::EState::Failed)
                {
                    // The asset may exist now (registry was mid-discovery earlier); let it re-resolve.
                    bDrop = true;
                }
                else if (Record->GUID.IsValid())
                {
                    if (const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByGUID(Record->GUID))
                    {
                        bDrop = ThumbnailKey(*Data) != Record->Key;
                    }
                }
            }

            It = bDrop ? Thumbnails.Remove(It) : std::next(It);
        }
    }

    void CThumbnailManager::InvalidateThumbnail(const FName& Package)
    {
        FWriteScopeLock Lock(ThumbnailLock);
        Thumbnails.Remove(Package);
    }

    void CThumbnailManager::RegisterThumbnailRenderer(CClass* AssetClass, FThumbnailRendererFn Renderer)
    {
        if (AssetClass == nullptr)
        {
            return;
        }
        ThumbnailRenderers.Add(AssetClass, Move(Renderer));
    }

    void CThumbnailManager::RegisterThumbnailPainter(CClass* AssetClass, FThumbnailPainterFn Painter)
    {
        if (AssetClass == nullptr)
        {
            return;
        }
        ThumbnailPainters.Add(AssetClass, Move(Painter));
    }

    bool CThumbnailManager::GenerateThumbnail(CObject* Asset, CPackage* Package)
    {
        if (Asset == nullptr || Package == nullptr)
        {
            return false;
        }

        FPackageThumbnail* Thumbnail = Package->GetPackageThumbnail();
        if (Thumbnail == nullptr)
        {
            return false;
        }

        // Writes into the package's slot so the editor save path still embeds it in the .lasset.
        return RenderThumbnail(Asset, *Thumbnail);
    }

    void CThumbnailManager::OnPackageDestroyed(FName Package)
    {
        FGuid GUID;
        if (const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(*Package))
        {
            GUID = Data->AssetGUID;
        }

        // Every record naming this package goes, whichever spelling its caller used, or its texture outlives the asset.
        {
            FWriteScopeLock Lock(ThumbnailLock);
            for (auto It = Thumbnails.begin(); It != Thumbnails.end(); )
            {
                const FThumbnailRecord* Record = It->Value.get();
                const bool bSameAsset = GUID.IsValid() && Record != nullptr && Record->GUID == GUID;
                if (!bSameAsset && !IsSamePackagePath(FStringView(*It->Key), FStringView(*Package)))
                {
                    ++It;
                    continue;
                }

                if (!GUID.IsValid() && Record != nullptr)
                {
                    GUID = Record->GUID;
                }
                It = Thumbnails.Remove(It);
            }
        }

        // Drop the sidecar too so a deleted asset doesn't leave an orphan (harmless, but keeps the cache tidy).
        if (GUID.IsValid())
        {
            ThumbnailCache::Delete(GUID);
        }
    }
}
