#include "EditorUI.h"

#include "Assets/AssetManager/AssetManager.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Animation/AnimationGraph/AnimationGraph.h"
#include "Assets/AssetTypes/Animation/Montage/AnimationMontage.h"
#include "Assets/AssetTypes/Audio/AudioGraph.h"
#include "Assets/AssetTypes/Audio/AudioStream.h"
#include "Assets/AssetTypes/Curve/CurveAsset.h"
#include "Assets/AssetTypes/DataAsset/DataAsset.h"
#include "Assets/AssetTypes/Font/Font.h"
#include "Assets/AssetTypes/Audio/SoundAttenuation.h"
#include "Assets/AssetTypes/PhysicsMaterial/PhysicsMaterial.h"
#include "Assets/AssetTypes/Animation/BoneSprings/BoneSpringProfile.h"
#include "Assets/AssetTypes/GeometryCollection/GeometryCollection.h"
#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/MaterialFunction/MaterialFunction.h"
#include "Assets/AssetTypes/Material/MaterialInstance.h"
#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Assets/AssetTypes/ParticleSystem/ParticleSystem.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Textures/Texture.h"
#include "Assets/AssetTypes/Material/MaterialParameterCollection.h"
#include "Assets/AssetTypes/DataTable/DataTable.h"
#include "Core/Console/ConsoleVariable.h"
#include "Core/Object/Package/Package.h"
#include "Core/Reflection/PropertyCustomization/PropertyCustomization.h"
#include "HierarchicalTags/HierarchicalTag.h"
#include "Input/Key.h"
#include "Log/Log.h"
#include "LuminaEditor.h"
#include "Physics/PhysicsTypes.h"
#include "Properties/Customizations/CoreTypeCustomization.h"
#include "Properties/Customizations/CodeEditorCustomizations.h"
#include "Properties/Customizations/EntityScriptComponentCustomization.h"
#include "Properties/Customizations/CurveGradientCustomization.h"
#include "Properties/Customizations/CustomPrimitiveDataCustomization.h"
#include "Properties/Customizations/MaterialParametersCustomization.h"
#include "Properties/Customizations/MorphWeightsCustomization.h"
#include "Tools/AssetEditors/ParticleSystemEditor/ParticleParamCustomization.h"
#include "Tools/AssetEditors/ParticleSystemEditor/ParticleParameterCustomization.h"
#include "Properties/Customizations/AssetIdPropertyCustomization.h"
#include "Properties/Customizations/UIDocumentPropertyCustomization.h"
#include "Properties/Customizations/HierarchicalTagPropertyCustomization.h"
#include "Properties/Customizations/DataTableRowHandleCustomization.h"
#include "Properties/Customizations/InputActionCustomization.h"
#include "Renderer/CustomPrimitiveData.h"
#include "Renderer/RenderLayers.h"
#include "Scripting/EntityScript.h"
#include "Tools/AssetEditors/Animation/AnimationEditorTool.h"
#include "Tools/AssetEditors/AnimationGraph/AnimationGraphEditorTool.h"
#include "Tools/AssetEditors/CurveEditor/CurveAssetEditorTool.h"
#include "Tools/AssetEditors/DataAsset/DataAssetEditorTool.h"
#include "Tools/AssetEditors/ImportPreset/ImportPresetEditorTool.h"
#include "Tools/AssetEditors/DataTable/DataTableEditorTool.h"
#include "Tools/AssetEditors/AudioGraph/AudioGraphEditorTool.h"
#include "Tools/AssetEditors/AudioStream/AudioStreamEditorTool.h"
#include "Tools/AssetEditors/AnimationMontage/AnimationMontageEditorTool.h"
#include "Tools/AssetEditors/BlendSpace/BlendSpaceEditorTool.h"
#include "Tools/AssetEditors/PhysicsAsset/PhysicsAssetEditorTool.h"
#include "Tools/AssetEditors/SoundAttenuation/SoundAttenuationEditorTool.h"
#include "Tools/AssetEditors/StateTree/StateTreeEditorTool.h"
#include "Tools/AssetEditors/PhysicsMaterial/PhysicsMaterialEditorTool.h"
#include "Tools/AssetEditors/BoneSpringProfile/BoneSpringProfileEditorTool.h"
#include "Tools/AssetEditors/GeometryCollection/GeometryCollectionEditorTool.h"
#include "Tools/AssetEditors/MaterialEditor/MaterialEditorTool.h"
#include "Tools/AssetEditors/MaterialEditor/MaterialInstanceEditorTool.h"
#include "Tools/AssetEditors/MaterialFunctionEditor/MaterialFunctionEditorTool.h"
#include "Tools/AssetEditors/MeshEditor/MeshEditorTool.h"
#include "Tools/AssetEditors/MeshEditor/SkeletalMeshEditorTool.h"
#include "Tools/AssetEditors/MeshEditor/SkeletonEditorTool.h"
#include "Tools/AssetEditors/ParticleSystemEditor/ParticleSystemEditorTool.h"
#include "Tools/AssetEditors/PrefabEditor/PrefabEditorTool.h"
#include "Tools/AssetEditors/UIDocumentEditor/UIDocumentEditorTool.h"
#include "Tools/AssetEditors/TextureEditor/TextureEditorTool.h"
#include "Tools/AssetEditors/FontEditor/FontEditorTool.h"
#include "Tools/AssetEditors/SpriteSheetEditor/SpriteSheetEditorTool.h"
#include "Tools/Debug/UIInspectorEditorTool.h"
#include "Tools/EditorToolRegistry.h"
#include "Tools/Import/ImportPreset.h"
#include "UI/UIDocumentRef.h"

