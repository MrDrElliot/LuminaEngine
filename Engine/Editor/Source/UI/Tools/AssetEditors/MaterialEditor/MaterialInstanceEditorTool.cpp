#include "MaterialInstanceEditorTool.h"
#include "World/World.h"

#include "Assets/AssetRegistry/AssetData.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/Material/MaterialInstance.h"
#include "Assets/AssetTypes/Textures/Texture.h"
#include "UI/Properties/Customizations/CoreTypeCustomization.h"
#include "Core/Math/Math.h"
#include "Core/Object/Cast.h"
#include "Core/Object/ObjectArray.h"
#include "Core/Math/Math.h"
#include "Paths/Paths.h"
#include "Renderer/RenderManager.h"
#include "Thumbnails/ThumbnailManager.h"
#include "Assets/AssetTypes/Mesh/MeshLibrary.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/ContentBrowserEditorTool.h"
#include "UI/Tools/EditorToolContext.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/EnvironmentComponent.h"
#include "World/Entity/Components/SkyLightComponent.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"

namespace Lumina
{
    static const char* MaterialInstanceParametersName = "Material Parameters";

    FMaterialInstanceEditorTool::FMaterialInstanceEditorTool(IEditorToolContext* Context, CObject* InAsset)
        : FAssetEditorTool(Context, *InAsset->GetName(), InAsset, NewObject<CWorld>().Get())
        , MeshEntity()
        , DirectionalLightEntity()
    {
    }

    void FMaterialInstanceEditorTool::OnInitialize()
    {
        FAssetEditorTool::OnInitialize();

        CreateToolWindow(MaterialInstanceParametersName, [this](bool bFocused)
        {
            DrawParameterEditor(bFocused);
        });

        // Which level the shown value comes from, which is the whole point of a chain.
        ParameterRows.InheritedTooltip = [this](const SMaterialParameter& Param)
        {
            CMaterialInstance* Instance = Cast<CMaterialInstance>(Asset.Get());
            const CMaterialInterface* Source = Instance != nullptr ? FindOverridingAncestor(Instance, Param) : nullptr;
            FString Text = "Inherited from ";
            Text += Source != nullptr ? *Source->GetName() : "the base material's default";
            return Text;
        };
    }

    void FMaterialInstanceEditorTool::SetupWorldForTool()
    {
        FAssetEditorTool::SetupWorldForTool();
        World->GetRenderSettings().bDrawBillboards = false;

        DirectionalLightEntity = World->ConstructEntity("Directional Light");
        World->EmplaceComponent<SDirectionalLightComponent>(DirectionalLightEntity);
        World->EmplaceComponent<SEnvironmentComponent>(DirectionalLightEntity);
        World->EmplaceComponent<SSkyLightComponent>(DirectionalLightEntity);

        MeshEntity = World->ConstructEntity("MeshEntity");
        SStaticMeshComponent& StaticMeshComponent = World->EmplaceComponent<SStaticMeshComponent>(MeshEntity);
        StaticMeshComponent.SetStaticMesh(Meshes::GetPrimitiveMesh(EPrimitiveShape::Sphere));

        const STransformComponent& MeshTransform = World->GetComponent<ECS::Read<STransformComponent>>(MeshEntity);
        EditorCamera.SetOrbitTarget(MeshTransform.GetLocation(), 2.0f);
        EditorCamera.SetMode(EEditorCameraMode::Orbit);

        CMaterialInterface* Material = CastAsserted<CMaterialInterface>(Asset.Get());
        if (Material->GetMaterialType() == EMaterialType::PBR)
        {
            StaticMeshComponent.MaterialOverrides.Add(Material);
            StaticMeshComponent.MarkRenderStateDirty();
        }
        else if (Material->GetMaterialType() == EMaterialType::PostProcess)
        {
            World->GetComponent<SCameraComponent>(EditorEntity).PostProcessMaterials.Add(Material);
        }
    }

    void FMaterialInstanceEditorTool::Update(const FUpdateContext& UpdateContext)
    {
        FAssetEditorTool::Update(UpdateContext);

        if (const CMaterialInstance* Instance = Cast<CMaterialInstance>(Asset.Get()))
        {
            TrackedParent = Instance->Material.Get();
        }
    }

    void FMaterialInstanceEditorTool::OnPostUndoRedo()
    {
        FAssetEditorTool::OnPostUndoRedo();

        CMaterialInstance* Instance = Cast<CMaterialInstance>(Asset.Get());
        if (Instance == nullptr)
        {
            return;
        }

        CMaterialInterface* Restored = Instance->Material.Get();
        if (Restored != TrackedParent.Get())
        {
            Instance->Material = TrackedParent.Get();
            Instance->SetParentMaterial(Restored);
            TrackedParent = Instance->Material.Get();
        }
        else
        {
            Instance->PostPropertyChange(nullptr);
        }
    }