namespace Lumina
{
    namespace
    {
        template <void (FEditorUI::*Method)()>
        void RunOnEditorUI()
        {
            if (FEditorUI* UI = FEditorUI::Get())
            {
                (UI->*Method)();
            }
        }

        // Leaves every changed package dirty rather than saving, like the impostor bake, so the user decides what to keep.
        void BuildMeshDistanceFieldsCommand()
        {
            const FName StaticMeshClass = CStaticMesh::StaticClass()->GetName();
            const TVector<FAssetDataPtr> Meshes = FAssetRegistry::Get().FindByPredicate([&StaticMeshClass](const FAssetData& Data)
            {
                return Data.AssetClass == StaticMeshClass && FStringView(*Data.Path, Data.Path.Len()).StartsWith("/Game/");
            });

            int32 Built = 0;
            int32 Failed = 0;
            for (const FAssetDataPtr& Data : Meshes)
            {
                CStaticMesh* Mesh = LoadObject<CStaticMesh>(Data->AssetGUID);
                if (Mesh == nullptr || (Mesh->DistanceFieldSettings.bEnabled && Mesh->HasDistanceField()))
                {
                    continue;
                }
                Mesh->DistanceFieldSettings.bEnabled = true;
                Mesh->BuildDistanceField();
                if (!Mesh->HasDistanceField())
                {
                    ++Failed;
                    continue;
                }
                Mesh->MarkPackageDirty();
                ++Built;
            }
            LOG_INFO("Built distance fields for {} of {} static meshes in /Game, {} failed. Save them to keep the fields.", Built, Meshes.Num(), Failed);
        }

        template <typename TCustomization>
        void AddCustomization(FPropertyCustomizationRegistry& Registry, const CField* Type)
        {
            Registry.RegisterPropertyCustomization(Type->GetName(), [] { return TCustomization::MakeInstance(); });
        }
    }

    void FEditorUI::RegisterConsoleCommands()
    {
        FConsoleRegistry& Console = FConsoleRegistry::Get();
        Console.RegisterCommand({ "Impostor.BakeFoliage",
            "Bakes an impostor for every mesh the open world's forests and painted foliage scatter, leaving their packages dirty.", &RunOnEditorUI<&FEditorUI::BakeFoliageImpostors> });
        Console.RegisterCommand({ "Impostor.BakeScene",
            "Bakes an impostor for every foliage mesh and every project static mesh a component in the open world draws, unless the component disallows it, leaving their packages dirty.", &RunOnEditorUI<&FEditorUI::BakeSceneImpostors> });
        Console.RegisterCommand({ "Mesh.BuildDistanceFields",
            "Turns on and builds the distance field of every static mesh in /Game that lacks one, leaving their packages dirty.", &BuildMeshDistanceFieldsCommand });
        Console.RegisterCommand({ "Asset.ResaveAll",
            "Saves every package an older engine wrote back in the current format, skipping those already current.", &RunOnEditorUI<&FEditorUI::ResaveAllAssets> });
        Console.RegisterCommand({ "Asset.Validate",
            "Loads every asset and lists what is wrong with it, including what the project's own validators find.", &RunOnEditorUI<&FEditorUI::ValidateAllAssets> });
        Console.RegisterCommand({ "UI.Inspect",
            "Opens or closes the UI Inspector, which shows the elements, styles, data, events and timings of the pages on screen. With a selector it opens on the first element that matches.",
            [](const FConsoleArgs& Args)
            {
                FEditorUI* UI = FEditorUI::Get();
                if (UI == nullptr)
                {
                    return;
                }
                if (Args.Text.IsEmpty())
                {
                    UI->ToggleTool<FUIInspectorEditorTool>(UI);
                    return;
                }
                // A new tool is only found from the next frame on.
                FUIInspector* Open = UI->GetPageInspector();
                FUIInspector& Inspector = Open ? *Open : UI->CreateTool<FUIInspectorEditorTool>(UI)->GetInspector();
                Inspector.Seek(Args.Text);
            } });
    }

    void FEditorUI::RegisterPropertyCustomizations()
    {
        PropertyCustomizationRegistry = Memory::New<FPropertyCustomizationRegistry>();
        AddCustomization<TVectorPropertyCustomization<2>>(*PropertyCustomizationRegistry, StaticStruct<FVector2>());
        AddCustomization<TVectorPropertyCustomization<3>>(*PropertyCustomizationRegistry, StaticStruct<FVector3>());
        AddCustomization<TVectorPropertyCustomization<4>>(*PropertyCustomizationRegistry, StaticStruct<FVector4>());
        AddCustomization<FRotationPropertyCustomization>(*PropertyCustomizationRegistry, StaticStruct<FQuat>());
        AddCustomization<FEntityScriptComponentCustomization>(*PropertyCustomizationRegistry, SEntityScriptComponent::StaticStruct());
        AddCustomization<FTransformPropertyCustomization>(*PropertyCustomizationRegistry, StaticStruct<FTransform>());
        AddCustomization<FUIDocumentPropertyCustomization>(*PropertyCustomizationRegistry, SUIDocumentRef::StaticStruct());
        AddCustomization<FAssetIdPropertyCustomization>(*PropertyCustomizationRegistry, SAssetId::StaticStruct());
        AddCustomization<FCustomPrimDataPropertyCustomization>(*PropertyCustomizationRegistry, SCustomPrimitiveData::StaticStruct());
        AddCustomization<FMaterialParametersCustomization>(*PropertyCustomizationRegistry, SMaterialParameters::StaticStruct());
        AddCustomization<FMorphWeightsCustomization>(*PropertyCustomizationRegistry, SMorphWeights::StaticStruct());
        AddCustomization<FParticleParameterCustomization>(*PropertyCustomizationRegistry, SParticleParameter::StaticStruct());
        AddCustomization<FParticleParamCustomization>(*PropertyCustomizationRegistry, SParticleParam::StaticStruct());
        AddCustomization<FCurvePropertyCustomization>(*PropertyCustomizationRegistry, SCurve::StaticStruct());
        AddCustomization<FGradientPropertyCustomization>(*PropertyCustomizationRegistry, SGradient::StaticStruct());
        AddCustomization<FKeyPropertyCustomization>(*PropertyCustomizationRegistry, SKey::StaticStruct());
        AddCustomization<FShortcutPropertyCustomization>(*PropertyCustomizationRegistry, SShortcut::StaticStruct());
        AddCustomization<FCodeEditorThemePropertyCustomization>(*PropertyCustomizationRegistry, SCodeEditorTheme::StaticStruct());
        AddCustomization<FRenderLayerMaskPropertyCustomization>(*PropertyCustomizationRegistry, SRenderLayerMask::StaticStruct());
        AddCustomization<FCollisionLayersPropertyCustomization>(*PropertyCustomizationRegistry, StaticEnum<ECollisionProfiles>());
        AddCustomization<FInputActionHandlePropertyCustomization>(*PropertyCustomizationRegistry, SInputActionHandle::StaticStruct());
        AddCustomization<FHierarchicalTagPropertyCustomization>(*PropertyCustomizationRegistry, SHierarchicalTag::StaticStruct());
        AddCustomization<FHierarchicalTagContainerPropertyCustomization>(*PropertyCustomizationRegistry, SHierarchicalTagContainer::StaticStruct());
        AddCustomization<FDataTableRowHandlePropertyCustomization>(*PropertyCustomizationRegistry, SDataTableRowHandle::StaticStruct());
    }