    void FMaterialInstanceEditorTool::SetDebugMesh(EDebugMesh Mesh)
    {
        SStaticMeshComponent& Component = World->GetComponent<SStaticMeshComponent>(MeshEntity);
        switch (Mesh)
        {
        case EDebugMesh::Sphere:    Component.SetStaticMesh(Meshes::GetPrimitiveMesh(EPrimitiveShape::Sphere));   break;
        case EDebugMesh::Cube:      Component.SetStaticMesh(Meshes::GetPrimitiveMesh(EPrimitiveShape::Cube));     break;
        case EDebugMesh::Plane:     Component.SetStaticMesh(Meshes::GetPrimitiveMesh(EPrimitiveShape::Plane));    break;
        case EDebugMesh::Cylinder:  Component.SetStaticMesh(Meshes::GetPrimitiveMesh(EPrimitiveShape::Cylinder)); break;
        case EDebugMesh::Cone:      Component.SetStaticMesh(Meshes::GetPrimitiveMesh(EPrimitiveShape::Cone));     break;
        }
    }

    void FMaterialInstanceEditorTool::DrawViewportOverlayElements(const FUpdateContext& UpdateContext, ImTextureRef ViewportTexture, ImVec2 ViewportSize)
    {
        struct FPreviewMeshEntry
        {
            const char* Label;
            EDebugMesh  Value;
        };
        static const FPreviewMeshEntry Entries[] =
        {
            { "Sphere",   EDebugMesh::Sphere   },
            { "Cube",     EDebugMesh::Cube     },
            { "Plane",    EDebugMesh::Plane    },
            { "Cylinder", EDebugMesh::Cylinder },
            { "Cone",     EDebugMesh::Cone     },
        };

        const auto Selected = Algo::Find(Entries, DebugMesh, &FPreviewMeshEntry::Value);
        const char* PreviewString = Selected != std::end(Entries) ? Selected->Label : "Sphere";

        ImGui::PushItemWidth(95.0f);
        if (ImGui::BeginCombo("##PreviewMesh", PreviewString, ImGuiComboFlags_HeightLarge))
        {
            for (const FPreviewMeshEntry& Entry : Entries)
            {
                if (ImGui::Selectable(Entry.Label, DebugMesh == Entry.Value))
                {
                    DebugMesh = Entry.Value;
                    SetDebugMesh(DebugMesh);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::PopItemWidth();

        ImGui::SameLine();
        EditorCamera.DrawModeSelector();
    }

    void FMaterialInstanceEditorTool::DrawHelpMenu()
    {
        DrawHelpTextRow("What this is",
            "An instance overrides parameters on a parent material, no shader recompile, no graph editing. "
            "If you need new logic, edit the parent Material; if you only need different values, override here.");
        DrawHelpTextRow("Parameters",
            "Each row corresponds to a parameter exposed in the parent material's graph (Constant + ParameterName). "
            "Toggle the Override checkbox to capture an override; clear it to fall back to the parent's value.");
        DrawHelpTextRow("Texture Slots",
            "Drag a texture from the Content Browser onto a slot. The picker filter matches by name, useful for "
            "very large libraries.");
        DrawHelpTextRow("Preview Mesh",
            "Use the Mesh menu to swap between sphere/cube/plane/cylinder/cone for the preview viewport.");
        DrawHelpTextRow("Inheritance",
            "Changing the parent re-imports parameter defaults. Existing overrides are preserved when their "
            "name + type match.");
    }

    CMaterialInterface* FMaterialInstanceEditorTool::FindOverridingAncestor(CMaterialInstance* Instance, const SMaterialParameter& Param) const
    {
        for (CMaterialInterface* Level = Instance->Material.Get(); Level != nullptr; Level = Level->GetParentMaterial())
        {
            CMaterialInstance* AsInstance = Cast<CMaterialInstance>(Level);
            if (AsInstance == nullptr)
            {
                return nullptr;   // reached the root, so the value is its compiled default
            }

            if (AsInstance->IsOverrideEnabled(Param.ParameterName))
            {
                return AsInstance;
            }
        }

        return nullptr;
    }

    void FMaterialInstanceEditorTool::DrawInheritanceSection(CMaterialInstance* Instance)
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Parent");
        ImGui::SameLine(120.0f);

        CMaterialInterface* Parent = Instance->Material.Get();
        FGuid ParentGUID = Parent != nullptr ? Parent->GetGUID() : FGuid();

        ImGui::SetNextItemWidth(-1.0f);
        if (ImGuiX::AssetReferenceCombo("##ParentMaterial", CMaterialInterface::StaticClass(), ParentGUID, LE_ICON_PALETTE))
        {
            CMaterialInterface* NewParent = Cast<CMaterialInterface>(LoadObject<CObject>(ParentGUID));

            // The setter, never the property, since it rejects a cycle and re-registers with the new parent.
            if (Instance->SetParentMaterial(NewParent))
            {
                Asset->GetPackage()->MarkDirty();
            }
            else
            {
                ImGuiX::Notifications::NotifyError("'{0}' cannot be the parent of '{1}'.",
                    NewParent != nullptr ? *NewParent->GetName() : "<none>", *Instance->GetName());
            }
        }

        if (Parent == nullptr)
        {
            return;
        }

        TVector<CMaterialInterface*> Chain;
        for (CMaterialInterface* Level = Instance; Level != nullptr; Level = Level->GetParentMaterial())
        {
            Chain.Add(Level);
        }

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Chain");
        ImGui::SameLine(120.0f);

        // Root first, the order values resolve in, so the chain reads like the override stack.
        for (int32 i = Chain.Num(); i-- > 0; )
        {
            if (Chain[i] == Instance)
            {
                ImGui::TextUnformatted(*Chain[i]->GetName());
            }
            else
            {
                ImGui::TextDisabled("%s", *Chain[i]->GetName());
            }

            if (i > 0)
            {
                ImGui::SameLine(0.0f, 4.0f);
                ImGui::TextDisabled(LE_ICON_CHEVRON_RIGHT);
                ImGui::SameLine(0.0f, 4.0f);
            }
        }

        ImGui::Spacing();
        ImGui::Separator();
    }

    void FMaterialInstanceEditorTool::DrawBrokenParentNotice(CMaterialInstance* Instance, CMaterial* Root)
    {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.20f, 0.13f, 0.13f, 1.0f));
        ImGui::BeginChild("##broken_parent", ImVec2(0, 0),
            ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY, ImGuiWindowFlags_NoScrollbar);

        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.00f, 0.55f, 0.55f, 1.0f));
        ImGui::TextUnformatted(LE_ICON_ALERT " Parent material is not compiled");
        ImGui::PopStyleColor();

        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.00f, 0.80f, 0.80f, 1.0f));
        if (Root == nullptr)
        {
            ImGui::TextWrapped("'%s' does not resolve to a base material, so there is nothing to inherit "
                               "parameters from. Reassign the parent above.", *Instance->GetName());
        }
        else
        {
            ImGui::TextWrapped("'%s' has no usable shaders, so this instance renders nothing and exposes no "
                               "parameters. Open it to see the compile errors, which are marked on the failing "
                               "nodes in its graph.", *Root->GetName());
        }
        ImGui::PopStyleColor();

        if (Root != nullptr && ToolContext != nullptr)
        {
            ImGui::Spacing();
            if (ImGui::SmallButton("Open Parent Material"))
            {
                ToolContext->OpenAssetEditor(Root->GetGUID());
            }
        }

        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    void FMaterialInstanceEditorTool::DrawParameterEditor(bool bFocused)
    {
        CMaterialInstance* Instance = Cast<CMaterialInstance>(Asset.Get());
        if (Instance == nullptr)
        {
            ImGui::TextUnformatted("Asset is not a material instance.");
            return;
        }

        // The asset's own properties (shading model override, etc.).
        PropertyTable.DrawTree();
        ImGui::Spacing();
        ImGui::Separator();

        DrawInheritanceSection(Instance);

        if (!Instance->Material.IsValid())
        {
            ImGui::TextUnformatted("Assign a parent material to edit parameters.");
            return;
        }

        // A failed compile leaves the root not-ready, and everything below it reads as simply empty.
        CMaterial* Root = Instance->GetMaterial();
        if (Root == nullptr || !Root->IsReadyForRender())
        {
            DrawBrokenParentNotice(Instance, Root);
            return;
        }

        ImGui::PushStyleColor(ImGuiCol_Header, 0);
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, 0);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, 0);
        DrawStaticSwitchSection(Instance);
        ImGui::PopStyleColor(3);

        if (Instance->GetMaterialParams().IsEmpty())
        {
            ImGui::TextUnformatted("Parent material exposes no parameters.");
            return;
        }

        ImGui::PushStyleColor(ImGuiCol_Header, 0);
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, 0);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, 0);

        if (ImGui::CollapsingHeader("Parameter Overrides", ImGuiTreeNodeFlags_DefaultOpen))
        {
            auto Find = [Instance](const FName& Name) -> FMaterialParameterRows::FFound
            {
                return { Instance->FindOverride(Name), nullptr };
            };

            // Routed through the instance's setters, which propagate to child instances and upload.
            auto Write = [this, Instance](const SMaterialParameter& Param, const SMaterialParameterOverride& Edited)
            {
                const SMaterialParameterOverride* Current = Instance->FindOverride(Param.ParameterName);
                if (Current == nullptr || Current->bEnabled != Edited.bEnabled)
                {
                    Instance->SetOverrideEnabled(Param.ParameterName, Edited.bEnabled);
                }
                if (Edited.bEnabled)
                {
                    switch (Param.Type)
                    {
                    case EMaterialParameterType::Scalar:  Instance->SetScalarValue(Param.ParameterName, Edited.Scalar); break;
                    case EMaterialParameterType::Vector:  Instance->SetVectorValue(Param.ParameterName, Edited.Vector); break;
                    case EMaterialParameterType::Texture: Instance->SetTextureValue(Param.ParameterName, Edited.Texture.Get()); break;
                    }
                }
                Asset->GetPackage()->MarkDirty();
            };

            ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(4, 8));
            ParameterRows.Draw("MaterialInstanceParamsTable", Instance->Material.Get(), Find, Write);
            ImGui::PopStyleVar();
        }

        ImGui::PopStyleColor(3);
    }

    void FMaterialInstanceEditorTool::DrawStaticSwitchSection(CMaterialInstance* Instance)
    {
        CMaterial* Root = Instance->GetMaterial();
        if (Root == nullptr || Root->StaticSwitches.IsEmpty())
        {
            return;
        }

        if (!ImGui::CollapsingHeader("Static Switches", ImGuiTreeNodeFlags_DefaultOpen))
        {
            return;
        }

        const uint64 Key       = Instance->GetStaticSwitchKey();
        const bool   bCompiled = Root->HasPermutation(Key);

        constexpr ImGuiTableFlags TableFlags =
            ImGuiTableFlags_BordersOuter |
            ImGuiTableFlags_BordersInnerH |
            ImGuiTableFlags_NoBordersInBodyUntilResize |
            ImGuiTableFlags_SizingFixedFit;

        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(4, 8));
        if (ImGui::BeginTable("MaterialInstanceSwitchTable", 3, TableFlags))
        {
            ImGui::TableSetupColumn("##Override", ImGuiTableColumnFlags_WidthFixed, 24);
            ImGui::TableSetupColumn("##Name", ImGuiTableColumnFlags_WidthFixed, 175);
            ImGui::TableSetupColumn("##Editor", ImGuiTableColumnFlags_WidthStretch);

            for (const SMaterialStaticSwitch& Switch : Root->StaticSwitches)
            {
                ImGui::PushID(*Switch.ParameterName);
                ImGui::TableNextRow();

                ImGui::TableNextColumn();
                bool bOverridden = Instance->HasStaticSwitchOverride(Switch.ParameterName);
                if (ImGui::Checkbox("##Override", &bOverridden))
                {
                    if (bOverridden)
                    {
                        Instance->SetStaticSwitchValue(Switch.ParameterName, Instance->GetStaticSwitchValue(Switch.ParameterName));
                    }
                    else
                    {
                        Instance->RemoveStaticSwitchOverride(Switch.ParameterName);
                    }
                    Asset->GetPackage()->MarkDirty();
                }

                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                if (bOverridden)
                {
                    ImGui::TextUnformatted(*Switch.ParameterName);
                }
                else
                {
                    ImGui::TextDisabled("%s", *Switch.ParameterName);
                }

                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::BeginDisabled(!bOverridden);

                bool bValue = Instance->GetStaticSwitchValue(Switch.ParameterName);
                if (ImGui::Checkbox("##Value", &bValue) && bOverridden)
                {
                    Instance->SetStaticSwitchValue(Switch.ParameterName, bValue);
                    Asset->GetPackage()->MarkDirty();
                }

                ImGui::EndDisabled();
                ImGui::PopID();
            }

            ImGui::EndTable();
        }
        ImGui::PopStyleVar();

        // Until the drain builds it, the surface falls back to the master's switch defaults.
        if (!bCompiled)
        {
            ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.25f, 1.0f),
                "Compiling this switch combination; drawing with the base material's switches for now.");
        }

        ImGui::Spacing();
        ImGui::Separator();
    }

    void FMaterialInstanceEditorTool::InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const
    {
        ImGui::DockBuilderRemoveNodeChildNodes(InDockspaceID);

        ImGuiID leftDockID = 0, rightDockID = 0;
        ImGui::DockBuilderSplitNode(InDockspaceID, ImGuiDir_Right, 0.4f, &rightDockID, &leftDockID);

        ImGui::DockBuilderDockWindow(*GetToolWindowName(ViewportWindowName), leftDockID);
        ImGui::DockBuilderDockWindow(*GetToolWindowName(MaterialInstanceParametersName), rightDockID);
    }
}