    void FEditorUI::RegisterBuiltinEditorTools()
    {
        FEditorToolRegistry& Registry = FEditorToolRegistry::Get();
        const FName Owner = FEditorToolRegistry::BuiltInOwner();

        // Lookup walks the class hierarchy most-derived first, so an override resolves before its base.
        Registry.RegisterAssetEditor<CParticleSystem,     FParticleSystemEditorTool>(Owner);
        Registry.RegisterAssetEditor<CParticleEmitter,    FParticleSystemEditorTool>(Owner);
        Registry.RegisterAssetEditor<CMaterial,           FMaterialEditorTool>(Owner);
        Registry.RegisterAssetEditor<CMaterialInstance,   FMaterialInstanceEditorTool>(Owner);
        Registry.RegisterAssetEditor<CMaterialFunction,   FMaterialFunctionEditorTool>(Owner);
        Registry.RegisterAssetEditor<CAnimationGraph,     FAnimationGraphEditorTool>(Owner);
        Registry.RegisterAssetEditor<CDataAsset,          FDataAssetEditorTool>(Owner);
        Registry.RegisterAssetEditor<CImportPreset,       FImportPresetEditorTool>(Owner);
        Registry.RegisterAssetEditor<CMaterialParameterCollection, FDataAssetEditorTool>(Owner);
        Registry.RegisterAssetEditor<CDataTable,          FDataTableEditorTool>(Owner);
        Registry.RegisterAssetEditor<CPhysicsMaterial,    FPhysicsMaterialEditorTool>(Owner);
        Registry.RegisterAssetEditor<CBoneSpringProfile, FBoneSpringProfileEditorTool>(Owner);
        Registry.RegisterAssetEditor<CPhysicsAsset,       FPhysicsAssetEditorTool>(Owner);
        Registry.RegisterAssetEditor<CBlendSpace,         FBlendSpaceEditorTool>(Owner);
        Registry.RegisterAssetEditor<CAnimationMontage,   FAnimationMontageEditorTool>(Owner);
        Registry.RegisterAssetEditor<CCurveAsset,         FCurveAssetEditorTool>(Owner);
        Registry.RegisterAssetEditor<CAudioStream,        FAudioStreamEditorTool>(Owner);
        Registry.RegisterAssetEditor<CAudioGraph,         FAudioGraphEditorTool>(Owner);
        Registry.RegisterAssetEditor<CSoundAttenuation,   FSoundAttenuationEditorTool>(Owner);
        Registry.RegisterAssetEditor<CGeometryCollection, FGeometryCollectionEditorTool>(Owner);
        Registry.RegisterAssetEditor<CTexture,            FTextureEditorTool>(Owner);
        Registry.RegisterAssetEditor<CFont,               FFontEditorTool>(Owner);
        Registry.RegisterAssetEditor<CSpriteSheet,        FSpriteSheetEditorTool>(Owner);
        Registry.RegisterAssetEditor<CStaticMesh,         FStaticMeshEditorTool>(Owner);
        Registry.RegisterAssetEditor<CSkeleton,           FSkeletonEditorTool>(Owner);
        Registry.RegisterAssetEditor<CAnimation,          FAnimationEditorTool>(Owner);
        Registry.RegisterAssetEditor<CSkeletalMesh,       FSkeletalMeshEditorTool>(Owner);
        Registry.RegisterAssetEditor<CPrefab,             FPrefabEditorTool>(Owner);
        Registry.RegisterAssetEditor<CStateTree,          FStateTreeEditorTool>(Owner);

        // File editors, keyed by extension (CObject-less, raw content).
        Registry.RegisterFileEditor<FUIDocumentEditorTool>({ ".rml", ".rcss" }, Owner);
    }
}
