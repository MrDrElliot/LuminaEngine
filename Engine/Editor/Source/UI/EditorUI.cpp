#include "EditorUI.h"
#include "World/WorldContext.h"
#include "Containers/Algorithm.h"
#include "Core/Console/ConsoleVariable.h"
#include "Platform/Time/PlatformTime.h"
#include <string>
#include "Core/CoreEditorDelegates.h"
#include "Tools/Screenshot/MovieCapture.h"
#include <cfloat>
#include <cstdlib>
#include "Platform/Filesystem/PlatformFilesystem.h"
#include <imgui.h>
#include <ImGuizmo.h>
#include <imgui_internal.h>
#include <Lumina.h>
#include <string.h>
#include <Assets/AssetRegistry/AssetData.h>
#include "Containers/HashTable.h"
#include "Containers/Vector.h"
#include <Containers/Function.h>
#include <Containers/String.h>
#include <Core/UpdateContext.h>
#include <Core/Assertions/Assert.h>
#include <Core/Engine/Engine.h>
#include <Core/Math/Math.h>
#include <Core/Math/Transform.h>
#include <Core/Object/ObjectArray.h>
#include <Core/Object/ObjectCore.h>
#include <Core/Object/ObjectFlags.h>
#include <Core/Templates/LuminaTemplate.h>
#include <Events/Event.h>
#include <FileSystem/FileSystem.h>
#include <GLFW/glfw3.h>
#include "Core/Math/Math.h"
#include <GUID/GUID.h>
#include <Memory/SmartPtr.h>
#include <Paths/Paths.h>
#include <Platform/GenericPlatform.h>
#include <Renderer/Shader.h>
#include <TaskSystem/ThreadedCallback.h>
#include <Tools/Screenshot/ScreenshotCapture.h>
#include <World/World.h>
#include <World/Entity/Systems/CameraSystem.h>
#include "Config/EngineSettings.h"
#include "Input/Key.h"
#include "Physics/PhysicsTypes.h"
#include "Renderer/RenderLayers.h"
#include "implot.h"
#include "LuminaEditor.h"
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
#include "Assets/AssetEvents.h"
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
#include "Config/Config.h"
#include "Config/GameUserSettings.h"
#include "Config/Scalability.h"
#include "Core/Application/Application.h"
#include "Core/Module/ModuleManager.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Class.h"
#include "Core/Object/Object.h"
#include "Core/Object/ObjectIterator.h"
#include "Core/Object/Package/Package.h"
#include "Core/Progress/SlowTask.h"
#include "Core/Profiler/Profile.h"
#include "Core/Reflection/PropertyCustomization/PropertyCustomization.h"
#include "Input/InputViewport.h"
#include "Memory/Memory.h"
#include "Memory/Memcpy.h"
#include "Platform/CrashReporter.h"
#include "Platform/Process/PlatformProcess.h"
#include "Properties/Customizations/CoreTypeCustomization.h"
#include "Properties/Customizations/CodeEditorCustomizations.h"
#include "Properties/NamePicker.h"
#include "Properties/Customizations/EntityScriptComponentCustomization.h"
#include "Properties/Customizations/CurveGradientCustomization.h"
#include "Properties/Customizations/CustomPrimitiveDataCustomization.h"
#include "Tools/AssetEditors/ParticleSystemEditor/ParticleParamCustomization.h"
#include "Tools/AssetEditors/ParticleSystemEditor/ParticleParameterCustomization.h"
#include "Assets/AssetManager/AssetManager.h"
#include "Properties/Customizations/AssetIdPropertyCustomization.h"
#include "Properties/Customizations/UIDocumentPropertyCustomization.h"
#include "UI/UIDocumentRef.h"
#include "Properties/Customizations/HierarchicalTagPropertyCustomization.h"
#include "Properties/Customizations/DataTableRowHandleCustomization.h"
#include "Properties/Customizations/InputActionCustomization.h"
#include "HierarchicalTags/HierarchicalTag.h"
#include "Scripting/EntityScript.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "Renderer/CustomPrimitiveData.h"
#include "Renderer/RenderManager.h"
#include "Renderer/RHI.h"
#include "Renderer/ShaderCompiler.h"
#include "Renderer/ShaderLibrary.h"
#include "Thumbnails/ThumbnailManager.h"
#include "Tools/ConsoleLogEditorTool.h"
#include "Tools/ContentBrowserEditorTool.h"
#include "Tools/PropertyMatrixTool.h"
#include "Tools/EditorAssetActions.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "Tools/EditorTool.h"
#include "Tools/EditorToolRegistry.h"
#include "Tools/ToolsMenuRegistry.h"
#include "Tools/ProfilerEditorTool.h"
#include "Tools/PluginBrowserEditorTool.h"
#include "Tools/ShadowAtlasEditorTool.h"
#include "Tools/Terminal/TerminalEditorTool.h"
#include "Tools/EditorToolModal.h"
#include "Tools/GamePreviewTool.h"
#include "Tools/WorldEditorTool.h"
#include "World/WorldManager.h"
#include "Tools/Debug/AboutEditorTool.h"
#include "Tools/Debug/AssetRegistryEditorTool.h"
#include "Tools/Debug/ConsoleVariableEditorTool.h"
#include "Tools/Debug/MemoryProfilerEditorTool.h"
#include "Tools/Debug/ScriptDiagnosticsEditorTool.h"
#include "Tools/Debug/TextureHeapEditorTool.h"
#include "Tools/Debug/TextureStreamingEditorTool.h"
#include "Tools/Debug/ObjectBrowserEditorTool.h"
#include "Tools/Debug/ProjectPackagerEditorTool.h"
#include "Tools/Debug/SettingsEditorTool.h"
#include "Settings/EditorSettings.h"
#include "Config/EngineSettings.h"
#include "Tools/AssetEditors/Animation/AnimationEditorTool.h"
#include "Tools/AssetEditors/AnimationGraph/AnimationGraphEditorTool.h"
#include "Tools/AssetEditors/CurveEditor/CurveAssetEditorTool.h"
#include "Assets/AssetTypes/Material/MaterialParameterCollection.h"
#include "Tools/AssetEditors/DataAsset/DataAssetEditorTool.h"
#include "Assets/AssetTypes/DataTable/DataTable.h"
#include "Tools/AssetEditors/DataTable/DataTableEditorTool.h"
#include "Thumbnails/AssetTilePainters.h"
#include "Tools/EditorEntityUtils.h"
#include "Scene/DefaultScene.h"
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
#include "Tools/AssetEditors/RmlUiEditor/RmlUiEditorTool.h"
#include "Tools/CodeWorkspace/CodeWorkspaceTool.h"
#include "UI/CodeEditor/CodeDocument.h"
#include "Tools/AssetEditors/TextureEditor/TextureEditorTool.h"
#include "Tools/AssetEditors/FontEditor/FontEditorTool.h"
#include "Tools/AssetEditors/SpriteSheetEditor/SpriteSheetEditorTool.h"
#include "Tools/UI/ImGui/ImGuiModule.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiRenderer.h"
#include "Tools/UI/ImGui/ImGuiFonts.h"
#include "Tools/UI/ImGui/ImGuiKeyCapture.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "World/Entity/Components/EnvironmentComponent.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/Entity/Components/SkyLightComponent.h"
#include "World/Scene/RenderScene/RenderScene.h"
#include "Log/Log.h"
#include "Containers/StringFormat.h"

namespace Lumina
{
    // Lets one person test multiplayer gameplay, since the extra players then drive themselves like load-test bots.
    static TConsoleVar<bool> CVarPIEClientBots("Net.PIEClientBots", false,
        "Play-in-editor players past the first run as bots instead of reading input.");

    namespace
    {
        constexpr ImVec4 kProjDialogAccentBlue = ImVec4(0.36f, 0.66f, 1.00f, 1.00f);

        void BakeFoliageImpostorsCommand()
        {
            if (Global::GEditorEngine != nullptr)
            {
                static_cast<FEditorUI*>(Global::GEditorEngine->GetDevelopmentToolsUI())->BakeFoliageImpostors();
            }
        }

        void BakeSceneImpostorsCommand()
        {
            if (Global::GEditorEngine != nullptr)
            {
                static_cast<FEditorUI*>(Global::GEditorEngine->GetDevelopmentToolsUI())->BakeSceneImpostors();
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
                if (CPackage* Package = Mesh->GetPackage())
                {
                    Package->MarkDirty();
                }
                ++Built;
            }
            LOG_INFO("Built distance fields for {} of {} static meshes in /Game, {} failed. Save them to keep the fields.", Built, Meshes.Num(), Failed);
        }

        void ResaveAllAssetsCommand()
        {
            if (Global::GEditorEngine != nullptr)
            {
                static_cast<FEditorUI*>(Global::GEditorEngine->GetDevelopmentToolsUI())->ResaveAllAssets();
            }
        }

        /** A button's three states. Hover lightens and press darkens, unlike ImGuiX::ButtonEx. */
        struct FButtonColors
        {
            ImVec4 Normal;
            ImVec4 Hovered;
            ImVec4 Active;
        };

        constexpr FButtonColors kButtonNeutral = {
            ImVec4(0.22f, 0.22f, 0.26f, 1.00f), ImVec4(0.30f, 0.30f, 0.34f, 1.00f), ImVec4(0.18f, 0.18f, 0.20f, 1.00f) };
        constexpr FButtonColors kButtonNeutralDim = {
            ImVec4(0.20f, 0.20f, 0.22f, 1.00f), ImVec4(0.26f, 0.26f, 0.29f, 1.00f), ImVec4(0.16f, 0.16f, 0.18f, 1.00f) };
        constexpr FButtonColors kButtonPrimary = {
            ImVec4(0.20f, 0.50f, 0.95f, 1.00f), ImVec4(0.30f, 0.60f, 1.00f, 1.00f), ImVec4(0.15f, 0.45f, 0.90f, 1.00f) };
        constexpr FButtonColors kButtonDanger = {
            ImVec4(0.52f, 0.20f, 0.21f, 1.00f), ImVec4(0.66f, 0.26f, 0.27f, 1.00f), ImVec4(0.44f, 0.16f, 0.17f, 1.00f) };

        bool SchemeButton(const char* Label, const ImVec2& Size, const FButtonColors& Colors)
        {
            ImGui::PushStyleColor(ImGuiCol_Button,        Colors.Normal);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Colors.Hovered);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive,  Colors.Active);
            const bool bPressed = ImGui::Button(Label, Size);
            ImGui::PopStyleColor(3);
            return bPressed;
        }

        // Small uppercase section label in the section-text color.
        void DrawSectionHeader(const char* Label)
        {
            ImGui::Spacing();
            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::TinyBold);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::SectionHeader());
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 4.0f);
            ImGui::TextUnformatted(Label);
            ImGui::PopStyleColor();
            ImGuiX::Font::PopFont();
            ImGui::Spacing();
        }

        // Returns true on left-click, and sets OutCloseClicked when the trailing close button is hit.
        bool DrawProjectRow(
            const char*     Icon,
            const char*     Title,
            const char*     Subtitle,
            const ImVec4&   Accent,
            bool            bCompact      = false,
            bool            bShowClose    = false,
            bool*           OutCloseClicked = nullptr)
        {
            if (OutCloseClicked)
            {
                *OutCloseClicked = false;
            }

            const float Avail     = ImGui::GetContentRegionAvail().x;
            const float Height    = bCompact ? 30.0f : 50.0f;
            const float CloseW    = bShowClose ? 28.0f : 0.0f;
            const ImVec2 P0       = ImGui::GetCursorScreenPos();
            const ImVec2 P1       = ImVec2(P0.x + Avail, P0.y + Height);

            // Two rows can share a title, so seed the ID scope from the subtitle path as well.
            ImGui::PushID(Title);
            ImGui::PushID(Subtitle ? Subtitle : "");

            // Invisible button covers the full row area (minus the close column).
            ImGui::SetCursorScreenPos(P0);
            const bool bRowClicked = ImGui::InvisibleButton(
                "##row",
                ImVec2(Math::Max(Avail - CloseW, 1.0f), Height));   // floor, InvisibleButton asserts on zero width
            const bool bHovered    = ImGui::IsItemHovered();
            const bool bActive     = ImGui::IsItemActive();

            ImDrawList* DL = ImGui::GetWindowDrawList();
            const ImU32  BgCol = ImGui::ColorConvertFloat4ToU32(
                bActive ? EditorColors::RowBgActive() : (bHovered ? EditorColors::RowBgHovered() : EditorColors::RowBg()));
            DL->AddRectFilled(P0, P1, BgCol, 4.0f);
            DL->AddRectFilled(P0, ImVec2(P0.x + 3.0f, P1.y),
                ImGui::ColorConvertFloat4ToU32(Accent), 4.0f);

            // Icon column.
            const float IconCol  = 30.0f;
            const ImVec2 IconPos = ImVec2(P0.x + 12.0f, P0.y + (Height - ImGui::GetFontSize()) * 0.5f);
            ImGui::SetCursorScreenPos(IconPos);
            ImGui::PushStyleColor(ImGuiCol_Text, Accent);
            ImGui::TextUnformatted(Icon);
            ImGui::PopStyleColor();

            // Title (+ optional subtitle stacked beneath).
            const float TextX = P0.x + 12.0f + IconCol;
            if (bCompact || Subtitle == nullptr || Subtitle[0] == '\0')
            {
                ImGui::SetCursorScreenPos(ImVec2(TextX, P0.y + (Height - ImGui::GetFontSize()) * 0.5f));
                ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextPrimary());
                ImGui::TextUnformatted(Title);
                ImGui::PopStyleColor();
                if (Subtitle && Subtitle[0])
                {
                    ImGui::SameLine(0.0f, 12.0f);
                    ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
                    ImGui::TextUnformatted(Subtitle);
                    ImGui::PopStyleColor();
                }
            }
            else
            {
                ImGui::SetCursorScreenPos(ImVec2(TextX, P0.y + 7.0f));
                ImGuiX::Font::PushFont(ImGuiX::Font::EFont::SmallBold);
                ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextPrimary());
                ImGui::TextUnformatted(Title);
                ImGui::PopStyleColor();
                ImGuiX::Font::PopFont();

                ImGui::SetCursorScreenPos(ImVec2(TextX, P0.y + 27.0f));
                ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Tiny);
                ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
                ImGui::TextUnformatted(Subtitle);
                ImGui::PopStyleColor();
                ImGuiX::Font::PopFont();
            }

            // Trailing × button.
            if (bShowClose)
            {
                const ImVec2 CloseP0 = ImVec2(P1.x - CloseW, P0.y);
                const ImVec2 CloseP1 = ImVec2(P1.x, P1.y);
                ImGui::SetCursorScreenPos(CloseP0);
                const bool bClose = ImGui::InvisibleButton("##close", ImVec2(CloseW, Height));
                const bool bCloseHover = ImGui::IsItemHovered();
                if (bCloseHover)
                {
                    DL->AddRectFilled(CloseP0, CloseP1,
                        ImGui::ColorConvertFloat4ToU32(EditorColors::Danger()), 4.0f);
                }
                ImGui::SetCursorScreenPos(ImVec2(CloseP0.x + 8.0f, CloseP0.y + (Height - ImGui::GetFontSize()) * 0.5f));
                ImGui::PushStyleColor(ImGuiCol_Text,
                    bCloseHover ? EditorColors::TextPrimary() : EditorColors::TextDim());
                ImGui::TextUnformatted(LE_ICON_CLOSE);
                ImGui::PopStyleColor();
                if (OutCloseClicked && bClose)
                {
                    *OutCloseClicked = true;
                }
            }
            
            const ImVec2 NextRow(P0.x, P1.y + 6.0f);
            ImGui::SetCursorScreenPos(NextRow);
            ImGui::Dummy(ImVec2(0.0f, 0.0f));
            ImGui::PopID();
            ImGui::PopID();
            return bRowClicked;
        }

        // Absolute, most-recent-first, deduped and capped, backed by CEditorSettings::RecentProjects.
        constexpr size_t kMaxRecents = 10;

        void PushRecentProject(FStringView LprojPath)
        {
            if (LprojPath.IsEmpty())
            {
                return;
            }
            FString NewEntry(LprojPath);
            auto Recents = GetDefault<CEditorSettings>()->RecentProjects;

            // Drop legacy name-only entries and any prior occurrence of this path.
            
            Recents.RemoveAll([&](const FString& Entry)
            {
                return Entry == LprojPath || Entry.Find(".lproject") == Constants::kIndexNone;
            });

            Recents.Insert(NewEntry, 0);
            if (static_cast<size_t>(Recents.Num()) > kMaxRecents)
            {
                Recents.SetNum(kMaxRecents);
            }
            
            GetMutableDefault<CEditorSettings>()->RecentProjects = Recents;
            Global::GConfig->SaveSettings(CEditorSettings::StaticClass());
        }

        void RemoveRecentProject(const FString& LprojPath)
        {
            auto Recents = GetDefault<CEditorSettings>()->RecentProjects;
            Recents.Remove(LprojPath);
            GetMutableDefault<CEditorSettings>()->RecentProjects = Recents;
            Global::GConfig->SaveSettings(CEditorSettings::StaticClass());
        }

        // Writes the cleaned list back when anything was pruned, keeping menu and dialog in sync.
        TVector<FString> PruneMissingRecents()
        {
            auto Recents = GetDefault<CEditorSettings>()->RecentProjects;
            const int32 Before = Recents.Num();

            Recents.RemoveAll([](const FString& Entry)
            {
                if (Entry.Find(".lproject") == Constants::kIndexNone)
                {
                    return true;
                }
                return !Filesystem::Exists(Entry);
            });

            if (Recents.Num() != Before)
            {
                GetMutableDefault<CEditorSettings>()->RecentProjects = Recents;
                Global::GConfig->SaveSettings(CEditorSettings::StaticClass());
            }
            return Recents;
        }

        // The basename without extension, cheap because it touches no filesystem.
        FString DisplayNameFromLprojPath(const FString& LprojPath)
        {
            const int32 Slash = LprojPath.FindLastOf("/\\");
            const int32 Start  = Slash == Constants::kIndexNone ? 0 : Slash + 1;
            const int32 Dot    = LprojPath.FindLastOf('.');

            const size_t End = (Dot != Constants::kIndexNone && Dot > Start) ? Dot : LprojPath.Len();
            return LprojPath.Mid(Start, IntCastChecked<int32>(End - Start));
        }
    }

    bool FEditorUI::OnShortcutEvent(FEvent& Event)
    {
        if (!Event.IsA<FKeyPressedEvent>())
        {
            return false;
        }

        FKeyPressedEvent& Key = Event.As<FKeyPressedEvent>();
        if (Key.GetKeyCode() == EKey::F1 && Key.IsShiftDown() && !Key.IsRepeat()
            && WorldEditorTool != nullptr && WorldEditorTool->HasSimulatingWorld())
        {
            FInputViewportRegistry& Reg = FInputViewportRegistry::Get();
            Reg.SetGameInputFocused(!Reg.IsGameInputFocused());
            return true;
        }

        if (Key.GetKeyCode() == EKey::F8 && !Key.IsRepeat() && WorldEditorTool != nullptr)
        {
            WorldEditorTool->SetEjectedFromPlay(!WorldEditorTool->IsEjectedFromPlay());
            return true;
        }
        return false;
    }

    bool FEditorUI::OnEvent(FEvent& Event)
    {
        // Consume what ImGui owns so it does not fall through, and pass everything else to tools.
        const bool bIsMouseEvent =
               Event.IsA<FMouseMovedEvent>()
            || Event.IsA<FMouseButtonPressedEvent>()
            || Event.IsA<FMouseButtonReleasedEvent>()
            || Event.IsA<FMouseScrolledEvent>();

        const bool bIsKeyEvent =
               Event.IsA<FKeyPressedEvent>()
            || Event.IsA<FKeyReleasedEvent>()
            || Event.IsA<FCharInputEvent>();

        if (bIsMouseEvent || bIsKeyEvent)
        {
            const ImGuiIO& IO = ImGui::GetIO();
            if (bIsMouseEvent && IO.WantCaptureMouse)
            {
                return true;
            }
            if (bIsKeyEvent && IO.WantCaptureKeyboard)
            {
                return true;
            }
        }

        for (FEditorTool* Tool : EditorTools)
        {
            if (Tool->OnEvent(Event))
            {
                return true;
            }
        }

        return false;
    }

    void FEditorUI::Initialize(const FUpdateContext& UpdateContext)
    {
        // Before any tool exists, so a reinstance during startup still finds this holder.
        FObjectReferenceProviders::Register(this);
        AssetDeletedHandle = FCoreEditorDelegates::OnAssetDeleted.AddMember(this, &FEditorUI::OnAssetDeleted);

        // A prefab save rewrites placed instances, and recording that keeps later undos from replaying stale entities.
        CPrefab::SetLoadedWorldRefreshHook([this](CWorld* World, bool bBegin)
        {
            for (FEditorTool* Tool : EditorTools)
            {
                if (Tool->AsSceneEditor() != nullptr && Tool->GetWorld() == World)
                {
                    bBegin ? Tool->BeginOutsideChange() : Tool->EndOutsideChange("Update Prefab Instances");
                }
            }
        });

        ImGuiContext* Context = Render().GetImGuiRenderer()->GetImGuiContext();
        ImPlotContext* PlotContext = Render().GetImGuiRenderer()->GetImPlotContext();
        // Editor links its own ImGui copy and is linked directly rather than loaded, so no module hook syncs it.
        ImGuiX::AdoptImGuiContext(Context, PlotContext);

        // Plugin DLLs link their own ImGui, so the module manager syncs every plugin that opted in.
        FModuleManager::Get().NotifyImGuiReady(Context, PlotContext);

        // Init ThumbnailManager before world load so engine primitive meshes are in the transient package before deserialization.
        (void)CThumbnailManager::Get();

        FConsoleRegistry::Get().RegisterCommand(FConsoleCommand("Impostor.BakeFoliage",
            "Bakes an impostor for every mesh the open world's forests and painted foliage scatter, leaving their packages dirty.", &BakeFoliageImpostorsCommand));
        FConsoleRegistry::Get().RegisterCommand(FConsoleCommand("Impostor.BakeScene",
            "Bakes an impostor for every foliage mesh and every project static mesh a component in the open world draws, unless the component disallows it, leaving their packages dirty.", &BakeSceneImpostorsCommand));
        FConsoleRegistry::Get().RegisterCommand(FConsoleCommand("Mesh.BuildDistanceFields",
            "Turns on and builds the distance field of every static mesh in /Game that lacks one, leaving their packages dirty.", &BuildMeshDistanceFieldsCommand));
        FConsoleRegistry::Get().RegisterCommand(FConsoleCommand("Asset.ResaveAll",
            "Saves every package an older engine wrote back in the current format, skipping those already current.", &ResaveAllAssetsCommand));

        // Content-browser tiles that draw their own body (curves, etc) instead of a rendered thumbnail.
        AssetTilePainters::RegisterBuiltin();

        // A material block baked while its texture had no valid ResourceID holds the fallback forever.
        AssetDataChangedHandle = AssetEvents::OnAssetDataChanged().AddLambda([](CObject* Changed)
        {
            if (const CTexture* Texture = Cast<CTexture>(Changed))
            {
                const uint32 Refreshed = RefreshMaterialsReferencingTexture(Texture);
                if (Refreshed > 0)
                {
                    LOG_INFO("Refreshed texture bindings on {} material(s) after '{}' changed.",
                             Refreshed, *Texture->GetName());
                }
            }
        });

        // Editor owns input until the user hits Play (the registry flag defaults true so packaged builds work).
        FInputViewportRegistry::Get().SetGameInputFocused(false);

        ShortcutLayer.Owner = this;
        Global::GApp->GetEventProcessor().RegisterEventHandler(&ShortcutLayer, (int32)EInputLayer::EditorShortcuts);

        RegisterBuiltinEditorTools();
        RegisterBuiltinAssetActions();

        NamePicker::RegisterBuiltInSources();

        PropertyCustomizationRegistry = Memory::New<FPropertyCustomizationRegistry>();
        PropertyCustomizationRegistry->RegisterPropertyCustomization(StaticStruct<FVector2>()->GetName(), []
        {
            return FVec2PropertyCustomization::MakeInstance();
        });
        PropertyCustomizationRegistry->RegisterPropertyCustomization(StaticStruct<FVector3>()->GetName(), []
        {
            return FVec3PropertyCustomization::MakeInstance();
        });
        PropertyCustomizationRegistry->RegisterPropertyCustomization(StaticStruct<FVector4>()->GetName(), []
        {
            return FVec4PropertyCustomization::MakeInstance();
        });
        PropertyCustomizationRegistry->RegisterPropertyCustomization(StaticStruct<FQuat>()->GetName(), []
        {
            return FVec3PropertyCustomization::MakeInstance();
        });
        PropertyCustomizationRegistry->RegisterPropertyCustomization(SEntityScriptComponent::StaticStruct()->GetName(), []
        {
            return FEntityScriptComponentCustomization::MakeInstance();
        });
        PropertyCustomizationRegistry->RegisterPropertyCustomization(StaticStruct<FTransform>()->GetName(), []
        {
            return FTransformPropertyCustomization::MakeInstance();
        });

        PropertyCustomizationRegistry->RegisterPropertyCustomization(SUIDocumentRef::StaticStruct()->GetName(), []
        {
           return FUIDocumentPropertyCustomization::MakeInstance();
        });

        PropertyCustomizationRegistry->RegisterPropertyCustomization(SAssetId::StaticStruct()->GetName(), []
        {
            return FAssetIdPropertyCustomization::MakeInstance();
        });
        
        PropertyCustomizationRegistry->RegisterPropertyCustomization(SCustomPrimitiveData::StaticStruct()->GetName(), []
        {
           return FCustomPrimDataPropertyCustomization::MakeInstance();
        });

        PropertyCustomizationRegistry->RegisterPropertyCustomization(SParticleParameter::StaticStruct()->GetName(), []
        {
           return FParticleParameterCustomization::MakeInstance();
        });

        PropertyCustomizationRegistry->RegisterPropertyCustomization(SParticleParam::StaticStruct()->GetName(), []
        {
           return FParticleParamCustomization::MakeInstance();
        });

        PropertyCustomizationRegistry->RegisterPropertyCustomization(SCurve::StaticStruct()->GetName(), []
        {
           return FCurvePropertyCustomization::MakeInstance();
        });

        PropertyCustomizationRegistry->RegisterPropertyCustomization(SGradient::StaticStruct()->GetName(), []
        {
           return FGradientPropertyCustomization::MakeInstance();
        });

        PropertyCustomizationRegistry->RegisterPropertyCustomization(SKey::StaticStruct()->GetName(), []
        {
           return FKeyPropertyCustomization::MakeInstance();
        });

        PropertyCustomizationRegistry->RegisterPropertyCustomization(SShortcut::StaticStruct()->GetName(), []
        {
           return FShortcutPropertyCustomization::MakeInstance();
        });

        PropertyCustomizationRegistry->RegisterPropertyCustomization(SCodeEditorTheme::StaticStruct()->GetName(), []
        {
           return FCodeEditorThemePropertyCustomization::MakeInstance();
        });

        PropertyCustomizationRegistry->RegisterPropertyCustomization(SRenderLayerMask::StaticStruct()->GetName(), []
        {
           return FRenderLayerMaskPropertyCustomization::MakeInstance();
        });

        PropertyCustomizationRegistry->RegisterPropertyCustomization(StaticEnum<ECollisionProfiles>()->GetName(), []
        {
           return FCollisionLayersPropertyCustomization::MakeInstance();
        });

        PropertyCustomizationRegistry->RegisterPropertyCustomization(SInputActionHandle::StaticStruct()->GetName(), []
        {
           return FInputActionHandlePropertyCustomization::MakeInstance();
        });

        PropertyCustomizationRegistry->RegisterPropertyCustomization(SHierarchicalTag::StaticStruct()->GetName(), []
        {
           return FHierarchicalTagPropertyCustomization::MakeInstance();
        });

        PropertyCustomizationRegistry->RegisterPropertyCustomization(SHierarchicalTagContainer::StaticStruct()->GetName(), []
        {
           return FHierarchicalTagContainerPropertyCustomization::MakeInstance();
        });

        PropertyCustomizationRegistry->RegisterPropertyCustomization(SDataTableRowHandle::StaticStruct()->GetName(), []
        {
           return FDataTableRowHandlePropertyCustomization::MakeInstance();
        });

        EditorWindowClass.ClassId                       = ImHashStr("EditorWindowClass");
        EditorWindowClass.DockingAllowUnclassed         = false;
        EditorWindowClass.ViewportFlagsOverrideSet      = ImGuiViewportFlags_NoAutoMerge;
        EditorWindowClass.ViewportFlagsOverrideClear    = ImGuiViewportFlags_NoTaskBarIcon;
        EditorWindowClass.ParentViewportId              = 0; // Top level window
        EditorWindowClass.DockingAlwaysTabBar           = true;

        // Held through a TStrongObjectPtr, since a project load can hand the tool a different world and free this.
        TStrongObjectPtr<CWorld> World = NewObject<CWorld>(nullptr, "Transient World", FGuid::New(), OF_Transient);

        WorldEditorTool = CreateTool<FWorldEditorTool>(this, World.Get());
        RegisterDockedDrawerSettings();
        // They start undocked, living in the bottom status bar instead of a dock split.
        ContentBrowser = CreateDrawerTool<FContentBrowserEditorTool>(LE_ICON_FOLDER, "Content Browser", ImGuiMod_Ctrl | ImGuiKey_Space, this);
        ConsoleLogTool = CreateDrawerTool<FConsoleLogEditorTool>(LE_ICON_CONSOLE_LINE, "Output Log", ImGuiMod_Ctrl | ImGuiKey_J, this);

        // Play shows the player's saved quality, and stopping hands the editor its project values back.
        (void)WorldEditorTool->GetOnPreviewStartRequestedDelegate().AddLambda([this]()
        {
            CreateGameViewportTool();
            CGameUserSettings::Get().ApplyQuality();
        });
        (void)WorldEditorTool->GetOnPreviewStopRequestedDelegate().AddLambda([this]()
        {
            DestroyGameViewportTool();
            Scalability::RestoreProjectValues();
        });

        if (Global::GEditorEngine->GetProjectName().IsEmpty())
        {
            // Falls through to the Open dialog when Editor.StartupProject is also missing or stale.
            const std::string StartupPath = *GetDefault<CEditorSettings>()->StartupProject;
            if (!StartupPath.empty() && StartupPath != "NULL")
            {
                if (Filesystem::Exists(FStringView(StartupPath.c_str(), IntCastChecked<int32>(StartupPath.size()))))
                {
                    Global::GEditorEngine->LoadProject(FStringView(StartupPath.c_str(), IntCastChecked<int32>(StartupPath.size())));
                    OnProjectLoaded();
                }
            }

            if (Global::GEditorEngine->GetProjectName().IsEmpty())
            {
                OpenProjectDialog();
            }
        }
        else
        {
            OnProjectLoaded();
        }

        // The default scene references engine content by path, so it waits until a project load populates the registry.
        if (WorldEditorTool->GetWorld() == World)
        {
            DefaultScene::PopulateWelcomeScene(World.Get());
        }
    }

    void FEditorUI::Deinitialize(const FUpdateContext& UpdateContext)
    {
        // ImGui saves again when its context dies after this, and without the handler that save would drop the docked drawers.
        if (ImGuiIO& IO = ImGui::GetIO(); IO.IniFilename != nullptr)
        {
            ImGui::SaveIniSettingsToDisk(IO.IniFilename);
            IO.IniFilename = nullptr;
        }
        ImGui::RemoveSettingsHandler(DockedDrawersSettingsName);

        StandaloneLauncher.Shutdown();
        FCoreEditorDelegates::OnAssetDeleted.Remove(AssetDeletedHandle);
        FObjectReferenceProviders::Unregister(this);
        CPrefab::SetLoadedWorldRefreshHook({});
        Global::GApp->GetEventProcessor().UnregisterEventHandler(&ShortcutLayer);

        if (AssetDataChangedHandle.IsValid())
        {
            AssetEvents::OnAssetDataChanged().Remove(AssetDataChangedHandle);
            AssetDataChangedHandle = {};
        }

        if (PendingStartupMapHandle.IsValid())
        {
            FAssetRegistry::Get().GetOnAssetRegistryUpdated().Remove(PendingStartupMapHandle);
            PendingStartupMapHandle = {};
        }

        if (SessionRestoreRetryHandle.IsValid())
        {
            FAssetRegistry::Get().GetOnAssetRegistryUpdated().Remove(SessionRestoreRetryHandle);
            SessionRestoreRetryHandle = {};
        }

        // Shutting down is not the user closing their tabs; see bTearingDownTools.
        bTearingDownTools = true;
        ModalManager.Dismiss();

        AddPendingTools();
        ToolsPendingDestroy.Reset();

        while (!EditorTools.IsEmpty())
        {
            // Pops internally.
            DestroyTool(UpdateContext, EditorTools[0]);
        }

        WorldEditorTool = nullptr;
        ConsoleLogTool = nullptr;
        ImGui::SetCurrentContext(nullptr);
    }

    void FEditorUI::OnStartFrame(const FUpdateContext& UpdateContext)
    {
        LUMINA_PROFILE_SCOPE();
        ImGuizmo::BeginFrame();

        if (bImGuiTakesNextEscape)
        {
            ImGuiX::ConsumeKeyPress(ImGuiKey_Escape);
        }

        SyncImGuiInputFlags();

        auto TitleBarMenuContents = [this, &UpdateContext] ()
        {
            DrawTitleBarMenu(UpdateContext);
        };

        // The right-hand region was a hard-coded 230px, so a wider frame time silently clipped the text.
        UpdateTitleBarStats(UpdateContext);

        auto TitleBarInfoContents = [this] ()
        {
            DrawTitleBarInfoStats(TitleStats);
        };

        // The menu takes whatever the info section and window controls leave, so the window bounds it.
        TitleBar.Draw(TitleBarMenuContents, TitleBarInfoContents, TitleStats.Width);

        // Reserve the bottom status bar before the dockspace reads the viewport work area.
        DrawStatusBar(UpdateContext);

        // Renamed so pre-footer-drawer layouts are orphaned and rebuilt with the world editor filling it.
        const ImGuiID DockspaceID = ImGui::GetID("EditorDockSpaceV2");
        MainDockspaceID = DockspaceID;

        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        ImGui::SetNextWindowViewport(viewport->ID);

        // Without NoDocking this window can become the drag PAYLOAD and imgui asserts docking it into itself.
        constexpr ImGuiWindowFlags WindowFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse
        | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus
        | ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoDocking;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::Begin("EditorDockSpaceWindow", nullptr, WindowFlags);
        
        ImGui::PopStyleVar(3);
        {
            if (!ImGui::DockBuilderGetNode(DockspaceID))
            {
                ImGui::DockBuilderAddNode(DockspaceID, ImGuiDockNodeFlags_DockSpace);
                ImGui::DockBuilderSetNodeSize(DockspaceID, ImGui::GetContentRegionAvail());
                ImGui::DockBuilderFinish(DockspaceID);

                // The Content Browser and Output Log default to footer drawers rather than a permanent bottom split.
                ImGui::DockBuilderDockWindow(*WorldEditorTool->GetToolName(), DockspaceID);
            }

            // Resolved before DockSpace() consumes the node, and used by SubmitToolMainWindow later this frame.
            if (PendingBottomDockTool != nullptr)
            {
                PendingBottomDockTool->DesiredDockID = GetOrCreateBottomDockID(PendingBottomDockHeightFrac);
                PendingBottomDockTool = nullptr;
            }

            // Create the actual dock space
            ImGui::PushStyleVar(ImGuiStyleVar_TabRounding, 0);
            ImGui::DockSpace(DockspaceID, viewport->WorkSize, 0, &EditorWindowClass);
            ImGui::PopStyleVar();
        }
        
        
        ImGui::End();

        // Raised on the first live UI frame, since boot is pre-UI and a modal cannot show there.
        static bool bStartupNoticesShown = false;
        if (!bStartupNoticesShown)
        {
            bStartupNoticesShown = true;
#if defined(LE_DEBUG)
            LOG_WARN("Running a DEBUG build. Performance is greatly reduced; use Development for normal work.");
            ImGuiX::Notifications::NotifyWarning("Debug build: performance is greatly reduced. Build in Development for normal editing and play.");
#endif
        }

        // Global routing yields to a focused window that routes or owns the key, such as the terminal.
        if (ImGui::Shortcut(ImGuiKey_F5, ImGuiInputFlags_RouteGlobal))
        {
            CMaterial::CreateDefaultMaterial();
        }

        const bool bCaptureFinal = ImGui::Shortcut(ImGuiKey_F9, ImGuiInputFlags_RouteGlobal);
        const bool bCaptureHDR   = ImGui::Shortcut(ImGuiMod_Shift | ImGuiKey_F9, ImGuiInputFlags_RouteGlobal);
        if (bCaptureFinal || bCaptureHDR)
        {
            Screenshot::CaptureActiveWorld(bCaptureHDR ? Screenshot::ECaptureSource::SceneHDR : Screenshot::ECaptureSource::FinalLDR);
        }

        // Ctrl+P is quick-open now, and never had a handler anyway, so Tracy sits on F7 with the other tools.
        if (ImGui::Shortcut(ImGuiKey_F7, ImGuiInputFlags_RouteGlobal))
        {
            LaunchTracyProfiler();
        }

        if (!FocusTargetWindowName.IsEmpty())
        {
            // An unresolvable target only drops the focus request; returning here dropped the whole UI frame.
            ImGuiWindow* Window = ImGui::FindWindowByName(*FocusTargetWindowName);
            if (Window != nullptr && Window->DockNode != nullptr && Window->DockNode->TabBar != nullptr)
            {
                ImGuiID TabID = 0;
                for (int i = 0; i < Window->DockNode->TabBar->Tabs.size(); ++i)
                {
                    ImGuiTabItem* pTab = &Window->DockNode->TabBar->Tabs[i];
                    if (pTab->Window->ID == Window->ID)
                    {
                        TabID = pTab->ID;
                        break;
                    }
                }

                if (TabID != 0)
                {
                    Window->DockNode->TabBar->NextSelectedTabId = TabID;
                    ImGui::SetWindowFocus(*FocusTargetWindowName);
                }
            }

            FocusTargetWindowName.Reset();
        }

        if (!PendingFloat.WindowName.IsEmpty())
        {
            ImGuiWindow* Window = ImGui::FindWindowByName(*PendingFloat.WindowName);
            ImGuiDockNode* Root = (Window != nullptr && Window->DockNode != nullptr) ? ImGui::DockNodeGetRootNode(Window->DockNode) : nullptr;
            if (Window == nullptr)
            {
                PendingFloat = {};
            }
            else if (Root != nullptr && !Root->IsDockSpace())
            {
                // An always-tab-bar window floats in a node of its own, and the node owns the placement.
                ImGui::DockBuilderSetNodePos(Root->ID, ImVec2(PendingFloat.Position.x, PendingFloat.Position.y));
                ImGui::DockBuilderSetNodeSize(Root->ID, ImVec2(PendingFloat.Size.x, PendingFloat.Size.y));
                PendingFloat = {};
            }
            else if (Root != nullptr && !PendingFloat.bUndockQueued)
            {
                // The undock lands in the next NewFrame, so the placement waits a frame for it.
                ImGui::DockContextQueueUndockWindow(ImGui::GetCurrentContext(), Window);
                PendingFloat.bUndockQueued = true;
            }
            else if (Root != nullptr)
            {
                PendingFloat = {};
            }
            else
            {
                ImGui::SetWindowPos(Window, ImVec2(PendingFloat.Position.x, PendingFloat.Position.y), ImGuiCond_Always);
                ImGui::SetWindowSize(Window, ImVec2(PendingFloat.Size.x, PendingFloat.Size.y), ImGuiCond_Always);
                PendingFloat = {};
            }
        }
        
        if (bShowDearImGuiDemoWindow)
        {
            ImGui::ShowDemoWindow(&bShowDearImGuiDemoWindow);
        }

        if (bShowImGuiStyleEditor)
        {
            ImGui::ShowStyleEditor();
        }

        if (bShowImPlotDemoWindow)
        {
            ImPlot::ShowDemoWindow(&bShowImPlotDemoWindow);
        }

        if (PendingQuitFrames > 0 && --PendingQuitFrames == 0)
        {
            FApplication::RequestExit();
        }

        if (Global::GEngine->IsCloseRequested() && !bQuitWithoutPrompt)
        {
            if (!bVerifyingDirtyPackages)
            {
                bVerifyingDirtyPackages = true;
                VerifyDirtyPackages();
            }

            // Cancel re-arms the guard through FApplication::CancelExit in VerifyDirtyPackages's callback.
            if (ModalManager.HasModal())
            {
                Global::GEngine->SetEngineReadyToClose(false);
            }
        }
        
        FEditorTool* ToolToClose = nullptr;

        for (FEditorTool* Tool : EditorTools)
        {
            // Cleared up front, so a tool that skips DrawToolContents this frame never keeps last frame's focus.
            Tool->bIsActiveTool = false;

            // An undocked drawer tool renders in the footer, but still ticks so its per-frame logic runs.
            if (FFooterDrawer* Drawer = FindDrawerForTool(Tool); Drawer != nullptr && !Drawer->bDocked)
            {
                Tool->Update(UpdateContext);
                continue;
            }

            if (!SubmitToolMainWindow(UpdateContext, Tool, DockspaceID))
            {
                ToolToClose = Tool;
            }
        }

        for (FEditorTool* Tool : EditorTools)
        {
            if (Tool == ToolToClose)
            {
                continue;
            }

            if (FFooterDrawer* Drawer = FindDrawerForTool(Tool); Drawer != nullptr && !Drawer->bDocked)
            {
                continue;
            }

            // Every panel draws off the asset, so a tool whose asset was destroyed closes instead.
            if (Tool->HasLostAsset())
            {
                ToolsPendingDestroy.Enqueue(Tool);
                continue;
            }

            DrawToolContents(UpdateContext, Tool);
        }

        // A docked drawer tool closed via its tab returns to drawer mode instead of being destroyed.
        if (ToolToClose)
        {
            if (FFooterDrawer* Drawer = FindDrawerForTool(ToolToClose); Drawer != nullptr)
            {
                SetDrawerDocked(*Drawer, false);
                ToolToClose = nullptr;
            }
        }

        
        if (ToolToClose)
        {
            PromptCloseTools({ ToolToClose });
        }

        while (!ToolsPendingDestroy.IsEmpty())
        {
            FEditorTool* Tool = ToolsPendingDestroy.Peek();
            ToolsPendingDestroy.Pop();

            // Deleting an asset queues its tool and the lost-asset check can queue it again the same frame.
            if (Algo::Find(EditorTools, Tool) == EditorTools.end())
            {
                continue;
            }

            DestroyTool(UpdateContext, Tool);
        }

        AddPendingTools();

        DrawFooterDrawer(UpdateContext);

        ModalManager.DrawDialogue();

        // FEditorModalManager rejects CreateDialogue while a modal is active, so chains defer a frame.
        if (PendingDialogAction && !ModalManager.HasModal())
        {
            TFunction<void()> Action = std::move(PendingDialogAction);
            PendingDialogAction = nullptr;
            Action();
        }

        // A standalone launch waiting on its build finishes here, on the thread that may spawn it.
        StandaloneLauncher.Tick();

        // The registry has to be populated before a GUID resolves, and focus wants a live ImGui frame.
        if (bSessionRestorePending)
        {
            bSessionRestorePending = false;
            RestoreSessionTabs();
        }

        // Save All is global, unlike Ctrl+S, so handling it per-tool would fire it once per open tool.
        if (ImGui::GetIO().KeyCtrl && ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_S, false))
        {
            SaveAllDirtyPackages();
        }

        // Gated on no active text input, and the code workspace takes Ctrl+P for its own quick open while focused.
        const bool bCodeFocused = LastActiveTool != nullptr && LastActiveTool->GetUniqueTypeID() == FCodeWorkspaceTool::s_toolTypeID;
        if (ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift && !ImGui::GetIO().WantTextInput && !bCodeFocused
            && ImGui::IsKeyPressed(ImGuiKey_P, false))
        {
            OpenAssetSearchModal();
        }

        // Rebindable in Editor Settings, and the code workspace runs its own reload binding while it has focus.
        if (!bCodeFocused && ImGuiX::IsShortcutPressed(GetDefault<CEditorSettings>()->ReloadScriptsHotkey, 0, ImGuiInputFlags_RouteGlobal))
        {
            DotNet::RequestScriptReload();
        }

        // A small budget avoids a hitch while cold thumbnails fill in a few per frame.
        CThumbnailManager::Get().ProcessRenderQueue();

        MaterialCompiles.Tick();
        ParticleCompiles.Tick();
        ImpostorBaker.Tick();
    }

    void FEditorUI::BakeFoliageImpostors()
    {
        if (WorldEditorTool != nullptr && WorldEditorTool->GetWorld() != nullptr)
        {
            ImpostorBaker.EnqueueFoliage(*WorldEditorTool->GetWorld());
        }
    }

    void FEditorUI::BakeSceneImpostors()
    {
        if (WorldEditorTool != nullptr && WorldEditorTool->GetWorld() != nullptr)
        {
            ImpostorBaker.EnqueueFoliage(*WorldEditorTool->GetWorld());
            ImpostorBaker.EnqueueStaticMeshes(*WorldEditorTool->GetWorld());
        }
    }

    void FEditorUI::OnEndFrame(const FUpdateContext& UpdateContext)
    {
        LUMINA_PROFILE_SCOPE();

        MovieCapture::Tick();

        for (FEditorTool* Tool : EditorTools)
        {
            Tool->EndFrame();
        }

        bImGuiTakesNextEscape = ImGuiX::WillImGuiTakeEscape();
    }
    
    double FEditorUI::GetToolWorldUpdateInterval(const CWorld* ToolWorld, bool bFocused) const
    {
        // Focused means the last tool with a world, since a material's node graph edits still want a live preview.
        if (bFocused || ToolWorld == nullptr)
        {
            return 0.0;
        }

        // A Game or Simulation world is PIE, and throttling it would stutter the thing being played.
        if (ToolWorld->GetWorldType() != EWorldType::Editor)
        {
            return 0.0;
        }

        const int32 BackgroundFPS = GetDefault<CEditorSettings>()->MaxBackgroundFPS;
        if (BackgroundFPS <= 0)
        {
            return 0.0;
        }

        return 1.0 / (double)BackgroundFPS;
    }

    void FEditorUI::DestroyTool(const FUpdateContext& UpdateContext, FEditorTool* Tool)
    {
        const int32 ToolIndex = EditorTools.Find(Tool);
        ASSERT(ToolIndex != Constants::kIndexNone);

        EditorTools.RemoveAt(ToolIndex);

        // Closing a tab is as much a session change as opening one, and is written through the same way.
        ForgetSessionTab(Tool);

        const auto AssetItr = Algo::FindIf(ActiveAssetTools, [Tool](const auto& Pair) { return Pair.Value == Tool; });
        if (AssetItr != ActiveAssetTools.end())
        {
            ActiveAssetTools.Remove(AssetItr);
        }

        const auto FileItr = Algo::FindIf(ActiveFileTools, [Tool](const auto& Pair) { return Pair.Value == Tool; });
        if (FileItr != ActiveFileTools.end())
        {
            ActiveFileTools.Remove(FileItr);
        }

        // Keep extra-player preview bookkeeping consistent when a preview tab is closed directly.
        const int32 PreviewIndex = ExtraGamePreviews.IndexOfByPredicate([Tool](const auto& Preview) { return Preview.Tool == Tool; });
        if (PreviewIndex != Constants::kIndexNone)
        {
            ExtraGamePreviews.RemoveAt(PreviewIndex);
        }

        // Nothing else drops this, so a closed tool would leave Ctrl+S calling OnSave on freed memory.
        if (Tool == LastActiveTool)
        {
            LastActiveTool = nullptr;
        }
        if (Tool == LastActiveWorldTool)
        {
            LastActiveWorldTool = nullptr;
        }

        Tool->Deinitialize(UpdateContext);
        Memory::Delete(Tool);
    }

    void FEditorUI::AddPendingTools()
    {
        FEditorTool* NewTool = nullptr;
        while (ToolsPendingAdd.Dequeue(NewTool))
        {
            EditorTools.Add(NewTool);
        }
    }

    void FEditorUI::PushModal(const FString& Title, ImVec2 Size, TMoveOnlyFunction<bool()> DrawFunction)
    {
        ModalManager.CreateDialogue(Title, Size, Move(DrawFunction));
    }

    bool FEditorUI::ConfirmWritable(TVector<FString> VirtualPaths, TMoveOnlyFunction<void()> Then, bool bThenSaves)
    {
        TVector<FString> ReadOnly;
        for (FString& Path : VirtualPaths)
        {
            if (VFS::IsReadOnlyOnDisk(FStringView(*Path, Path.Len())))
            {
                ReadOnly.Add(Move(Path));
            }
        }
        if (ReadOnly.IsEmpty())
        {
            return true;
        }

        ModalManager.CreateDialogue("Read-Only Files", ImVec2(620, 340),
            [ReadOnly = Move(ReadOnly), Then = Move(Then), bSaves = bThenSaves]() mutable -> bool
        {
            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::MediumBold);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::AccentAlt());
            ImGui::TextUnformatted(LE_ICON_LOCK "  Read-only on disk");
            ImGui::PopStyleColor();
            ImGuiX::Font::PopFont();

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
            ImGui::TextWrapped("%s", bSaves
                ? "These files are read-only on disk, so they cannot be saved. Make them writable to save, or cancel to leave them as they are."
                : "These files are read-only on disk, so they cannot be changed, renamed, moved or deleted. Make them writable first, or cancel to leave them as they are.");
            ImGui::PopStyleColor();

            ImGui::Spacing();
            const float BtnH = 34.0f;
            const float ListH = ImGui::GetContentRegionAvail().y - BtnH - ImGui::GetStyle().ItemSpacing.y * 2.0f;
            if (ImGui::BeginChild("##ReadOnlyFiles", ImVec2(0.0f, Math::Max(ListH, 40.0f)), ImGuiChildFlags_Borders))
            {
                for (const FString& Path : ReadOnly)
                {
                    ImGui::TextUnformatted(*Path);
                }
            }
            ImGui::EndChild();

            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
            const float Gap  = 8.0f;
            const float BtnW = (ImGui::GetContentRegionAvail().x - Gap) * 0.5f;

            bool bShouldClose = false;
            if (SchemeButton("Cancel", ImVec2(BtnW, BtnH), kButtonNeutral))
            {
                bShouldClose = true;
            }
            ImGui::SameLine(0.0f, Gap);
            if (SchemeButton(bSaves ? LE_ICON_LOCK_OPEN_VARIANT "  Make Writable and Save" : LE_ICON_LOCK_OPEN_VARIANT "  Make Writable", ImVec2(BtnW, BtnH), kButtonDanger))
            {
                for (const FString& Path : ReadOnly)
                {
                    if (!VFS::MakeWritable(FStringView(*Path, Path.Len())))
                    {
                        ImGuiX::Notifications::NotifyError("Could not make \"{0}\" writable.", *Path);
                    }
                }
                // Saving can open tools and modals of its own, which must not happen inside this popup.
                if (Then)
                {
                    MainThread::Enqueue(Move(Then));
                }
                bShouldClose = true;
            }
            ImGui::PopStyleVar();
            return bShouldClose;
        });
        return false;
    }

    namespace
    {
        // Resolve devenv.exe for a VS major-version range via vswhere; canonical Microsoft recipe.
        FString FindDevEnv(const char* VersionRange)
        {
            const char* VsWhereCandidates[] =
            {
                R"(C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe)",
                R"(C:\Program Files\Microsoft Visual Studio\Installer\vswhere.exe)",
            };

            for (const char* Candidate : VsWhereCandidates)
            {
                if (!Filesystem::Exists(Candidate))
                {
                    continue;
                }

                FString Args = "-latest -products * -version \"";
                Args += VersionRange;
                Args += "\" -property productPath -nologo";

                FString FirstLine;
                const int ExitCode = Platform::RunProcessAndWaitCapture(
                    UTF8_TO_TCHAR(Candidate), UTF8_TO_TCHAR(*Args), nullptr,
                    [&FirstLine](FStringView Line)
                    {
                        if (FirstLine.IsEmpty() && !Line.IsEmpty())
                        {
                            FirstLine = FStringView(Line.GetData(), Line.Len());
                        }
                    });

                if (ExitCode == 0 && !FirstLine.IsEmpty())
                {
                    return FirstLine;
                }
            }
            return FString();
        }

        FString FindVSCode()
        {
            TVector<FString> Candidates;
            const FString LocalAppData = Platform::GetEnvVariable("LOCALAPPDATA");
            if (!LocalAppData.IsEmpty())
            {
                Candidates.Emplace(LocalAppData + R"(\Programs\Microsoft VS Code\Code.exe)");
            }
            Candidates.Emplace(R"(C:\Program Files\Microsoft VS Code\Code.exe)");

            for (const FString& Candidate : Candidates)
            {
                if (Filesystem::Exists(Candidate))
                {
                    return Candidate;
                }
            }
            return FString();
        }

        FString FindRider()
        {
            // JetBrains Toolbox shim first, then classic installs (versioned folders) under Program Files.
            const FString LocalAppData = Platform::GetEnvVariable("LOCALAPPDATA");
            if (!LocalAppData.IsEmpty())
            {
                FString Toolbox = LocalAppData + R"(\Programs\Rider\bin\rider64.exe)";
                if (Filesystem::Exists(Toolbox))
                {
                    return Toolbox;
                }
            }

            FString Best;
            Filesystem::IterateDirectory(R"(C:\Program Files\JetBrains)", [&Best](const Filesystem::FDirectoryEntry& Entry)
            {
                if (!Entry.IsDirectory() || !Entry.Name.StartsWith("JetBrains Rider"))
                {
                    return;
                }

                FString Exe(Entry.FullPath.GetData(), Entry.FullPath.Len());
                Exe.Append("/bin/rider64.exe");

                if (Filesystem::Exists(Exe) && (Best.IsEmpty() || Best.CompareIgnoreCase(Exe) < 0))
                {
                    Best = Move(Exe);
                }
            });
            return Best;
        }

        enum class ECodeEditorKind : uint8
        {
            Generic,
            VisualStudio,
            VSCode,
            Rider,
        };

        // A custom path can still be one of the known editors, and each takes a line number its own way.
        ECodeEditorKind CodeEditorKindFromExe(const FString& Exe)
        {
            FString Lower = Exe;
            for (char& Char : Lower)
            {
                Char = (char)tolower((unsigned char)Char);
            }

            if (Lower.Find("devenv") != Constants::kIndexNone)
            {
                return ECodeEditorKind::VisualStudio;
            }
            if (Lower.Find("rider") != Constants::kIndexNone)
            {
                return ECodeEditorKind::Rider;
            }
            if (Lower.Find("code.exe") != Constants::kIndexNone || Lower.Find("code.cmd") != Constants::kIndexNone)
            {
                return ECodeEditorKind::VSCode;
            }
            return ECodeEditorKind::Generic;
        }

        FString MakeCodeEditorParams(ECodeEditorKind Kind, const FString& NativeFile, int32 Line)
        {
            const FString Quoted = "\"" + NativeFile + "\"";
            const FString LineText = Format("{}", Line);

            switch (Kind)
            {
            // /Edit reuses a running Visual Studio instance instead of spawning a new one.
            case ECodeEditorKind::VisualStudio:
                return Line > 0 ? FString("/Edit ") + Quoted + " /Command \"Edit.GoTo " + LineText + "\"" : FString("/Edit ") + Quoted;
            case ECodeEditorKind::VSCode:
                return Line > 0 ? FString("-r --goto \"") + NativeFile + ":" + LineText + "\"" : FString("-r ") + Quoted;
            case ECodeEditorKind::Rider:
                return Line > 0 ? FString("--line ") + LineText + " " + Quoted : Quoted;
            case ECodeEditorKind::Generic:
                break;
            }
            return Quoted;
        }
    }

    void FEditorUI::OpenScriptInExternalEditor(FStringView ScriptPath, int32 Line)
    {
        const FString File(ScriptPath.GetData(), ScriptPath.Len());
        const CScriptEditorSettings* Settings = GetDefault<CScriptEditorSettings>();

        FString Exe;
        if (!Settings->CustomEditorPath.IsEmpty())
        {
            Exe = Settings->CustomEditorPath;
        }
        else
        {
            // An empty result is not cached, so an editor installed mid-session is still found.
            auto Probe = [](FString& Cached, auto&& Find) -> const FString&
            {
                if (Cached.IsEmpty())
                {
                    Cached = Find();
                }
                return Cached;
            };

            switch (Settings->ScriptEditor)
            {
            case EScriptEditor::VisualStudio2022: Exe = Probe(VisualStudio2022Exe, [] { return FindDevEnv("[17.0,18.0)"); }); break;
            case EScriptEditor::VisualStudio2026: Exe = Probe(VisualStudio2026Exe, [] { return FindDevEnv("[18.0,19.0)"); }); break;
            case EScriptEditor::VSCode:           Exe = Probe(VSCodeExe, FindVSCode); break;
            case EScriptEditor::Rider:            Exe = Probe(RiderExe, FindRider); break;
            case EScriptEditor::SystemDefault:    break;
            case EScriptEditor::BuiltIn:          break;
            }
        }

        if (!Exe.IsEmpty() && Filesystem::Exists(Exe))
        {
            FString NativeFile = File;
        #if defined(LE_PLATFORM_WINDOWS)
            Algo::Replace(NativeFile, '/', '\\');
        #endif

            const FString Params = MakeCodeEditorParams(CodeEditorKindFromExe(Exe), NativeFile, Line);

            FString ExeQuoted = "\"";
            ExeQuoted += Exe;
            ExeQuoted += "\"";

            if (Platform::LaunchProcess(UTF8_TO_TCHAR(*ExeQuoted), UTF8_TO_TCHAR(*Params)) == 0)
            {
                return;
            }
            LOG_WARN("Failed to launch script editor '{}'; falling back to the OS file association.", *Exe);
        }
        else if (Settings->ScriptEditor != EScriptEditor::SystemDefault || !Settings->CustomEditorPath.IsEmpty())
        {
            LOG_WARN("Configured script editor was not found; falling back to the OS file association.");
        }

        Platform::LaunchURL(UTF8_TO_TCHAR(*File));
    }

    void FEditorUI::OpenScriptEditor(FStringView ScriptPath)
    {
        const CScriptEditorSettings* Settings = GetDefault<CScriptEditorSettings>();
        if (Settings->ScriptEditor == EScriptEditor::BuiltIn && Settings->CustomEditorPath.IsEmpty())
        {
            const FFixedString VirtualPath = VFS::ResolveToVirtualPath(ScriptPath);
            if (!VirtualPath.IsEmpty())
            {
                OpenFileEditor(FStringView(*VirtualPath, VirtualPath.Len()));
                return;
            }
        }
        OpenScriptInExternalEditor(ScriptPath, 0);
    }

    FEditorTool* FEditorUI::FindFileEditor(FStringView VirtualPath) const
    {
        const auto Found = ActiveFileTools.Find(FString(VirtualPath));
        return Found != nullptr ? (*Found) : nullptr;
    }

    namespace
    {
        constexpr const char* GSessionAssetPrefix = "asset:";
        constexpr const char* GSessionFilePrefix  = "file:";
        constexpr const char* GSessionCodeWorkspace = "tool:code";

        bool SessionKeyHasPrefix(const FString& Key, const char* Prefix)
        {
            return Key.Find(Prefix) == 0;
        }

        // The menu label after its icon glyph, which is what a caller can type.
        FStringView ToolPanelName(FStringView Label)
        {
            const int32 Space = Label.Find(" ");
            return Space == Constants::kIndexNone ? Label : Label.Mid(Space + 1);
        }

        constexpr FEditorUI::FToolPanel GDebugToolPanels[] =
        {
            FEditorUI::MakeToolPanel<FAssetRegistryEditorTool>(LE_ICON_DATABASE " Asset Registry"),
            FEditorUI::MakeToolPanel<FProfilerEditorTool>(LE_ICON_CHART_BAR " Profiler"),
            FEditorUI::MakeToolPanel<FShadowAtlasEditorTool>(LE_ICON_GRID " Shadow Atlas"),
            FEditorUI::MakeToolPanel<FTextureHeapEditorTool>(LE_ICON_IMAGE_ALBUM " Texture Heap"),
            FEditorUI::MakeToolPanel<FTextureStreamingEditorTool>(LE_ICON_SWAP_VERTICAL " Texture Streaming"),
            FEditorUI::MakeToolPanel<FMemoryProfilerEditorTool>(LE_ICON_MEMORY " Memory"),
            FEditorUI::MakeToolPanel<FScriptDiagnosticsEditorTool>(LE_ICON_LANGUAGE_CSHARP " C# Diagnostics"),
            FEditorUI::MakeToolPanel<FObjectBrowserEditorTool>(LE_ICON_LIST_BOX " Object Browser"),
            FEditorUI::MakeToolPanel<FConsoleVariableEditorTool>(LE_ICON_TUNE " Console Variables"),
            FEditorUI::MakeToolPanel<FPluginBrowserEditorTool>(LE_ICON_PUZZLE " Plugin Browser"),
        };

        constexpr FEditorUI::FToolPanel GSettingsPanel = FEditorUI::MakeToolPanel<FSettingsEditorTool>(LE_ICON_COG " Settings");
        constexpr FEditorUI::FToolPanel GPackagerPanel = FEditorUI::MakeToolPanel<FProjectPackagerEditorTool>(LE_ICON_PACKAGE_VARIANT " Package Project...");
        constexpr FEditorUI::FToolPanel GTerminalPanel = FEditorUI::MakeToolPanel<FTerminalEditorTool>(LE_ICON_CONSOLE_LINE " Terminal");
        constexpr FEditorUI::FToolPanel GAboutPanel    = FEditorUI::MakeToolPanel<FAboutEditorTool>(LE_ICON_CIRCLE " About Lumina");

        // The menu panels that sit outside the debug list, so a name lookup reaches every window the menus toggle.
        constexpr const FEditorUI::FToolPanel* GMenuPanels[] = { &GSettingsPanel, &GPackagerPanel, &GTerminalPanel, &GAboutPanel };

        constexpr FStringView GCodeWorkspaceName = "Code";

        // One window the Tools or File menu can toggle, whichever mechanism it uses.
        struct FToolChoice
        {
            FStringView            Name;
            const FEditorUI::FToolPanel* Panel = nullptr;
            const FToolsMenuEntry* Entry = nullptr;
            bool                   bCode = false;
        };

        TVector<FToolChoice> GatherToolChoices()
        {
            TVector<FToolChoice> Choices;
            for (const FEditorUI::FToolPanel* Panel : GMenuPanels)
            {
                Choices.Add({ ToolPanelName(Panel->Label), Panel, nullptr, false });
            }
            Choices.Add({ GCodeWorkspaceName, nullptr, nullptr, true });
            for (const FEditorUI::FToolPanel& Panel : GDebugToolPanels)
            {
                Choices.Add({ ToolPanelName(Panel.Label), &Panel, nullptr, false });
            }
            for (const FToolsMenuEntry& Entry : FToolsMenuRegistry::Get().GetEntries())
            {
                Choices.Add({ ToolPanelName(Entry.Label), nullptr, &Entry, false });
            }
            return Choices;
        }
    }

    void FEditorUI::RecordSessionTab(FEditorTool* Tool, FString Key)
    {
        if (Tool == nullptr || Key.IsEmpty())
        {
            return;
        }

        // Tracked even when the entry already exists, so closing a RESTORED tab still finds its key.
        ToolSessionKeys.Add(Tool, Key);

        CEditorSessionSettings* Settings = GetMutableDefault<CEditorSessionSettings>();
        if (Settings == nullptr)
        {
            return;
        }

        // Already listed means the restore is replaying, and saving would rewrite the file mid-read.
        if (Algo::Contains(Settings->OpenTabs, Key))
        {
            return;
        }

        Settings->OpenTabs.Add(Move(Key));
        Global::GConfig->SaveSettings(CEditorSessionSettings::StaticClass());
    }

    void FEditorUI::ForgetSessionTab(FEditorTool* Tool)
    {
        // Teardown closes every tool, which is what emptied the list on every clean shutdown.
        if (bTearingDownTools)
        {
            return;
        }

        auto KeyItr = ToolSessionKeys.Find(Tool);
        if (KeyItr == nullptr)
        {
            return;
        }

        const FString Key = (*KeyItr);
        ToolSessionKeys.Remove(Tool);

        CEditorSessionSettings* Settings = GetMutableDefault<CEditorSessionSettings>();
        if (Settings == nullptr)
        {
            return;
        }

        const int32 TabIndex = Settings->OpenTabs.Find(Key);
        if (TabIndex == Constants::kIndexNone)
        {
            return;
        }

        // Ordered erase, not swap-and-pop, since the order of this list is the whole point.
        Settings->OpenTabs.RemoveAt(TabIndex);
        Global::GConfig->SaveSettings(CEditorSessionSettings::StaticClass());
    }

    void FEditorUI::RestoreSessionTabs()
    {
        const CEditorSessionSettings* Settings = GetDefault<CEditorSessionSettings>();
        if (Settings == nullptr || !Settings->bRestoreOpenTabs || Settings->OpenTabs.IsEmpty())
        {
            return;
        }

        // A copy, since opening a tab writes back into the live list.
        const TVector<FString> Tabs = Settings->OpenTabs;

        // The retry below is another pass over the same list, skipping whatever an earlier pass restored.
        int32 NumUnscanned = 0;

        TVector<FString> Survivors;
        Survivors.Reserve(Tabs.Num());

        for (const FString& Tab : Tabs)
        {
            // The retry fires on every registry change, so an import was enough to steal focus mid-click.
            if (RestoredSessionTabs.Contains(Tab))
            {
                Survivors.Add(Tab);
                continue;
            }

            if (SessionKeyHasPrefix(Tab, GSessionAssetPrefix))
            {
                const FString GuidText = Tab.Mid(static_cast<int32>(strlen(GSessionAssetPrefix)));
                const TOptional<FGuid> Guid = FGuid::TryParse(FStringView(*GuidText, GuidText.Len()));
                if (!Guid.IsSet())
                {
                    continue;   // unparseable, so drop it
                }

                // Only a miss AFTER the registry has assets counts as gone, or a cold start loses tabs silently.
                const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByGUID(*Guid);
                if (Data == nullptr)
                {
                    Survivors.Add(Tab);
                    ++NumUnscanned;
                    continue;
                }

                if (Data->IsClassMissing())
                {
                    continue;   // its type was removed, so it can never open again
                }

                Survivors.Add(Tab);
                RestoredSessionTabs.Add(Tab);
                OpenAssetEditor(*Guid);
            }
            else if (Tab == GSessionCodeWorkspace)
            {
                Survivors.Add(Tab);
                RestoredSessionTabs.Add(Tab);
                OpenCodeWorkspace();
            }
            else if (SessionKeyHasPrefix(Tab, GSessionFilePrefix))
            {
                const FString Path = Tab.Mid(static_cast<int32>(strlen(GSessionFilePrefix)));
                if (!VFS::Exists(FStringView(*Path, Path.Len())))
                {
                    continue;   // the file is genuinely gone, so drop it
                }

                // The workspace keeps its own list of files, so this tab becomes one of them.
                if (FCodeWorkspaceTool::Handles(FStringView(*Path, Path.Len())))
                {
                    OpenFileEditor(FStringView(*Path, Path.Len()));
                    continue;
                }

                Survivors.Add(Tab);
                RestoredSessionTabs.Add(Tab);
                OpenFileEditor(FStringView(*Path, Path.Len()));
            }
        }

        if (Survivors.Num() != Tabs.Num())
        {
            LOG_INFO("Editor session: dropped {} tab(s) that no longer resolve.", Tabs.Num() - Survivors.Num());

            CEditorSessionSettings* MutableSettings = GetMutableDefault<CEditorSessionSettings>();
            MutableSettings->OpenTabs = Move(Survivors);
            Global::GConfig->SaveSettings(CEditorSessionSettings::StaticClass());
        }

        // The registry scan is asynchronous, so retry on each update until every tab resolves, then unhook.
        if (NumUnscanned > 0)
        {
            if (!SessionRestoreRetryHandle.IsValid())
            {
                SessionRestoreRetryHandle = FAssetRegistry::Get().GetOnAssetRegistryUpdated().AddLambda([this]
                {
                    RestoreSessionTabs();
                });
            }
        }
        else if (SessionRestoreRetryHandle.IsValid())
        {
            FAssetRegistry::Get().GetOnAssetRegistryUpdated().Remove(SessionRestoreRetryHandle);
            SessionRestoreRetryHandle = {};
        }
    }

    FEditorTool* FEditorUI::FinalizeNewTool(FEditorTool* Tool)
    {
        if (Tool != nullptr)
        {
            Tool->Initialize();
            ToolsPendingAdd.Enqueue(Tool);
        }

        return Tool;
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
        Registry.RegisterFileEditor<FRmlUiEditorTool>({ ".rml", ".rcss" }, Owner);
    }

    FEditorTool* FEditorUI::FindAssetEditor(CObject* Asset) const
    {
        if (Asset == nullptr)
        {
            return nullptr;
        }

        const auto Itr = ActiveAssetTools.Find(Asset);
        return Itr != nullptr ? (*Itr) : nullptr;
    }

    void FEditorUI::ForEachTab(const TFunction<void(const FTabInfo&)>& Functor) const
    {
        for (FEditorTool* Tool : EditorTools)
        {
            if (Tool == nullptr)
            {
                continue;
            }

            FTabInfo Info;
            Info.Name      = FString(*Tool->GetToolName());
            Info.bUnsaved  = Tool->IsUnsavedDocument();
            Info.bFocused  = Tool == LastActiveTool;
            Info.bClosable = CanCloseTool(Tool);

            // The window name carries an icon glyph, so the id after ### is what a caller can retype.
            const int32 Hash = Info.Name.Find("###");
            Info.Id = Hash == Constants::kIndexNone ? Info.Name : Info.Name.Mid(Hash + 3);

            for (const auto& [Asset, OpenTool] : ActiveAssetTools)
            {
                if (OpenTool == Tool && Asset != nullptr)
                {
                    Info.AssetGuid = FString(*Asset->GetGUID().ToString());
                    break;
                }
            }

            Functor(Info);
        }
    }

    FEditorTool* FEditorUI::FindTab(FStringView Name, FString& OutError) const
    {
        FEditorTool* Partial = nullptr;
        int32 PartialCount = 0;

        for (FEditorTool* Tool : EditorTools)
        {
            if (Tool == nullptr)
            {
                continue;
            }

            const FStringView Full(*Tool->GetToolName());
            const int32 Hash = Full.Find("###");
            const FStringView Id = Hash == Constants::kIndexNone ? FStringView() : Full.Mid(Hash + 3);

            if (Full == Name || (!Id.IsEmpty() && Id == Name))
            {
                return Tool;
            }

            if (CodeText::FindIgnoreCase(Full, Name, 0) >= 0)
            {
                Partial = Tool;
                ++PartialCount;
            }
        }

        if (PartialCount == 1)
        {
            return Partial;
        }

        OutError = PartialCount == 0
            ? Lumina::Format("No tab is named '{}'.", Name)
            : Lumina::Format("'{}' matches {} tabs; use the id from the tab list.", Name, PartialCount);
        return nullptr;
    }

    bool FEditorUI::FocusTab(FStringView Name, FString& OutError)
    {
        FEditorTool* Tool = FindTab(Name, OutError);
        if (Tool == nullptr)
        {
            return false;
        }

        // An undocked drawer has no window to focus, so it slides open instead.
        if (FFooterDrawer* Drawer = FindDrawerForTool(Tool))
        {
            ShowDrawer(*Drawer);
            return true;
        }

        FocusTargetWindowName = FString(*Tool->GetToolName());
        return true;
    }

    bool FEditorUI::FloatTab(FStringView Name, const FVector2& ScreenPosition, const FVector2& Size, FString& OutError)
    {
        FEditorTool* Tool = FindTab(Name, OutError);
        if (Tool == nullptr)
        {
            return false;
        }

        PendingFloat = FFloatRequest{ FString(*Tool->GetToolName()), ScreenPosition, Size };
        return true;
    }

    bool FEditorUI::CloseTab(FStringView Name, bool bDiscardUnsaved, FString& OutError)
    {
        FEditorTool* Tool = FindTab(Name, OutError);
        if (Tool == nullptr)
        {
            return false;
        }

        if (!CanCloseTool(Tool))
        {
            OutError = Lumina::Format("'{}' cannot be closed.", Name);
            return false;
        }

        if (Tool->IsUnsavedDocument())
        {
            if (!bDiscardUnsaved)
            {
                OutError = Lumina::Format("'{}' has unsaved changes. Save it, or pass bDiscardUnsaved.", Name);
                return false;
            }
            Tool->DiscardUnsavedEdits();
        }

        RequestCloseTool(Tool);
        return true;
    }

    void FEditorUI::DrawToolMenuItem(const FToolPanel& Panel)
    {
        FEditorTool* Existing = FindToolByTypeID(Panel.TypeID);
        if (!ImGui::MenuItem(Panel.Label, nullptr, Existing != nullptr))
        {
            return;
        }

        if (Existing != nullptr)
        {
            ToolsPendingDestroy.Enqueue(Existing);
        }
        else
        {
            Panel.Create(*this);
        }
    }

    bool FEditorUI::IsToolPanelOpen(const FToolPanel& Panel) const
    {
        return FindToolByTypeID(Panel.TypeID) != nullptr;
    }

    static bool IsToolChoiceOpen(const FEditorUI& UI, const FToolChoice& Choice)
    {
        if (Choice.Entry != nullptr)
        {
            return Choice.Entry->IsActive && Choice.Entry->IsActive();
        }
        return Choice.bCode ? UI.IsToolActive<FCodeWorkspaceTool>() : UI.IsToolPanelOpen(*Choice.Panel);
    }

    void FEditorUI::ForEachToolPanel(TFunctionRef<void(FStringView, bool)> Visit) const
    {
        for (const FToolChoice& Choice : GatherToolChoices())
        {
            Visit(Choice.Name, IsToolChoiceOpen(*this, Choice));
        }
    }

    // An exact name wins, else the one panel whose name contains it.
    static bool ResolveToolChoice(const TVector<FToolChoice>& Choices, FStringView Name, const FToolChoice*& OutMatch, FString& OutError)
    {
        OutMatch = nullptr;
        int32 PartialCount = 0;
        for (const FToolChoice& Choice : Choices)
        {
            if (EqualsIgnoreCase(Choice.Name, Name))
            {
                OutMatch = &Choice;
                return true;
            }
            if (CodeText::FindIgnoreCase(Choice.Name, Name, 0) >= 0)
            {
                OutMatch = &Choice;
                ++PartialCount;
            }
        }

        if (PartialCount == 1)
        {
            return true;
        }

        FString Names;
        for (const FToolChoice& Choice : Choices)
        {
            Names.Append(Lumina::Format("{}{}", Names.IsEmpty() ? "" : ", ", Choice.Name));
        }
        OutError = Lumina::Format("{} '{}'. Tools are {}.", PartialCount == 0 ? "No tool is named" : "Several tools match", Name, Names);
        OutMatch = nullptr;
        return false;
    }

    bool FEditorUI::OpenToolPanel(FStringView Name, FString& OutError)
    {
        const TVector<FToolChoice> Choices = GatherToolChoices();
        const FToolChoice* Match = nullptr;
        if (!ResolveToolChoice(Choices, Name, Match, OutError))
        {
            return false;
        }

        if (Match->Entry != nullptr)
        {
            if (!IsToolChoiceOpen(*this, *Match) && Match->Entry->OnToggle)
            {
                Match->Entry->OnToggle();
            }
            return true;
        }

        if (Match->bCode)
        {
            OpenCodeWorkspace();
            return true;
        }

        if (Match->Panel == &GPackagerPanel && Paths::IsInstalledBuild())
        {
            OutError = "Packaging a game needs a source build of the engine.";
            return false;
        }

        FEditorTool* Tool = FindToolByTypeID(Match->Panel->TypeID);
        if (Tool == nullptr)
        {
            Tool = Match->Panel->Create(*this);
        }
        FocusTargetWindowName = *Tool->GetToolName();
        return true;
    }

    bool FEditorUI::CloseToolPanel(FStringView Name, FString& OutError)
    {
        const TVector<FToolChoice> Choices = GatherToolChoices();
        const FToolChoice* Match = nullptr;
        if (!ResolveToolChoice(Choices, Name, Match, OutError))
        {
            return false;
        }

        if (!IsToolChoiceOpen(*this, *Match))
        {
            return true;
        }

        if (Match->Entry != nullptr)
        {
            if (Match->Entry->OnToggle)
            {
                Match->Entry->OnToggle();
            }
            return true;
        }

        // The workspace may hold unsaved files, so it goes through the same prompt the menu uses.
        FEditorTool* Tool = Match->bCode ? static_cast<FEditorTool*>(FindTool<FCodeWorkspaceTool>()) : FindToolByTypeID(Match->Panel->TypeID);
        if (Match->bCode)
        {
            PromptCloseTools({ Tool });
        }
        else
        {
            ToolsPendingDestroy.Enqueue(Tool);
        }
        return true;
    }

    void FEditorUI::OpenAssetEditor(const FGuid& AssetGUID)
    {
        if (const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByGUID(AssetGUID); Data != nullptr && Data->IsClassMissing())
        {
            ImGuiX::Notifications::NotifyWarning("'{0}' cannot be opened because its type '{1}' no longer exists.", *Data->AssetName, *Data->AssetClass);
            return;
        }

        // Fans the whole Hard and Owned closure across workers instead of an inline depth-first walk.
        CObject* Asset = CPackage::LoadAssetGraph(AssetGUID);

        if (Asset == nullptr)
        {
            return;
        }
        
        auto Itr = ActiveAssetTools.Find(Asset);
        if (Itr != nullptr)
        {
            const char* Name = *(*Itr)->GetToolName();
            ImGui::SetWindowFocus(Name);
            return;
        }

        // GetWorld() is the transient PIE duplicate, so comparing it would never match the asset on disk.
        CWorld* PIESourceWorld = WorldEditorTool->GetPIESourceWorld();
        const CWorld* EditedWorld = (PIESourceWorld != nullptr) ? PIESourceWorld : WorldEditorTool->GetWorld();

        if (EditedWorld == Asset)
        {
            const char* Name = *WorldEditorTool->GetToolName();
            ImGui::SetWindowFocus(Name);
            return;
        }

        // Worlds retarget the singleton WorldEditorTool, which is why they stay outside the registry.
        if (Asset->IsA<CWorld>())
        {
            // Switching worlds mid-session kills PIE, which is destructive enough to confirm first.
            if (WorldEditorTool->HasSimulatingWorld())
            {
                PromptOpenWorldDuringPlay(AssetGUID, Asset->GetName().ToString());
                return;
            }

            if (WorldEditorTool->IsUnsavedDocument())
            {
                PromptSaveBeforeOpeningWorld(AssetGUID, Asset->GetName().ToString());
                return;
            }

            WorldEditorTool->OpenWorld(Cast<CWorld>(Asset));
            return;
        }

        // FinalizeNewTool puts it into EditorTools, which is what DestroyTool later frees.
        FEditorToolPtr CreatedTool = FEditorToolRegistry::Get().CreateAssetEditor(this, Asset);

        if (FEditorTool* NewTool = FinalizeNewTool(CreatedTool.Release()))
        {
            ActiveAssetTools.Add(Asset, NewTool);
            RecordSessionTab(NewTool, FString(GSessionAssetPrefix) + AssetGUID.ToString());
        }
    }

    void FEditorUI::PromptOpenWorldDuringPlay(const FGuid& AssetGUID, const FString& WorldName)
    {
        // The tool's own world is the transient PIE duplicate, whose dirty flag says nothing about edits.
        const CWorld* SourceWorld = WorldEditorTool->GetPIESourceWorld();

        const bool bSourceDirty = SourceWorld != nullptr
            && SourceWorld->GetPackage() != nullptr
            && SourceWorld->GetPackage()->IsDirty();

        const FString CurrentName = (SourceWorld != nullptr) ? SourceWorld->GetName().ToString() : FString("the current world");

        ModalManager.CreateDialogue("Stop Play In Editor?", ImVec2(560, 280),
            [this, AssetGUID, WorldName, CurrentName, bSourceDirty]() -> bool
        {
            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::MediumBold);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::AccentAlt());
            ImGui::TextUnformatted(LE_ICON_ALERT_CIRCLE_OUTLINE "  Stop Play In Editor?");
            ImGui::PopStyleColor();
            ImGuiX::Font::PopFont();

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
            ImGui::TextWrapped("A play session is running in '%s'. Opening '%s' will stop it.",
                *CurrentName, *WorldName);
            ImGui::PopStyleColor();

            if (bSourceDirty)
            {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::Danger());
                ImGui::TextWrapped(LE_ICON_ALERT "  '%s' has unsaved changes. Cancel and save it first if you want to keep them.",
                    *CurrentName);
                ImGui::PopStyleColor();
            }

            const float BtnH = 34.0f;
            const float Remaining = ImGui::GetContentRegionAvail().y - BtnH;
            if (Remaining > 0.0f)
            {
                ImGui::Dummy(ImVec2(0.0f, Remaining));
            }

            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);

            const float Gap  = 8.0f;
            const float BtnW = (ImGui::GetContentRegionAvail().x - Gap) * 0.5f;

            bool bShouldClose = false;

            if (SchemeButton("Cancel", ImVec2(BtnW, BtnH), kButtonNeutral))
            {
                bShouldClose = true;
            }

            ImGui::SameLine(0.0f, Gap);

            if (SchemeButton(LE_ICON_STOP "  Stop && Open", ImVec2(BtnW, BtnH), kButtonDanger))
            {
                OpenWorldDeferred(AssetGUID);
                bShouldClose = true;
            }

            ImGui::PopStyleVar();

            return bShouldClose;
        });
    }

    void FEditorUI::PromptSaveBeforeOpeningWorld(const FGuid& AssetGUID, const FString& WorldName)
    {
        const FString CurrentName = WorldEditorTool->GetWorld()->GetName().ToString();

        ModalManager.CreateDialogue("Save Changes?", ImVec2(480, 170), [this, AssetGUID, WorldName, CurrentName]() -> bool
        {
            ImGui::TextWrapped("'%s' has unsaved changes. Save them before opening '%s'?", *CurrentName, *WorldName);

            const char* SaveLabel    = "Save";
            const char* DiscardLabel = "Don't Save";
            const char* CancelLabel  = "Cancel";

            constexpr float MinButtonWidth = 96.0f;
            const float Gap      = ImGui::GetStyle().ItemSpacing.x;
            const float SaveW    = ImGuiX::ButtonWidth(SaveLabel, MinButtonWidth);
            const float DiscardW = ImGuiX::ButtonWidth(DiscardLabel, MinButtonWidth);
            const float CancelW  = ImGuiX::ButtonWidth(CancelLabel, MinButtonWidth);

            const float Remaining = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing();
            if (Remaining > 0.0f)
            {
                ImGui::Dummy(ImVec2(0.0f, Remaining));
            }
            ImGuiX::AlignRight(SaveW + DiscardW + CancelW + Gap * 2.0f);

            if (ImGuiX::ToneButton(SaveLabel, ImGuiX::EButtonTone::Primary, ImVec2(SaveW, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Enter, false))
            {
                if (SaveToolBeforeClose(WorldEditorTool))
                {
                    OpenWorldDeferred(AssetGUID);
                }
                else
                {
                    ImGuiX::Notifications::NotifyError("'{0}' could not be saved, so it stays open.", *CurrentName);
                }
                return true;
            }

            ImGui::SameLine(0.0f, Gap);
            if (ImGuiX::ToneButton(DiscardLabel, ImGuiX::EButtonTone::Danger, ImVec2(DiscardW, 0.0f)))
            {
                OpenWorldDeferred(AssetGUID);
                return true;
            }

            ImGui::SameLine(0.0f, Gap);
            return ImGui::Button(CancelLabel, ImVec2(CancelW, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        });
    }

    void FEditorUI::OpenWorldDeferred(const FGuid& AssetGUID)
    {
        MainThread::Enqueue([this, AssetGUID]()
        {
            CWorld* NewWorld = Cast<CWorld>(CPackage::LoadAssetGraph(AssetGUID));
            if (NewWorld == nullptr)
            {
                ImGuiX::Notifications::NotifyError("Failed to load world.");
                return;
            }

            WorldEditorTool->StopAllSimulations();
            WorldEditorTool->OpenWorld(NewWorld);
        });
    }

    void FEditorUI::OpenFileEditor(FStringView VirtualPath)
    {
        if (VirtualPath.IsEmpty())
        {
            return;
        }

        if (FCodeWorkspaceTool::Handles(VirtualPath))
        {
            OpenCodeWorkspace()->OpenDocument(VirtualPath);
            return;
        }

        FString Key(VirtualPath.GetData(), VirtualPath.Len());

        auto Itr = ActiveFileTools.Find(Key);
        if (Itr != nullptr)
        {
            const char* Name = *(*Itr)->GetToolName();
            ImGui::SetWindowFocus(Name);
            return;
        }

        FEditorToolPtr CreatedTool = FEditorToolRegistry::Get().CreateFileEditor(this, VirtualPath);
        FEditorTool* NewTool = FinalizeNewTool(CreatedTool.Release());

        if (NewTool == nullptr)
        {
            // No registered editor for this extension; fall back to OS default.
            Platform::LaunchURL(UTF8_TO_TCHAR(*Key));
            return;
        }

        RecordSessionTab(NewTool, FString(GSessionFilePrefix) + Key);
        ActiveFileTools.Add(Move(Key), NewTool);
    }

    FCodeWorkspaceTool* FEditorUI::OpenCodeWorkspace()
    {
        if (FCodeWorkspaceTool* Existing = FindTool<FCodeWorkspaceTool>())
        {
            ImGui::SetWindowFocus(*Existing->GetToolName());
            return Existing;
        }
        FCodeWorkspaceTool* Workspace = CreateTool<FCodeWorkspaceTool>(this);
        RecordSessionTab(Workspace, GSessionCodeWorkspace);
        return Workspace;
    }

    void FEditorUI::BrowseToAsset(FStringView VirtualPath)
    {
        if (ContentBrowser == nullptr || VirtualPath.IsEmpty())
        {
            return;
        }

        if (FFooterDrawer* Drawer = FindDrawerForTool(ContentBrowser))
        {
            ShowDrawer(*Drawer);
        }
        else
        {
            FocusTargetWindowName = *ContentBrowser->GetToolName();
        }

        ContentBrowser->BrowseToAsset(VirtualPath);
    }

    bool FEditorUI::BrowseToFolder(FStringView Folder, FStringView Search)
    {
        if (ContentBrowser == nullptr || Folder.IsEmpty())
        {
            return false;
        }

        if (FFooterDrawer* Drawer = FindDrawerForTool(ContentBrowser))
        {
            ShowDrawer(*Drawer);
        }
        else
        {
            FocusTargetWindowName = *ContentBrowser->GetToolName();
        }

        ContentBrowser->BrowseToFolder(Folder, Search);
        return true;
    }

    FAssetDataPtr FEditorUI::GetContentBrowserSelectedAsset() const
    {
        return ContentBrowser != nullptr ? ContentBrowser->GetSelectedAsset() : nullptr;
    }

    FFixedString FEditorUI::GetContentBrowserSelectedFilePath() const
    {
        return ContentBrowser != nullptr ? ContentBrowser->GetSelectedFilePath() : FFixedString();
    }

    void FEditorUI::OnDestroyAsset(CObject* InAsset)
    {
        // A scene's undo can restore an instance of the deleted prefab, which then lives on unlinked until the next load culls it.
        if (InAsset != nullptr && InAsset->IsA<CPrefab>())
        {
            bool bCleared = false;
            for (FEditorTool* Tool : EditorTools)
            {
                if (Tool->AsSceneEditor() != nullptr)
                {
                    Tool->DiscardUndoHistory();
                    bCleared = true;
                }
            }
            if (bCleared)
            {
                ImGuiX::Notifications::NotifyInfo("Undo history was cleared, since it could restore instances of the deleted prefab.");
            }
        }
    }

    void FEditorUI::OnAssetDeleted(FStringView AssetPath)
    {
        for (FEditorTool* Tool : EditorTools)
        {
            const FFixedString ToolPath = Tool->GetAssetVirtualPath();
            if (!ToolPath.IsEmpty() && FStringView(*ToolPath, ToolPath.Len()) == AssetPath)
            {
                ToolsPendingDestroy.Enqueue(Tool);
            }
        }
    }

    FEditorTool* FEditorUI::FindToolByTypeID(uint32 TypeID) const
    {
        // The tool list stays under about twenty and this runs at menu-draw frequency, not per frame.
        for (FEditorTool* Tool : EditorTools)
        {
            if (Tool->GetUniqueTypeID() == TypeID)
            {
                return Tool;
            }
        }
        return nullptr;
    }

    void FEditorUI::EditorToolLayoutCopy(FEditorTool* SourceTool)
    {
        LUMINA_PROFILE_SCOPE();

        ImGuiID sourceToolID = SourceTool->GetPrevDockspaceID();
        ImGuiID destinationToolID = SourceTool->GetCurrentDockspaceID();
        ASSERT(sourceToolID != 0 && destinationToolID != 0);
        
        // Helper to build an array of strings pointer into the same contiguous memory buffer.
        struct ContiguousStringArrayBuilder
        {
            void AddEntry(const char* data, size_t dataLength)
            {
                const int32 bufferSize = m_buffer.Num();
                m_offsets.Add( bufferSize );
                const int32 offset = bufferSize;
                m_buffer.SetNum( bufferSize + (int32_t) dataLength );
                memcpy( m_buffer.GetData() + offset, data, dataLength );
            }

            void BuildPointerArray( ImVector<const char*>& outArray )
            {
                outArray.resize( m_offsets.Num() );
                for (int32 n = 0; n < m_offsets.Num(); n++)
                {
                    outArray[n] = m_buffer.GetData() + m_offsets[n];
                }
            }

            TInlineVector<char, 100>      m_buffer;
            TInlineVector<int32, 100>   m_offsets;
        };

        ContiguousStringArrayBuilder namePairsBuilder;

        for (auto& Window : SourceTool->ToolWindows)
        {
            const FFixedString sourceToolWindowName = FEditorTool::GetToolWindowName(*Window->Name, sourceToolID);
            const FFixedString destinationToolWindowName = FEditorTool::GetToolWindowName(*Window->Name, destinationToolID);
            namePairsBuilder.AddEntry( *sourceToolWindowName, sourceToolWindowName.Len() + 1 );
            namePairsBuilder.AddEntry( *destinationToolWindowName, destinationToolWindowName.Len() + 1 );
        }

        if (ImGui::DockContextFindNodeByID( ImGui::GetCurrentContext(), sourceToolID))
        {
            // Build the same array with char* pointers at it is the input of DockBuilderCopyDockspace() (may change its signature?)
            ImVector<const char*> windowRemapPairs;
            namePairsBuilder.BuildPointerArray(windowRemapPairs);

            ImGui::DockBuilderCopyDockSpace(sourceToolID, destinationToolID, &windowRemapPairs);
            ImGui::DockBuilderFinish(destinationToolID);
        }
    }

    void FEditorUI::RegisterFooterDrawer(FEditorTool* Tool, const char* Icon, const char* Label, ImGuiKeyChord Shortcut)
    {
        FFooterDrawer& Drawer = FooterDrawers.EmplaceGetRef(Tool, Icon, Label, Shortcut);
        Drawer.bDocked = SavedDockedDrawers.Contains(FString(Label));
    }

    void FEditorUI::SetDrawerDocked(FFooterDrawer& Drawer, bool bDocked)
    {
        if (Drawer.bDocked != bDocked)
        {
            Drawer.bDocked = bDocked;
            ImGui::MarkIniSettingsDirty();
        }
    }

    void FEditorUI::RegisterDockedDrawerSettings()
    {
        ImGuiSettingsHandler Handler;
        Handler.TypeName   = DockedDrawersSettingsName;
        Handler.TypeHash   = ImHashStr(Handler.TypeName);
        Handler.ReadOpenFn = &FEditorUI::ReadDockedDrawersOpen;
        Handler.ReadLineFn = &FEditorUI::ReadDockedDrawersLine;
        Handler.WriteAllFn = &FEditorUI::WriteDockedDrawers;
        Handler.UserData   = this;
        ImGui::AddSettingsHandler(&Handler);
    }

    void* FEditorUI::ReadDockedDrawersOpen(ImGuiContext*, ImGuiSettingsHandler* Handler, const char*)
    {
        return Handler->UserData;
    }

    void FEditorUI::ReadDockedDrawersLine(ImGuiContext*, ImGuiSettingsHandler* Handler, void*, const char* Line)
    {
        constexpr FStringView Prefix = "Docked=";
        const FStringView Text(Line);
        if (!Text.StartsWith(Prefix))
        {
            return;
        }

        FEditorUI* EditorUI = static_cast<FEditorUI*>(Handler->UserData);
        const FStringView NameView = Text.Mid(Prefix.Len());
        const FString Name(NameView.GetData(), NameView.Len());
        if (!EditorUI->SavedDockedDrawers.Contains(Name))
        {
            EditorUI->SavedDockedDrawers.Add(Name);
        }
        for (FFooterDrawer& Drawer : EditorUI->FooterDrawers)
        {
            Drawer.bDocked |= Name == Drawer.Label;
        }
    }

    void FEditorUI::WriteDockedDrawers(ImGuiContext*, ImGuiSettingsHandler* Handler, ImGuiTextBuffer* Buffer)
    {
        const FEditorUI* EditorUI = static_cast<const FEditorUI*>(Handler->UserData);
        Buffer->appendf("[%s][State]\n", Handler->TypeName);
        for (const FFooterDrawer& Drawer : EditorUI->FooterDrawers)
        {
            if (Drawer.bDocked)
            {
                Buffer->appendf("Docked=%s\n", Drawer.Label);
            }
        }
        // A plugin drawer missing this run keeps its docked state for the run that has it again.
        for (const FString& Name : EditorUI->SavedDockedDrawers)
        {
            const bool bRegistered = Algo::AnyOf(EditorUI->FooterDrawers, [&](const FFooterDrawer& Drawer) { return Name == Drawer.Label; });
            if (!bRegistered)
            {
                Buffer->appendf("Docked=%s\n", *Name);
            }
        }
        Buffer->append("\n");
    }

    FEditorUI::FFooterDrawer* FEditorUI::FindDrawerForTool(const FEditorTool* Tool)
    {
        for (FFooterDrawer& Drawer : FooterDrawers)
        {
            if (Drawer.Tool == Tool)
            {
                return &Drawer;
            }
        }
        return nullptr;
    }

    void FEditorUI::ShowDrawer(FFooterDrawer& Drawer)
    {
        bDrawerActivatedThisFrame = true;

        // Already pinned into the layout, just focus its tab instead of opening a drawer.
        if (Drawer.bDocked)
        {
            FocusTargetWindowName = *Drawer.Tool->GetToolName();
            return;
        }

        if (OpenDrawer != Drawer.Tool)
        {
            OpenDrawer = Drawer.Tool;
            DrawerOpenAmount = 0.0f;   // restart the slide
        }
    }

    void FEditorUI::ActivateDrawer(FFooterDrawer& Drawer)
    {
        // Toggle only applies to a genuinely open drawer; everything else is a plain show.
        if (!Drawer.bDocked && OpenDrawer == Drawer.Tool)
        {
            bDrawerActivatedThisFrame = true;
            OpenDrawer = nullptr;
            return;
        }

        ShowDrawer(Drawer);
    }

    void FEditorUI::DrawStatusBar(const FUpdateContext& UpdateContext)
    {
        bDrawerActivatedThisFrame = false;

        // Global drawer shortcuts (suppressed while typing into a text field).
        if (!ImGui::GetIO().WantTextInput)
        {
            for (FFooterDrawer& Drawer : FooterDrawers)
            {
                if (Drawer.Shortcut != 0 && ImGui::IsKeyChordPressed(Drawer.Shortcut))
                {
                    ActivateDrawer(Drawer);
                }
            }
        }

        // Backtick works like a game console, opening the log ready to type and closing it from the command line.
        if (ConsoleLogTool != nullptr && ImGui::IsKeyPressed(ImGuiKey_GraveAccent, false) && ImGui::GetIO().KeyMods == ImGuiMod_None)
        {
            if (FFooterDrawer* ConsoleDrawer = FindDrawerForTool(ConsoleLogTool))
            {
                if (ConsoleLogTool->IsCommandInputActive())
                {
                    if (!ConsoleDrawer->bDocked && OpenDrawer == ConsoleLogTool)
                    {
                        ActivateDrawer(*ConsoleDrawer);
                    }
                }
                else if (!ImGui::GetIO().WantTextInput)
                {
                    ShowDrawer(*ConsoleDrawer);
                    ConsoleLogTool->FocusCommandInput();
                }
            }
        }

        const float Scale = ImGuiX::GetUIScale();
        const float BarHeight = ImGui::GetFrameHeight() + 6.0f * Scale;

        ImGuiViewport* Viewport = ImGui::GetMainViewport();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f * Scale, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2.0f * Scale, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, EditorColors::TitleBg());
        if (ImGui::BeginViewportSideBar("##EditorStatusBar", Viewport, ImGuiDir_Down, BarHeight,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoNav))
        {
            ImDrawList* DrawList = ImGui::GetWindowDrawList();
            const ImVec2 BarMin = ImGui::GetWindowPos();
            DrawList->AddLine(BarMin, ImVec2(BarMin.x + ImGui::GetWindowWidth(), BarMin.y), IM_COL32(0, 0, 0, 160));

            const float PadX    = 12.0f * Scale;
            const float IconGap = 7.0f * Scale;
            const ImU32 AccentColor = EditorColors::U32(EditorColors::Accent());
            const ImU32 OpenFill    = EditorColors::U32(EditorColors::WindowBg());
            const ImU32 HoverFill   = EditorColors::U32(EditorColors::Lighten(EditorColors::TitleBg(), 0.05f));
            const ImU32 HeldFill    = EditorColors::U32(EditorColors::Lighten(EditorColors::TitleBg(), 0.09f));
            const ImU32 BrightText  = EditorColors::U32(EditorColors::TextPrimary());
            const ImU32 DimText     = EditorColors::U32(EditorColors::TextDim());

            for (FFooterDrawer& Drawer : FooterDrawers)
            {
                const bool bOpen = OpenDrawer == Drawer.Tool;
                const ImVec2 IconSize  = ImGui::CalcTextSize(Drawer.Icon);
                const ImVec2 LabelSize = ImGui::CalcTextSize(Drawer.Label);

                ImGui::SetCursorPosY(0.0f);
                ImGui::PushID(Drawer.Label);
                // The drawer auto-dismisses on mouse-down, so a release toggle would re-open what the press closed.
                const bool bPressed = ImGui::InvisibleButton("##Drawer", ImVec2(PadX * 2.0f + IconSize.x + IconGap + LabelSize.x, BarHeight),
                                                             ImGuiButtonFlags_PressedOnClick);
                ImGui::PopID();

                const bool bHovered = ImGui::IsItemHovered();
                const ImVec2 Min = ImGui::GetItemRectMin();
                const ImVec2 Max = ImGui::GetItemRectMax();

                if (bOpen)
                {
                    DrawList->AddRectFilled(Min, Max, OpenFill);
                    DrawList->AddRectFilled(Min, ImVec2(Max.x, Min.y + 2.0f * Scale), AccentColor);
                }
                else if (bHovered)
                {
                    DrawList->AddRectFilled(Min, Max, ImGui::IsItemActive() ? HeldFill : HoverFill);
                }

                const ImU32 TextColor = (bOpen || bHovered || Drawer.bDocked) ? BrightText : DimText;
                const float TextY = Min.y + (BarHeight - LabelSize.y) * 0.5f;
                DrawList->AddText(ImVec2(Min.x + PadX, TextY), bOpen ? AccentColor : TextColor, Drawer.Icon);
                DrawList->AddText(ImVec2(Min.x + PadX + IconSize.x + IconGap, TextY), TextColor, Drawer.Label);

                if (bHovered)
                {
                    const char* Action = Drawer.bDocked ? "Focus" : (bOpen ? "Close" : "Open");
                    if (Drawer.Shortcut != 0)
                    {
                        ImGui::SetTooltip("%s %s (%s)", Action, Drawer.Label, ImGui::GetKeyChordName(Drawer.Shortcut));
                    }
                    else
                    {
                        ImGui::SetTooltip("%s %s", Action, Drawer.Label);
                    }
                }

                if (bPressed)
                {
                    ActivateDrawer(Drawer);
                }

                ImGui::SameLine();
            }
        }
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(3);
    }

    ImGuiID FEditorUI::GetOrCreateBottomDockID(float HeightFrac)
    {
        // Reusing it makes the Content Browser and Output Log tabs in one strip rather than two slices.
        if (BottomDockID != 0 && ImGui::DockBuilderGetNode(BottomDockID) != nullptr)
        {
            return BottomDockID;
        }

        ImGuiDockNode* Root = ImGui::DockBuilderGetNode(MainDockspaceID);
        if (Root == nullptr)
        {
            // Tabbing into the root is wrong, but it keeps the panel reachable instead of dropping it.
            return MainDockspaceID;
        }

        // Only a root Y split whose lower child is the strip is claimed, since a hand-rearranged layout is ambiguous.
        if (Root->IsSplitNode() && Root->SplitAxis == ImGuiAxis_Y && Root->ChildNodes[1] != nullptr)
        {
            BottomDockID = Root->ChildNodes[1]->ID;
            return BottomDockID;
        }

        // Seeded from the height the drawer was at, so pinning it in place does not also resize it.
        const float Ratio = Math::Clamp(HeightFrac > 0.0f ? HeightFrac : 0.3f, 0.15f, 0.6f);

        ImGuiID TopID = 0;
        ImGui::DockBuilderSplitNode(MainDockspaceID, ImGuiDir_Down, Ratio, &BottomDockID, &TopID);
        ImGui::DockBuilderFinish(MainDockspaceID);

        // DockBuilderSplitNode hands existing windows to the inheritor, which for a Down split is the upper node.
        return BottomDockID;
    }

    void FEditorUI::DrawOrphanedDragPreview()
    {
        const DragDrop::FPayload* Payload = DragDrop::PeekPayload();
        if (Payload == nullptr || !Payload->bSourceClosed || !ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            return;
        }

        const FString EntityName = Payload->EntityName.ToString();
        const FStringView Path = Payload->Kind == DragDrop::EPayloadKind::Asset    ? FStringView(*Payload->AssetPath, Payload->AssetPath.Len())
                               : Payload->Kind == DragDrop::EPayloadKind::NewEntity ? FStringView(*EntityName, EntityName.Len())
                               :                                                      FStringView(*Payload->FilePath, Payload->FilePath.Len());
        if (Path.IsEmpty())
        {
            return;
        }

        const int32 Slash = Path.FindLastOf('/');
        const FStringView Name = Slash == Constants::kIndexNone ? Path : Path.Mid(Slash + 1);

        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceExtern))
        {
            ImGui::TextUnformatted(LE_ICON_FILE_MOVE);
            ImGui::SameLine();
            ImGui::TextUnformatted(Name.GetData(), Name.GetData() + Name.Len());
            ImGui::EndDragDropSource();
        }
    }

    void FEditorUI::DrawFooterDrawer(const FUpdateContext& UpdateContext)
    {
        DrawOrphanedDragPreview();

        if (OpenDrawer == nullptr)
        {
            DrawerOpenAmount = 0.0f;
            bDrawerDragSeen = false;
            ImGuiX::Notifications::SetBottomInset(0.0f);
            return;
        }

        // Ease the slide toward fully open.
        DrawerOpenAmount = Math::Min(1.0f, DrawerOpenAmount + static_cast<float>(UpdateContext.GetDeltaTime()) * 8.0f);
        const float Eased = DrawerOpenAmount * DrawerOpenAmount * (3.0f - 2.0f * DrawerOpenAmount); // smoothstep

        const float Scale = ImGuiX::GetUIScale();
        ImGuiViewport* Viewport = ImGui::GetMainViewport();
        FFooterDrawer* Drawer = FindDrawerForTool(OpenDrawer);

        // WorkPos and WorkSize already exclude the title and status bars, which is where the drawer anchors.
        const float MaxHeight = Viewport->WorkSize.y * (Drawer ? Drawer->HeightFrac : 0.4f);
        const float Height    = MaxHeight * Eased;

        // Lift notification toasts above the drawer as it slides open.
        ImGuiX::Notifications::SetBottomInset(Height);
        const ImVec2 DrawerPos(Viewport->WorkPos.x, Viewport->WorkPos.y + Viewport->WorkSize.y - Height);
        const ImVec2 DrawerSize(Viewport->WorkSize.x, Height);

        ImGui::SetNextWindowPos(DrawerPos);
        ImGui::SetNextWindowSize(DrawerSize);
        ImGui::SetNextWindowViewport(Viewport->ID);
        ImGui::SetNextWindowBgAlpha(1.0f);
        if (bDrawerActivatedThisFrame)
        {
            ImGui::SetNextWindowFocus();
        }

        constexpr ImGuiWindowFlags Flags =
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
        ImGui::Begin("##EditorFooterDrawer", nullptr, Flags);

        const bool bFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

        // Only active once fully open, so the handle does not fight the slide-in animation.
        if (Drawer != nullptr && DrawerOpenAmount >= 1.0f)
        {
            const float HandleH = 5.0f * Scale;
            ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
            ImGui::InvisibleButton("##DrawerResize", ImVec2(Math::Max(ImGui::GetWindowWidth(), 1.0f), HandleH));
            const bool bHandleHovered = ImGui::IsItemHovered();
            const bool bHandleActive  = ImGui::IsItemActive();
            if (bHandleHovered || bHandleActive)
            {
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
            }
            if (bHandleActive)
            {
                const float DeltaFrac = -ImGui::GetIO().MouseDelta.y / Math::Max(1.0f, Viewport->WorkSize.y);
                Drawer->HeightFrac = Math::Clamp(Drawer->HeightFrac + DeltaFrac, 0.15f, 0.85f);
            }

            const ImVec2 WinMin = ImGui::GetWindowPos();
            const ImU32 HandleCol = ImGui::GetColorU32(bHandleActive ? ImGuiCol_SeparatorActive
                : bHandleHovered ? ImGuiCol_SeparatorHovered : ImGuiCol_Border);
            ImGui::GetWindowDrawList()->AddLine(WinMin, ImVec2(WinMin.x + ImGui::GetWindowWidth(), WinMin.y), HandleCol, 2.0f);
        }
        
        const ImGuiStyle& Style = ImGui::GetStyle();
        const float ToolbarHeight = ImGui::GetFrameHeight() + Style.FramePadding.y * 2.0f;

        const char* DockLabel = LE_ICON_DOCK_BOTTOM " Dock";
        const float DockWidth    = ImGui::CalcTextSize(DockLabel).x + Style.FramePadding.x * 2.0f;
        const float CloseWidth   = ImGui::CalcTextSize(LE_ICON_CLOSE).x + Style.FramePadding.x * 2.0f;
        const float ButtonsWidth = DockWidth + CloseWidth + Style.ItemSpacing.x * 3.0f;

        const float ToolbarWidth = Math::Max(ImGui::GetContentRegionAvail().x - ButtonsWidth, 1.0f);
        if (ImGui::BeginChild("##DrawerToolbar", ImVec2(ToolbarWidth, ToolbarHeight), false, ImGuiWindowFlags_MenuBar))
        {
            if (ImGui::BeginMenuBar())
            {
                if (Drawer != nullptr)
                {
                    ImGui::TextUnformatted(Drawer->Icon);
                    ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
                }

                if (OpenDrawer != nullptr)
                {
                    OpenDrawer->DrawMainToolbar(UpdateContext);
                }

                ImGui::EndMenuBar();
            }
        }
        ImGui::EndChild();

        ImGui::SameLine(0.0f, 0.0f);
        if (ImGui::BeginChild("##DrawerToolbarButtons", ImVec2(ButtonsWidth, ToolbarHeight), false,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));

            if (ImGui::Button(DockLabel) && Drawer != nullptr)
            {
                SetDrawerDocked(*Drawer, true);

                // Queued because the bottom node may not exist yet and can only be split before DockSpace() runs.
                PendingBottomDockTool       = Drawer->Tool;
                PendingBottomDockHeightFrac = Drawer->HeightFrac;

                FocusTargetWindowName = *Drawer->Tool->GetToolName();
                OpenDrawer = nullptr;
            }
            ImGuiX::TextTooltip("Dock this panel to the bottom of the main layout");

            ImGui::SameLine();
            if (ImGui::Button(LE_ICON_CLOSE))
            {
                OpenDrawer = nullptr;
            }
            ImGuiX::TextTooltip("Close the drawer");

            ImGui::PopStyleColor();
        }
        ImGui::EndChild();

        if (OpenDrawer != nullptr)
        {
            OpenDrawer->DrawDrawerContent(bFocused);
        }

        // Captured before End(), while the drawer is still the current window.
        const ImVec2 DrawerMin = ImGui::GetWindowPos();
        const ImVec2 DrawerMax = ImVec2(DrawerMin.x + ImGui::GetWindowWidth(), DrawerMin.y + ImGui::GetWindowHeight());

        ImGui::End();
        ImGui::PopStyleVar();

        // The geometric test is not redundant, since a SetWindowFocus elsewhere leaves the drawer unfocused.
        const bool bPopupOpen   = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
        const bool bMouseInside = ImGui::IsMouseHoveringRect(DrawerMin, DrawerMax, false);

        if (!bFocused && !bMouseInside && !bPopupOpen && !bDrawerActivatedThisFrame
            && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            OpenDrawer = nullptr;
            DrawerOpenAmount = 0.0f;
            return;
        }

        // Only drags that began inside, or an outliner drag passing overhead dismisses the drawer.
        if (DragDrop::PeekPayload() == nullptr)
        {
            bDrawerDragSeen = false;
        }
        else if (!bDrawerDragSeen)
        {
            bDrawerDragSeen = true;
            bDrawerDragStartedInDrawer = bMouseInside;
        }
        else if (bDrawerDragStartedInDrawer && !bMouseInside)
        {
            OpenDrawer = nullptr;
            DrawerOpenAmount = 0.0f;
            DragDrop::MarkSourceClosed();
        }
    }

    bool FEditorUI::SubmitToolMainWindow(const FUpdateContext& UpdateContext, FEditorTool* EditorTool, ImGuiID TopLevelDockspaceID)
    {
        LUMINA_PROFILE_SCOPE();
        ASSERT(EditorTool != nullptr);
        ASSERT(TopLevelDockspaceID != 0);

        bool bIsToolStillOpen = true;
        // Closing a docked drawer tool sends it back to the footer rather than destroying it.
        bool* bIsToolOpen = (EditorTool == WorldEditorTool) ? nullptr : &bIsToolStillOpen;
        
        // Top level editors can only be docked with each others
        ImGui::SetNextWindowClass(&EditorWindowClass);
        if (EditorTool->GetDesiredDockID() != 0)
        {
            ImGui::SetNextWindowDockID(EditorTool->GetDesiredDockID());
            EditorTool->DesiredDockID = 0;
        }
        else if (EditorTool->ShouldOpenDocked())
        {
            ImGui::SetNextWindowDockID(TopLevelDockspaceID, ImGuiCond_FirstUseEver);
        }
        else if (!EditorTool->bInitialDockApplied)
        {
            // Applied once, overriding restored dock state, so the user can still dock it manually afterwards.
            ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
        }

        EditorTool->bInitialDockApplied = true;

        ImGuiWindowFlags WindowFlags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_MenuBar;
        if (EditorTool->IsUnsavedDocument())
        {
            WindowFlags |= ImGuiWindowFlags_UnsavedDocument;
        }
        
        ImGuiWindow* CurrentWindow = ImGui::FindWindowByName(*EditorTool->GetToolName());
        const bool bVisible = CurrentWindow != nullptr && !CurrentWindow->Hidden;
        
        ImVec4 VisibleColor   = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
        ImVec4 NotVisibleColor = ImVec4(0.4f, 0.4f, 0.4f, 1.0f);

        ImGui::PushStyleColor(ImGuiCol_Text, bVisible ? VisibleColor : NotVisibleColor);
        // Read when the window begins, so the toolbar sits flat with a hairline beneath it, left out where it would cross a viewport.
        ImGui::PushStyleColor(ImGuiCol_MenuBarBg, EditorColors::WindowBg());
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, EditorTool->HasWorld() ? 0.0f : 1.0f);
        ImGui::SetNextWindowSizeConstraints(ImVec2(128, 128), ImVec2(FLT_MAX, FLT_MAX));
        ImGui::SetNextWindowSize(ImVec2(1024, 768), ImGuiCond_FirstUseEver);

        // CurrDockID is last frame's value while CurrentWindow->DockId is the upcoming assignment.
        const ImGuiID PrevFrameDockID = EditorTool->CurrDockID;
        const ImGuiID NextFrameDockID = CurrentWindow ? CurrentWindow->DockId : 0;
        if (PrevFrameDockID != 0 && NextFrameDockID == 0 && CurrentWindow != nullptr)
        {
            constexpr ImVec2 UndockedSize(1177.6f, 883.2f);
            const ImGuiViewport* MainViewport = ImGui::GetMainViewport();
            const ImVec2 UndockedPos
            {
                MainViewport->Pos.x + (MainViewport->Size.x - UndockedSize.x) * 0.5f,
                MainViewport->Pos.y + (MainViewport->Size.y - UndockedSize.y) * 0.5f,
            };
            ImGui::SetNextWindowSize(UndockedSize, ImGuiCond_Always);
            ImGui::SetNextWindowPos(UndockedPos, ImGuiCond_Always);
        }

        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.5f);
        ImGui::Begin(*EditorTool->GetToolName(), bIsToolOpen, WindowFlags);
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(2);
        
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows | ImGuiFocusedFlags_DockHierarchy))
        {
            LastActiveTool = EditorTool;
            if (EditorTool->HasWorld())
            {
                LastActiveWorldTool = EditorTool;
            }
        }
        
        // Per-document ID, so tabs from one document are not dockable in another.
        EditorTool->ToolWindowsClass.ClassId = (ImGuiID)EditorTool->GetID();
        EditorTool->ToolWindowsClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoTaskBarIcon | ImGuiViewportFlags_NoDecoration | ImGuiViewportFlags_TopMost;
        EditorTool->ToolWindowsClass.ParentViewportId = ImGui::GetWindowViewport()->ID;
        EditorTool->ToolWindowsClass.DockingAllowUnclassed = true;

        // In a loose floating window the document id stands in for the dock id.
        EditorTool->CurrDockID = ImGui::GetWindowDockID();
        EditorTool->PrevLocationID = EditorTool->CurrLocationID;
        EditorTool->CurrLocationID = EditorTool->CurrDockID != 0 ? EditorTool->CurrDockID : (ImGuiID)EditorTool->GetID();

        // Hashed so same-type editors in a tab bar share a layout, and reused as a window-title suffix.
        EditorTool->PrevDockspaceID = EditorTool->CurrDockspaceID;
        EditorTool->CurrDockspaceID = EditorTool->CalculateDockspaceID();
        ASSERT(EditorTool->CurrDockspaceID != 0);

        DrawToolTabContextMenu(EditorTool);

        ImGui::End();

        return bIsToolStillOpen;
    }

    FEditorTool* FEditorUI::FindToolByWindowName(const char* WindowName) const
    {
        if (WindowName == nullptr)
        {
            return nullptr;
        }

        for (FEditorTool* Tool : EditorTools)
        {
            if (Tool->GetToolName() == WindowName)
            {
                return Tool;
            }
        }

        return nullptr;
    }

    bool FEditorUI::CanCloseTool(const FEditorTool* Tool) const
    {
        // Matches SubmitToolMainWindow's rule for whether the tab even gets an X button.
        return Tool != nullptr && Tool != WorldEditorTool;
    }

    void FEditorUI::RequestCloseTool(FEditorTool* Tool)
    {
        if (!CanCloseTool(Tool))
        {
            return;
        }

        // A docked drawer tool goes back to its footer drawer, same as when its own X is pressed.
        if (FFooterDrawer* Drawer = FindDrawerForTool(Tool); Drawer != nullptr)
        {
            SetDrawerDocked(*Drawer, false);
            return;
        }

        ToolsPendingDestroy.Enqueue(Tool);
    }

    void FEditorUI::DrawToolTabContextMenu(FEditorTool* EditorTool)
    {
        ImGuiWindow*   Window = ImGui::GetCurrentWindow();
        ImGuiDockNode* Node   = Window->DockNode;

        // A non-selected tab has SkipItems set, and BeginPopupContextItem early-outs on that.
        if (Window->DockIsActive && Node != nullptr && Node->HostWindow != nullptr)
        {
            const ImGuiContext& G = *ImGui::GetCurrentContext();

            // Gated on HoveredWindow too, or the rect alone fires through a floating window over the tab bar.
            const bool bOverTab = G.HoveredWindow == Node->HostWindow
                && Window->DC.DockTabItemRect.Contains(G.IO.MousePos);

            if (bOverTab && ImGui::IsMouseReleased(ImGuiMouseButton_Right))
            {
                ImGui::OpenPopup("##ToolTabContext");
            }
        }

        if (!ImGui::BeginPopup("##ToolTabContext"))
        {
            return;
        }

        // Node->Windows is explicitly unordered, while TabBar->Tabs is the display order ImGui rewrites.
        TVector<FEditorTool*> Order;
        int32 SelfIndex = -1;

        if (Node != nullptr && Node->TabBar != nullptr)
        {
            for (const ImGuiTabItem& Tab : Node->TabBar->Tabs)
            {
                if (Tab.Window == nullptr)
                {
                    continue;
                }

                if (FEditorTool* Tool = FindToolByWindowName(Tab.Window->Name))
                {
                    if (Tool == EditorTool)
                    {
                        SelfIndex = Order.Num();
                    }
                    Order.Add(Tool);
                }
            }
        }

        const int32 Count = Order.Num();

        auto AnyClosableIn = [this, &Order, Count](int32 First, int32 Last, int32 Skip) -> bool
        {
            for (int32 i = Math::Max(0, First); i <= Last && i < Count; ++i)
            {
                if (i != Skip && CanCloseTool(Order[i]))
                {
                    return true;
                }
            }
            return false;
        };

        auto CloseRange = [this, &Order, Count](int32 First, int32 Last, int32 Skip)
        {
            TVector<FEditorTool*> Closing;
            for (int32 i = Math::Max(0, First); i <= Last && i < Count; ++i)
            {
                if (i != Skip && CanCloseTool(Order[i]))
                {
                    Closing.Add(Order[i]);
                }
            }
            PromptCloseTools(Move(Closing));
        };

        if (ImGui::MenuItem(LE_ICON_CLOSE " Close", nullptr, false, CanCloseTool(EditorTool)))
        {
            PromptCloseTools({ EditorTool });
        }

        if (ImGui::MenuItem("Close Others", nullptr, false, SelfIndex >= 0 && AnyClosableIn(0, Count - 1, SelfIndex)))
        {
            CloseRange(0, Count - 1, SelfIndex);
        }

        if (ImGui::MenuItem("Close to the Right", nullptr, false, SelfIndex >= 0 && AnyClosableIn(SelfIndex + 1, Count - 1, -1)))
        {
            CloseRange(SelfIndex + 1, Count - 1, -1);
        }

        ImGui::Separator();

        if (ImGui::MenuItem("Close All", nullptr, false, AnyClosableIn(0, Count - 1, -1)))
        {
            CloseRange(0, Count - 1, -1);
        }

        ImGui::EndPopup();
    }

    void FEditorUI::DrawToolContents(const FUpdateContext& UpdateContext, FEditorTool* Tool)
    {
        LUMINA_PROFILE_SCOPE();

        // The second Begin(), so only the first call's p_open and flags apply.
        ImGui::Begin(*Tool->GetToolName());
        
        ASSERT(ImGui::GetCurrentWindow()->BeginCount == 2);
        
        const ImGuiID dockspaceID = Tool->GetCurrentDockspaceID();
        const ImVec2 DockspaceSize = ImGui::GetContentRegionAvail();

        if (Tool->PrevLocationID != 0 && Tool->PrevLocationID != Tool->CurrLocationID)
        {
            int PrevDockspaceRefCount = 0;
            int CurrDockspaceRefCount = 0;
            for (FEditorTool* OtherTool : EditorTools)
            {
                if (OtherTool->CurrDockspaceID == Tool->PrevDockspaceID)
                {
                    PrevDockspaceRefCount++;
                }
                else if (OtherTool->CurrDockspaceID == Tool->CurrDockspaceID)
                {
                    CurrDockspaceRefCount++;
                }
            }

            // Only fork into an empty destination, since a shared layout would be clobbered by the copy.
            if (CurrDockspaceRefCount <= 1)
            {
                EditorToolLayoutCopy(Tool);
            }

            if (PrevDockspaceRefCount == 0)
            {
                ImGui::DockBuilderRemoveNode(Tool->PrevDockspaceID);

                // Relies on window name to ditch the old windows' ini settings forever.
                char windowSuffix[16];
                ImFormatString(windowSuffix, IM_ARRAYSIZE(windowSuffix), "##%08X", Tool->PrevDockspaceID);
                size_t windowSuffixLength = strlen(windowSuffix);
                ImGuiContext& g = *GImGui;
                for (ImGuiWindowSettings* settings = g.SettingsWindows.begin(); settings != nullptr; settings = g.SettingsWindows.next_chunk(settings))
                {
                    if ( settings->ID == 0 )
                    {
                        continue;
                    }
                    
                    
                    char const* pWindowName = settings->GetName();
                    size_t windowNameLength = strlen(pWindowName);
                    if (windowNameLength >= windowSuffixLength)
                    {
                        if (strcmp(pWindowName + windowNameLength - windowSuffixLength, windowSuffix) == 0) // Compare suffix
                        {
                            ImGui::ClearWindowSettings(pWindowName);
                        }
                    }
                }
            }
        }
        // Lost when none of the tool's windows is docked under its dockspace, as after a move from a location that never had a layout.
        const auto HasDockingLayout = [Tool, dockspaceID]()
        {
            if (ImGui::DockBuilderGetNode(dockspaceID) == nullptr)
            {
                return false;
            }
            if (Tool->IsSingleWindowTool())
            {
                return true;
            }

            for (const auto& Window : Tool->ToolWindows)
            {
                const FFixedString WindowName = FEditorTool::GetToolWindowName(*Window->Name, dockspaceID);
                ImGuiID DockId = 0;
                if (const ImGuiWindow* Found = ImGui::FindWindowByName(*WindowName))
                {
                    DockId = Found->DockId;
                }
                else if (const ImGuiWindowSettings* Settings = ImGui::FindWindowSettingsByID(ImHashStr(*WindowName)))
                {
                    DockId = Settings->DockId;
                }

                ImGuiDockNode* Node = DockId != 0 ? ImGui::DockContextFindNodeByID(ImGui::GetCurrentContext(), DockId) : nullptr;
                if (Node != nullptr && ImGui::DockNodeGetRootNode(Node)->ID == dockspaceID)
                {
                    return true;
                }
            }
            return false;
        };

        bool bLayoutPending = false;
        if ((Tool->PrevLocationID == 0 || Tool->PrevLocationID == Tool->CurrLocationID) && !HasDockingLayout())
        {
            // A hidden or not yet sized window reports a placeholder extent, and splits made at it would be saved that way for every editor of the type.
            constexpr float MinLayoutExtent = 64.0f;
            if (ImGui::GetCurrentWindow()->Hidden || DockspaceSize.x < MinLayoutExtent || DockspaceSize.y < MinLayoutExtent)
            {
                bLayoutPending = !Tool->IsSingleWindowTool();
            }
            else
            {
                ImGui::DockBuilderRemoveNode(dockspaceID);
                ImGui::DockBuilderAddNode(dockspaceID, ImGuiDockNodeFlags_DockSpace);
                ImGui::DockBuilderSetNodeSize(dockspaceID, DockspaceSize);
                if (!Tool->IsSingleWindowTool())
                {
                    Tool->InitializeDockingLayout(dockspaceID, DockspaceSize);
                }
                ImGui::DockBuilderFinish(dockspaceID);
            }
        }

        // FIXME-DOCK, tabs of one tab bar currently have to share a single dockspace.
        bool bVisible = true;
        if (ImGui::GetCurrentWindow()->Hidden)
        {
            bVisible = false;
        }

        // The tool's windows wait for its layout, or they would float at their smallest size over an empty dockspace.
        const bool bDrawContents = bVisible && !bLayoutPending;
        
        const bool bIsLastFocusedTool = (LastActiveTool == Tool);

        // A modal over the tool has the keyboard, even one that is a plain window and so never takes the tool's focus.
        const bool bOwnsShortcuts = bIsLastFocusedTool && !ModalManager.IsModalFocused() && ImGui::GetTopMostPopupModal() == nullptr;

        // Shift is excluded because Ctrl+Shift+S is Save All, handled once in OnStartFrame.
        if (bOwnsShortcuts && ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift
            && ImGui::IsKeyPressed(ImGuiKey_S, false))
        {
            Tool->OnSave();
        }

        Tool->bIsActiveTool = bOwnsShortcuts;

        Tool->Update(UpdateContext);

        Tool->bViewportFocused = false;
        Tool->bViewportHovered = false;

        if (Tool->HasWorld())
        {
            // A suspended server never ticks its transport, so it could never accept the first connection.
            CWorld* ToolWorld = Tool->GetWorld();
            const bool bKeepAlive = bVisible || ToolWorld->IsNetServer();
            ToolWorld->SetActive(bKeepAlive);

            // Measured against the last world tool, so focusing a profiler or console beside a world does not throttle what it watches.
            ToolWorld->SetUpdateInterval(GetToolWorldUpdateInterval(ToolWorld, LastActiveWorldTool == Tool));

            // Tool->Update just flew the camera, and CCameraSystem runs a stage too late for the overlays below.
            CCameraSystem::ResolveActiveCameraView(ToolWorld->GetEntityRegistry());
        }
        
        if (!bDrawContents)
        {
            if (!Tool->IsSingleWindowTool())
            {
                // Keep alive document dockspace so windows that are docked into it but which visibility are not linked to the dockspace visibility won't get undocked.
                ImGui::DockSpace(dockspaceID, DockspaceSize, ImGuiDockNodeFlags_KeepAliveOnly, &Tool->ToolWindowsClass);
            }
            
            ImGui::End();
            
            return;
        }

        // Dropdowns open inside this scope, so they inherit the same menu look as the bar.
        ImGuiX::PushMenuWindowStyle();
        ImGuiX::PushMenuItemStyle();
        if (ImGui::BeginMenuBar())
        {
            Tool->DrawMainToolbar(UpdateContext);
            ImGui::EndMenuBar();
        }
        ImGuiX::PopMenuItemStyle();
        ImGuiX::PopMenuWindowStyle();

        if (Tool->IsSingleWindowTool())
        {
            ASSERT(Tool->ToolWindows.Num() == 1);
            Tool->ToolWindows[0]->DrawFunction(bIsLastFocusedTool);
        }
        else
        {
            ImGui::DockSpace(dockspaceID, DockspaceSize, ImGuiDockNodeFlags_None, &Tool->ToolWindowsClass);
        }
    
        ImGui::End();


        if (!Tool->IsSingleWindowTool())
        {
            for (auto& Window : Tool->ToolWindows)
            {
                LUMINA_PROFILE_SECTION("Setup and Draw Tool Window");

                const FFixedString ToolWindowName = FEditorTool::GetToolWindowName(*Window->Name, Tool->GetCurrentDockspaceID());

                // When multiple documents are open, floating tools only appear for focused one
                if (!bIsLastFocusedTool)
                {
                    if (ImGuiWindow* pWindow = ImGui::FindWindowByName(*ToolWindowName))
                    {
                        ImGuiDockNode* pWindowDockNode = pWindow->DockNode;
                        if (pWindowDockNode == nullptr && pWindow->DockId != 0)
                        {
                            pWindowDockNode = ImGui::DockContextFindNodeByID(ImGui::GetCurrentContext(), pWindow->DockId);
                        }
                       
                        if (pWindowDockNode == nullptr || ImGui::DockNodeGetRootNode(pWindowDockNode)->ID != dockspaceID)
                        {
                            continue;
                        }
                    }
                }
            
                if (Window->bViewport)
                {
                    LUMINA_PROFILE_SECTION("Draw Viewport");

                    constexpr ImGuiWindowFlags ViewportWindowFlags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNavInputs | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNavFocus;

                    if (Tool->IsViewportFullscreen())
                    {
                        // Begin/End empty to keep the dock-node slot alive for when fullscreen exits.
                        ImGui::SetNextWindowClass(&Tool->ToolWindowsClass);
                        ImGui::SetNextWindowSizeConstraints(ImVec2(128, 128), ImVec2(FLT_MAX, FLT_MAX));
                        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
                        ImGui::Begin(*ToolWindowName, nullptr, ViewportWindowFlags);
                        ImGui::PopStyleVar();
                        ImGui::End();

                        // A different name keeps the docked window's position and dock state untouched.
                        const FFixedString FullscreenName = FormatAs<FFixedString>("{}##Fullscreen_{:08X}", FEditorTool::ViewportWindowName, Tool->GetCurrentDockspaceID());

                        const ImGuiViewport* MainVP = ImGui::GetMainViewport();
                        ImGui::SetNextWindowPos(MainVP->WorkPos);
                        ImGui::SetNextWindowSize(MainVP->WorkSize);
                        ImGui::SetNextWindowViewport(MainVP->ID);

                        constexpr ImGuiWindowFlags FullscreenFlags =
                            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                            ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                            ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoNavInputs |
                            ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoScrollbar |
                            ImGuiWindowFlags_NoScrollWithMouse;

                        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
                        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
                        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
                        bool const DrawViewportWindow = ImGui::Begin(*FullscreenName, nullptr, FullscreenFlags);
                        ImGui::PopStyleVar(3);

                        if (DrawViewportWindow)
                        {
                            ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());

                            // Null once ReclaimIdleRenderer has freed it out from under a still-drawn tool.
                            IRenderScene* SceneRenderer = Tool->GetWorld()->GetRenderer();

                            ImTextureRef ViewportTexture = ImGuiX::ToImTextureRef(RHI::kInvalidHeapSlot);
                            if (SceneRenderer != nullptr)
                            {
                                // ImGui works in physical pixels here, so the content region is already the right unit.
                                ImVec2 ViewportMin;
                                ImVec2 ViewportAvail;
                                FEditorTool::GetViewportImageRect(ViewportMin, ViewportAvail);
                                uint32 RecordingWidth = 0;
                                uint32 RecordingHeight = 0;
                                const bool bRecording = MovieCapture::GetRecordingSize(SceneRenderer, RecordingWidth, RecordingHeight);
                                SceneRenderer->SetPrimaryViewSize(bRecording
                                    ? FUIntVector2(RecordingWidth, RecordingHeight)
                                    : FUIntVector2((uint32)ViewportAvail.x, (uint32)ViewportAvail.y));

                                ViewportTexture = ImGuiX::ToImTextureRef(SceneRenderer->GetDisplayResourceID());
                            }

                            Tool->bViewportFocused = ImGui::IsWindowFocused();
                            Tool->bViewportHovered = ImGui::IsWindowHovered();
                            Tool->UpdateViewportInput(UpdateContext);
                            Tool->DrawViewport(UpdateContext, ViewportTexture);
                        }

                        ImGui::End();
                    }
                    else
                    {
                        ImGui::SetNextWindowClass(&Tool->ToolWindowsClass);
                        ImGui::SetNextWindowSizeConstraints(ImVec2(128, 128), ImVec2(FLT_MAX, FLT_MAX));
                        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
                        bool const DrawViewportWindow = ImGui::Begin(*ToolWindowName, nullptr, ViewportWindowFlags);
                        ImGui::PopStyleVar();

                        if (DrawViewportWindow)
                        {
                            // Null once ReclaimIdleRenderer has freed it out from under a still-drawn tool.
                            IRenderScene* SceneRenderer = Tool->GetWorld()->GetRenderer();

                            ImTextureRef ViewportTexture = ImGuiX::ToImTextureRef(RHI::kInvalidHeapSlot);
                            if (SceneRenderer != nullptr)
                            {
                                // ImGui works in physical pixels here, so the content region is already the right unit.
                                ImVec2 ViewportMin;
                                ImVec2 ViewportAvail;
                                FEditorTool::GetViewportImageRect(ViewportMin, ViewportAvail);
                                uint32 RecordingWidth = 0;
                                uint32 RecordingHeight = 0;
                                const bool bRecording = MovieCapture::GetRecordingSize(SceneRenderer, RecordingWidth, RecordingHeight);
                                SceneRenderer->SetPrimaryViewSize(bRecording
                                    ? FUIntVector2(RecordingWidth, RecordingHeight)
                                    : FUIntVector2((uint32)ViewportAvail.x, (uint32)ViewportAvail.y));

                                ViewportTexture = ImGuiX::ToImTextureRef(SceneRenderer->GetDisplayResourceID());
                            }

                            Tool->bViewportFocused = ImGui::IsWindowFocused();
                            Tool->bViewportHovered = ImGui::IsWindowHovered();
                            Tool->UpdateViewportInput(UpdateContext);
                            Tool->DrawViewport(UpdateContext, ViewportTexture);
                        }

                        ImGui::End();
                    }
                }
                else
                {
                    LUMINA_PROFILE_SECTION("Draw Tool Window");

                    ImGuiWindowFlags ToolWindowFlags = ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoCollapse;

                    if (Window->Options.bDisableScrolling)
                    {
                        ToolWindowFlags |= ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
                    }
                    
                    // A window added after this tool's layout was saved has no settings, so it joins a docked sibling instead of floating.
                    if (ImGui::FindWindowByName(*ToolWindowName) == nullptr && ImGui::FindWindowSettingsByID(ImHashStr(*ToolWindowName)) == nullptr)
                    {
                        auto FindToolDockId = [&](const FName& Name) -> ImGuiID
                        {
                            const FFixedString SiblingName = FEditorTool::GetToolWindowName(*Name, Tool->GetCurrentDockspaceID());
                            if (ImGuiWindow* SiblingWindow = ImGui::FindWindowByName(*SiblingName))
                            {
                                return SiblingWindow->DockId;
                            }
                            const ImGuiWindowSettings* Settings = ImGui::FindWindowSettingsByID(ImHashStr(*SiblingName));
                            return Settings != nullptr ? Settings->DockId : 0;
                        };

                        // A sibling tabbed behind the viewport would hide the new window there too.
                        ImGuiID ViewportDockId = 0;
                        for (auto& Sibling : Tool->ToolWindows)
                        {
                            if (Sibling->bViewport)
                            {
                                ViewportDockId = FindToolDockId(Sibling->Name);
                            }
                        }

                        for (auto& Sibling : Tool->ToolWindows)
                        {
                            const ImGuiID SiblingDockId = (Sibling != Window && !Sibling->bViewport) ? FindToolDockId(Sibling->Name) : 0;
                            if (SiblingDockId != 0 && SiblingDockId != ViewportDockId)
                            {
                                ImGui::SetNextWindowDockID(SiblingDockId, ImGuiCond_FirstUseEver);
                                break;
                            }
                        }
                    }

                    ImGui::SetNextWindowClass(&Tool->ToolWindowsClass);
                    // Floor the size so a panel can't be dragged to a degenerate extent (child widgets assert at zero width).
                    ImGui::SetNextWindowSizeConstraints(ImVec2(100.0f, 80.0f), ImVec2(FLT_MAX, FLT_MAX));

                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Window->Options.Padding.Get(ImGui::GetStyle().WindowPadding));
                    bool const DrawToolWindow = ImGui::Begin(*ToolWindowName, nullptr, ToolWindowFlags);
                    ImGui::PopStyleVar();

                    if (DrawToolWindow)
                    {
                        LUMINA_PROFILE_TAG(*Window->Name);
                        const bool bToolWindowFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows | ImGuiFocusedFlags_DockHierarchy);
                        Window->DrawFunction(bToolWindowFocused);
                    }
                    
                    ImGui::End();
                }
            }
        }
    }

    void FEditorUI::CreateGameViewportTool()
    {
        // CreateTool defers the actual add, so this is safe to call mid-draw.
        if (WorldEditorTool == nullptr)
        {
            return;
        }

        CWorld* Source = WorldEditorTool->GetPIESourceWorld();
        if (Source == nullptr)
        {
            return;
        }

        const int32 NumPlayers = WorldEditorTool->GetPIEPlayerCount();
        for (int32 PlayerIndex = 1; PlayerIndex < NumPlayers; ++PlayerIndex)
        {
            // Each call duplicates the editor source world -> an independent, self-contained PIE world.
            CWorld* PreviewWorld = WorldEditorTool->StartPlayerWorld(Source, PlayerIndex);
            if (PreviewWorld == nullptr)
            {
                LOG_WARN("Failed to start PIE world for player {}", PlayerIndex + 1);
                continue;
            }

            if (CVarPIEClientBots.GetValue())
            {
                if (FWorldContext* BotContext = Global::GWorldManager->FindContext(PreviewWorld))
                {
                    BotContext->bBot = true;
                }
            }

            // The tool owns the world, and PlayerIndex is the client number with player 1 in the main viewport.
            FGamePreviewTool* Tool = CreateTool<FGamePreviewTool>(this, PreviewWorld, PlayerIndex);
            ExtraGamePreviews.Emplace(PreviewWorld, Tool);
        }
    }

    void FEditorUI::DestroyGameViewportTool()
    {
        // DestroyTool also erases the matching ExtraGamePreviews entry, so just clear the list here.
        for (const FExtraGamePreview& Preview : ExtraGamePreviews)
        {
            if (Preview.Tool != nullptr)
            {
                ToolsPendingDestroy.Enqueue(Preview.Tool);
            }
        }
        ExtraGamePreviews.Reset();
    }

    void FEditorUI::OpenAssetSearchModal()
    {
        // A package has a thumbnail and its own editor, while a loose file opens by path.
        enum class EOpenAs : uint8
        {
            Package,
            FileEditor,
            ScriptEditor,
        };

        // The list cannot change while a modal is up, and re-walking the registry per keystroke is waste.
        struct FEntry
        {
            FGuid        GUID;
            FFixedString Name;
            FFixedString Path;
            // Precomputed, since the alternative is interning the path on every visible row every frame.
            FName        PathName;
            EOpenAs      OpenAs = EOpenAs::Package;
            // A script opens in the external editor, which needs its disk path rather than the virtual one shown.
            FString      DiskPath;
        };

        TVector<FEntry> Entries;
        for (const FAssetDataPtr& Asset : FAssetRegistry::Get().FindByPredicate([](const FAssetData&) { return true; }))
        {
            Entries.Emplace(Asset->AssetGUID, FFixedString(*Asset->AssetName), Asset->Path,
                            FName(*Asset->Path));
        }

        for (const FTextAssetDataPtr& Text : FAssetRegistry::Get().GetTextAssetsOfKind(ETextAssetKind::None))
        {
            const FStringView FileName = VFS::FileName(FStringView(*Text->Path, Text->Path.Len()));
            Entries.Emplace(Text->Guid, FFixedString(FileName.GetData(), FileName.Len()), Text->Path, FName(), EOpenAs::FileEditor);
        }

        TVector<FString> ScriptFiles;
        DotNet::GatherScriptSourceFiles(ScriptFiles);
        for (FString& Script : ScriptFiles)
        {
            const FStringView   DiskPath(*Script, Script.Len());
            const FStringView   FileName    = VFS::FileName(DiskPath);
            const FStringView   Parent      = VFS::Parent(DiskPath, true);
            if (FileName.EndsWith(".generated.cs") ||
                (VFS::FileName(Parent) == "Generated" && VFS::FileName(VFS::Parent(Parent, true)) == "Scripts"))
            {
                continue;
            }
            const FFixedString  VirtualPath = VFS::ResolveToVirtualPath(DiskPath);
            Entries.Emplace(FGuid(), FFixedString(FileName.GetData(), FileName.Len()),
                            VirtualPath.IsEmpty() ? FFixedString(*Script) : VirtualPath, FName(),
                            EOpenAs::ScriptEditor, Move(Script));
        }

        if (Entries.IsEmpty())
        {
            ImGuiX::Notifications::NotifyWarning("No assets to open.");
            return;
        }

        Algo::Sort(Entries, [](const FEntry& A, const FEntry& B)
        {
            return strcmp(*A.Name, *B.Name) < 0;
        });

        PushModal("Open Asset", ImVec2(720.0f, 520.0f),
            [this, Entries = Move(Entries), Filter = ImGuiTextFilter(), Selected = 0, bFocusPending = true]() mutable -> bool
        {
            // Focus the box on the first frame so the modal is type-to-search with no click.
            if (bFocusPending)
            {
                ImGui::SetKeyboardFocusHere();
                bFocusPending = false;
            }

            ImGui::SetNextItemWidth(-1.0f);
            Filter.Draw("##AssetSearch");
            if (!Filter.IsActive())
            {
                const ImVec2 TextPos = ImGui::GetItemRectMin() + ImGui::GetStyle().FramePadding + ImVec2(2.0f, 0.0f);
                ImGui::GetWindowDrawList()->AddText(TextPos, EditorColors::U32(EditorColors::TextMuted()),
                    LE_ICON_FILE_SEARCH " Search assets...");
            }

            // Rebuilt each frame, since the filter changes per keystroke over a few thousand short strings.
            TVector<const FEntry*> Matches;
            Matches.Reserve(Entries.Num());
            for (const FEntry& Entry : Entries)
            {
                if (ImGuiX::PassSearchFilter(Filter, *Entry.Name) || ImGuiX::PassSearchFilter(Filter, *Entry.Path))
                {
                    Matches.Add(&Entry);
                }
            }

            if (Matches.IsEmpty())
            {
                Selected = 0;
            }
            else
            {
                Selected = Math::Clamp(Selected, 0, Matches.Num() - 1);
            }

            // Arrows move the selection while focus stays in the text box, so the flow stays keyboard-only.
            bool bScrollToSelected = false;
            if (!Matches.IsEmpty())
            {
                if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true))
                {
                    Selected = (Selected + 1) % Matches.Num();
                    bScrollToSelected = true;
                }
                if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true))
                {
                    Selected = (Selected + Matches.Num() - 1) % Matches.Num();
                    bScrollToSelected = true;
                }
            }

            bool bChosen = !Matches.IsEmpty() && ImGui::IsKeyPressed(ImGuiKey_Enter, false);

            ImGui::Separator();

            const float Scale     = ImGuiX::GetUIScale();
            const float ThumbSize = 32.0f * Scale;
            const float RowPad    = 6.0f * Scale;
            const float RowHeight = ThumbSize + RowPad * 2.0f;

            static const FString GenericAssetIcon = Paths::GetEngineResourceDirectory() + "/Textures/Asset.png";

            const float FooterHeight = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
            if (ImGui::BeginChild("##Results", ImVec2(0.0f, -FooterHeight)))
            {
                // Asking for a thumbnail QUEUES it, so walking every match would hand over the whole project.
                ImGuiListClipper Clipper;
                Clipper.Begin(Matches.Num(), RowHeight);
                if (!Matches.IsEmpty())
                {
                    // The selection can sit outside the visible range, and SetScrollHereY needs a submitted item.
                    Clipper.IncludeItemByIndex(Selected);
                }

                while (Clipper.Step())
                {
                    for (int32 i = Clipper.DisplayStart; i < Clipper.DisplayEnd; ++i)
                    {
                        const FEntry& Entry = *Matches[i];
                        ImGui::PushID(i);

                        const ImVec2 RowMin = ImGui::GetCursorScreenPos();

                        if (ImGui::Selectable("##Row", i == Selected, ImGuiSelectableFlags_AllowDoubleClick,
                                              ImVec2(0.0f, RowHeight)))
                        {
                            Selected = i;
                            bChosen  = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                        }

                        if (i == Selected && bScrollToSelected)
                        {
                            ImGui::SetScrollHereY(0.5f);
                        }

                        // The row is one full-height Selectable, so real widgets on top would steal the hover.
                        ImDrawList* DrawList = ImGui::GetWindowDrawList();

                        // A miss starts the async resolve and draws the generic icon, same as the content browser tiles.
                        ImTextureRef Thumbnail = ImGuiX::ToImTextureRef(GenericAssetIcon);
                        FPackageThumbnail* Ready = Entry.OpenAs == EOpenAs::Package
                            ? CThumbnailManager::Get().GetThumbnailForPackage(Entry.PathName) : nullptr;
                        if (Ready != nullptr)
                        {
                            Thumbnail = ImGuiX::ToImTextureRef(Ready->LoadedImage);
                        }

                        const ImVec2 ThumbMin(RowMin.x + RowPad, RowMin.y + RowPad);
                        DrawList->AddImage(Thumbnail, ThumbMin, ImVec2(ThumbMin.x + ThumbSize, ThumbMin.y + ThumbSize));

                        const float LineHeight = ImGui::GetTextLineHeight();
                        const float TextX      = ThumbMin.x + ThumbSize + RowPad * 2.0f;
                        const float TextTop    = RowMin.y + (RowHeight - LineHeight * 2.0f) * 0.5f;

                        DrawList->AddText(ImVec2(TextX, TextTop),
                                          EditorColors::U32(EditorColors::TextPrimary()), *Entry.Name);
                        FStringView PathText(*Entry.Path, Entry.Path.Len());
                        if (PathText.EndsWith(".lasset"))
                        {
                            PathText.RemoveSuffix(7);
                        }
                        DrawList->AddText(ImVec2(TextX, TextTop + LineHeight),
                                          EditorColors::U32(EditorColors::TextMuted()), PathText.GetData(), PathText.GetData() + PathText.Len());

                        ImGui::PopID();
                    }
                }
            }
            ImGui::EndChild();

            ImGuiX::Text("{} asset(s)", (uint32)Matches.Num());
            ImGui::SameLine();
            ImGui::TextColored(EditorColors::TextMuted(), "  Enter to open, Esc to cancel");

            if (bChosen)
            {
                const FEntry& Chosen = *Matches[Selected];
                switch (Chosen.OpenAs)
                {
                case EOpenAs::Package:
                    OpenAssetEditor(Chosen.GUID);
                    break;
                case EOpenAs::FileEditor:
                    OpenFileEditor(FStringView(*Chosen.Path, Chosen.Path.Len()));
                    break;
                case EOpenAs::ScriptEditor:
                    OpenScriptEditor(FStringView(*Chosen.DiskPath, Chosen.DiskPath.Len()));
                    break;
                }
                return true;
            }

            return ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        });
    }

    void FEditorUI::LaunchTracyProfiler()
    {
        const FString& EngineRoot = Paths::GetEngineInstallDirectory();
        if (EngineRoot.IsEmpty())
        {
            ImGuiX::Notifications::NotifyError("Cannot locate Tracy: the engine install directory is unresolved.");
            return;
        }

        const FString FullPath = EngineRoot + "/External/Tracy/tracy-profiler.exe";

        // ShellExecute on a missing exe reports nothing, which is how this looked like it worked.
        if (!Filesystem::Exists(FullPath))
        {
            LOG_ERROR("Tracy profiler not found at '{}'.", *FullPath);
            ImGuiX::Notifications::NotifyError("Tracy not found at {0}", FullPath);
            return;
        }

        // LaunchProcess returns the system error, so a failed launch can say why.
        const int Result = Platform::LaunchProcess(UTF8_TO_TCHAR(*FullPath));
        if (Result != 0)
        {
            LOG_ERROR("Failed to launch Tracy at '{}' (system error {}).", *FullPath, Result);
            ImGuiX::Notifications::NotifyError("Failed to launch Tracy (system error {0}).", Result);
            return;
        }

        ImGuiX::Notifications::NotifySuccess("Tracy profiler launched.");
    }

    void FEditorUI::SaveActiveTool()
    {
        if (LastActiveTool == nullptr)
        {
            ImGuiX::Notifications::NotifyWarning("Nothing to save: no editor is focused.");
            return;
        }

        // The tool's own OnSave reports the result, so a second notification would just duplicate it.
        LastActiveTool->OnSave();
    }

    void FEditorUI::QuitWithoutPrompt()
    {
        bQuitWithoutPrompt = true;
        constexpr int32 QuitDelayFrames = 3;
        PendingQuitFrames = QuitDelayFrames;
    }

    FEditorUI::FSaveAllResult FEditorUI::SaveAllDirtyPackagesSilently()
    {
        FSaveAllResult Result;
        MaterialCompiles.FinishPendingRecompiles();

        // Same routing as Save All, so an open tool still does its type-specific save work.
        for (CPackage* Package : GatherUnsavedPackages())
        {
            if (FEditorTool* Tool = FindToolForPackage(Package))
            {
                Tool->OnSave();
            }
            else if (IsPackageUnsaved(Package))
            {
                (void)CPackage::SavePackage(Package, Package->GetPackagePath());
            }

            if (IsPackageUnsaved(Package))
            {
                Result.FailedPaths.Emplace(*Package->GetPackagePath());
                continue;
            }
            ++Result.Saved;
        }

        return Result;
    }

    void FEditorUI::OpenPropertyMatrix(TVector<FGuid> Assets)
    {
        CreateTool<FPropertyMatrixTool>(this, Move(Assets));
    }

    // Loading migrates an older package only in memory, so each one an older engine wrote is saved back in the current format.
    void FEditorUI::ResaveAllAssets()
    {
        const bool bEngineContentWritable = !Paths::IsInstalledBuild();
        THashSet<FName> Seen;
        TVector<FFixedString> PackagePaths;
        for (const FAssetDataPtr& Data : FAssetRegistry::Get().FindByPredicate([](const FAssetData&) { return true; }))
        {
            const bool bEngineContent = FStringView(*Data->Path, Data->Path.Len()).StartsWith("/Engine/");
            if ((bEngineContentWritable || !bEngineContent) && Seen.TryAdd(FName(Data->Path)))
            {
                PackagePaths.Add(Data->Path);
            }
        }

        const int32 CurrentVersion = Global::GPackageFileLuminaVersion.FileVersion;
        int32 Resaved = 0;
        int32 Failed  = 0;
        FScopedSlowTask Task((float)PackagePaths.Num(), "Resave All Assets", "Checking package versions...");
        for (const FFixedString& Path : PackagePaths)
        {
            Task.EnterProgressFrame(1.0f, *Path);

            TVector<uint8>  Binary;
            FPackageHeader  Header{};
            if (!CPackage::ReadPackageContainer(Path, Binary, Header))
            {
                ++Failed;
                continue;
            }
            if (Header.Version >= CurrentVersion)
            {
                continue;
            }

            CPackage* Package = CPackage::LoadPackage(Path);
            const bool bLoaded = Package != nullptr && Package->FullyLoad();
            MaterialCompiles.FinishPendingRecompiles();
            if (!bLoaded || !CPackage::SavePackage(Package, Path))
            {
                LOG_ERROR("Resave All Assets could not resave '{}', saved by engine version {}.", *Path, Header.Version);
                ++Failed;
                continue;
            }
            ++Resaved;
        }
        LOG_INFO("Resave All Assets rewrote {} of {} packages in engine version {}, and {} failed.", Resaved, PackagePaths.Num(), CurrentVersion, Failed);
    }

    void FEditorUI::SaveAllDirtyPackages()
    {
        MaterialCompiles.FinishPendingRecompiles();
        SavePackages(GatherUnsavedPackages());
    }

    void FEditorUI::OpenSettings(CClass* Page, FStringView Search)
    {
        FSettingsEditorTool* Settings = FindTool<FSettingsEditorTool>();
        if (Settings == nullptr)
        {
            Settings = CreateTool<FSettingsEditorTool>(this);
        }
        Settings->Select(Page, Search);
        FocusTargetWindowName = *Settings->GetToolName();
    }

    void FEditorUI::SavePackages(TVector<CPackage*> Packages)
    {
        Packages.RemoveAll([this](CPackage* Package) { return !IsPackageUnsaved(Package); });

        if (Packages.IsEmpty())
        {
            ImGuiX::Notifications::NotifySuccess("Nothing to save; everything is up to date.");
            return;
        }

        TVector<FString> Paths;
        Paths.Reserve(Packages.Num());
        for (CPackage* Package : Packages)
        {
            Paths.Emplace(*Package->GetPackagePath());
        }
        if (!ConfirmWritable(Move(Paths), [this, Packages] { SavePackages(Packages); }))
        {
            return;
        }

        uint32 Saved  = 0;
        uint32 Failed = 0;
        for (CPackage* Package : Packages)
        {
            // A tool's OnSave carries thumbnail capture and registry notification a raw package write skips.
            if (FEditorTool* Tool = FindToolForPackage(Package))
            {
                Tool->OnSave();
                continue;
            }

            if (CPackage::SavePackage(Package, Package->GetPackagePath()))
            {
                ++Saved;
            }
            else
            {
                ++Failed;
            }
        }

        if (Failed > 0)
        {
            ImGuiX::Notifications::NotifyError("Saved {0} package(s), {1} failed.", Saved, Failed);
        }
        else if (Saved > 0)
        {
            ImGuiX::Notifications::NotifySuccess("Saved {0} package(s).", Saved);
        }
        // Zero saved with no failures means every dirty package belonged to a tool that reported itself.
    }

    void FEditorUI::VerifyDirtyPackages()
    {
        TVector<CPackage*> DirtyPackages = GatherUnsavedPackages();

        TVector<FEditorTool*> FileTools;
        for (FEditorTool* Tool : EditorTools)
        {
            if (Tool != nullptr && Tool->HasUnsavedFileChanges())
            {
                FileTools.Add(Tool);
            }
        }

        if (!DirtyPackages.IsEmpty() || !FileTools.IsEmpty())
        {
            OpenUnsavedChangesDialog(Move(DirtyPackages), Move(FileTools));
        }
    }

    bool FEditorUI::IsPackageUnsaved(const CPackage* Package) const
    {
        // A package awaiting the deferred destroy drain has nothing to save.
        if (Package == nullptr || Package->HasAnyFlag(OF_MarkedDestroy))
        {
            return false;
        }
        if (Package->IsDirty())
        {
            return true;
        }

        const FEditorTool* Tool = FindToolForPackage(Package);
        CWorld* ToolWorld = Tool != nullptr ? Tool->GetWorld() : nullptr;
        return ToolWorld != nullptr && ToolWorld->GetPackage() == Package && !ToolWorld->GetExternalEntityChanges().IsEmpty();
    }

    TVector<CPackage*> FEditorUI::GatherUnsavedPackages() const
    {
        TVector<CPackage*> Packages;
        for (TObjectIterator<CPackage> Itr; Itr; ++Itr)
        {
            CPackage* Package = *Itr;
            if (!Package->HasAnyFlag(OF_MarkedDestroy) && Package->IsDirty())
            {
                Packages.Add(Package);
            }
        }

        for (FEditorTool* Tool : EditorTools)
        {
            CWorld* ToolWorld = Tool != nullptr ? Tool->GetWorld() : nullptr;
            CPackage* WorldPackage = ToolWorld != nullptr ? ToolWorld->GetPackage() : nullptr;
            if (!Algo::Contains(Packages, WorldPackage) && IsPackageUnsaved(WorldPackage))
            {
                Packages.Add(WorldPackage);
            }
        }
        return Packages;
    }

    FEditorTool* FEditorUI::FindToolForPackage(const CPackage* Package) const
    {
        for (const auto& [Asset, Tool] : ActiveAssetTools)
        {
            if (Asset != nullptr && Tool != nullptr && Asset->GetPackage() == Package)
            {
                return Tool;
            }
        }
        for (FEditorTool* Tool : EditorTools)
        {
            if (Tool != nullptr && Tool->GetWorld() != nullptr && Tool->GetWorld()->GetPackage() == Package)
            {
                return Tool;
            }
        }
        return nullptr;
    }

    TVector<FString> FEditorUI::DescribeUnsavedItems(const TVector<FString>& Labels)
    {
        TVector<FString> Lines;
        if (Labels.IsEmpty())
        {
            return Lines;
        }

        const int32 Count = Labels.Num();
        const int32 Listed = Math::Min(Count, MaxListedUnsavedItems);
        Lines.Reserve(Listed + 2);
        Lines.Add(Lumina::Format("{} {} changed", Count, Count == 1 ? "entity" : "entities"));
        for (int32 Index = 0; Index < Listed; ++Index)
        {
            Lines.Add(Labels[Index]);
        }
        if (Count > Listed)
        {
            Lines.Add(Lumina::Format("+{} more", Count - Listed));
        }
        return Lines;
    }

    static void DrawUnsavedItems(const TVector<FString>& Lines)
    {
        if (Lines.IsEmpty())
        {
            return;
        }

        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
        ImGui::Indent();
        ImGui::TextUnformatted(*Lines[0]);
        for (int32 Index = 1; Index < Lines.Num(); ++Index)
        {
            ImGui::BulletText("%s", *Lines[Index]);
        }
        ImGui::Unindent();
        ImGui::PopStyleColor();
    }

    bool FEditorUI::SaveToolBeforeClose(FEditorTool* Tool)
    {
        if (Tool->HasUnsavedFileChanges())
        {
            return Tool->SaveFileChanges();
        }
        Tool->OnSave();
        return !Tool->IsUnsavedDocument();
    }

    void FEditorUI::PromptCloseTools(TVector<FEditorTool*> Tools)
    {
        TVector<FEditorTool*> Unsaved;
        for (FEditorTool* Tool : Tools)
        {
            if (!CanCloseTool(Tool))
            {
                continue;
            }
            if (Tool->IsUnsavedDocument() || Tool->HasUnsavedFileChanges())
            {
                Unsaved.Add(Tool);
            }
            else
            {
                RequestCloseTool(Tool);
            }
        }

        if (Unsaved.IsEmpty())
        {
            return;
        }

        int32 NumLines = Unsaved.Num();
        TVector<TVector<FString>> UnsavedItems;
        UnsavedItems.Reserve(Unsaved.Num());
        for (FEditorTool* Tool : Unsaved)
        {
            UnsavedItems.Add(DescribeUnsavedItems(Tool->GetUnsavedItemLabels()));
            NumLines += UnsavedItems.Last().Num();
        }

        const float DialogHeight = Math::Min(150.0f + 22.0f * (float)NumLines, 420.0f);
        ModalManager.CreateDialogue("Save Changes?", ImVec2(480, DialogHeight), [this, Unsaved = Move(Unsaved), UnsavedItems = Move(UnsavedItems)]() -> bool
        {
            const auto IsOpen = [this](FEditorTool* Tool) { return Algo::Contains(EditorTools, Tool); };

            ImGui::TextUnformatted(Unsaved.Num() == 1 ? "This tab has unsaved changes:" : "These tabs have unsaved changes:");
            ImGui::Spacing();
            for (int32 Index = 0; Index < Unsaved.Num(); ++Index)
            {
                FEditorTool* Tool = Unsaved[Index];
                if (IsOpen(Tool))
                {
                    const FStringView Name(*Tool->GetToolName());
                    const int32 IdStart = Name.Find("###");
                    const FStringView Shown = IdStart == Constants::kIndexNone ? Name : Name.Left(IdStart);
                    ImGui::BulletText("%.*s", Shown.Len(), Shown.GetData());
                    DrawUnsavedItems(UnsavedItems[Index]);
                }
            }
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
            ImGui::TextWrapped("Closing without saving discards edits that only exist in the tab.");
            ImGui::PopStyleColor();

            const char* SaveLabel    = "Save";
            const char* DiscardLabel = "Don't Save";
            const char* CancelLabel  = "Cancel";

            constexpr float MinButtonWidth = 96.0f;
            const float Gap      = ImGui::GetStyle().ItemSpacing.x;
            const float SaveW    = ImGuiX::ButtonWidth(SaveLabel, MinButtonWidth);
            const float DiscardW = ImGuiX::ButtonWidth(DiscardLabel, MinButtonWidth);
            const float CancelW  = ImGuiX::ButtonWidth(CancelLabel, MinButtonWidth);

            const float Remaining = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing();
            if (Remaining > 0.0f)
            {
                ImGui::Dummy(ImVec2(0.0f, Remaining));
            }
            ImGuiX::AlignRight(SaveW + DiscardW + CancelW + Gap * 2.0f);

            if (ImGuiX::ToneButton(SaveLabel, ImGuiX::EButtonTone::Primary, ImVec2(SaveW, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Enter, false))
            {
                for (FEditorTool* Tool : Unsaved)
                {
                    if (!IsOpen(Tool))
                    {
                        continue;
                    }
                    if (SaveToolBeforeClose(Tool))
                    {
                        RequestCloseTool(Tool);
                    }
                    else
                    {
                        ImGuiX::Notifications::NotifyError("'{0}' could not be saved, so it was left open.", *Tool->GetToolName());
                    }
                }
                return true;
            }

            ImGui::SameLine(0.0f, Gap);
            if (ImGuiX::ToneButton(DiscardLabel, ImGuiX::EButtonTone::Danger, ImVec2(DiscardW, 0.0f)))
            {
                for (FEditorTool* Tool : Unsaved)
                {
                    if (IsOpen(Tool))
                    {
                        Tool->DiscardUnsavedEdits();
                        RequestCloseTool(Tool);
                    }
                }
                return true;
            }

            ImGui::SameLine(0.0f, Gap);
            return ImGui::Button(CancelLabel, ImVec2(CancelW, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        });
    }

    void FEditorUI::OpenUnsavedChangesDialog(TVector<CPackage*> Packages, TVector<FEditorTool*> FileTools)
    {
        enum class ESaveState : uint8 { Pending, ReadOnly, Saved, Failed };

        const size_t RowCount = Packages.Num() + FileTools.Num();
        TVector<bool>       Selection(IntCastChecked<int32>(RowCount), true);
        TVector<ESaveState> States(IntCastChecked<int32>(RowCount), ESaveState::Pending);
        TVector<TVector<FString>> RowItems(IntCastChecked<int32>(RowCount));
        for (int32 Index = 0; Index < Packages.Num(); ++Index)
        {
            const FFixedString Path = Packages[Index]->GetPackagePath();
            if (VFS::IsReadOnlyOnDisk(FStringView(*Path, Path.Len())))
            {
                States[Index] = ESaveState::ReadOnly;
            }
            if (FEditorTool* Owner = FindToolForPackage(Packages[Index]))
            {
                RowItems[Index] = DescribeUnsavedItems(Owner->GetUnsavedItemLabels());
            }
        }

        ModalManager.CreateDialogue("Unsaved Changes", ImVec2(560, 380),
            [this, Packages = Move(Packages), FileTools = Move(FileTools), Selection = Move(Selection), States = Move(States), RowItems = Move(RowItems)]() mutable -> bool
        {
            const uint32 NumPackageRows = (uint32)Packages.Num();
            const uint32 NumPackages = (uint32)(Packages.Num() + FileTools.Num());
            uint32 NumSelected = 0;
            for (bool bSelected : Selection)
            {
                NumSelected += bSelected ? 1 : 0;
            }

            if (NumPackages == 1)
            {
                ImGui::TextUnformatted("1 item has unsaved changes.");
            }
            else
            {
                ImGuiX::Text("{} items have unsaved changes.", NumPackages);
            }
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
            ImGui::TextUnformatted("Save them before the editor closes?");
            ImGui::PopStyleColor();
            if (Algo::AnyOf(States, [](ESaveState State) { return State == ESaveState::ReadOnly; }))
            {
                ImGui::TextColored(EditorColors::Warning(), LE_ICON_LOCK " Read-only files cannot be saved until they are made writable.");
            }
            ImGui::Spacing();

            const float FooterHeight = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y * 2.0f;
            constexpr ImGuiTableFlags TableFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter
                | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY;

            if (ImGui::BeginTable("##UnsavedPackages", 3, TableFlags, ImVec2(0.0f, -FooterHeight)))
            {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("##Select", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, ImGui::GetFrameHeight());
                ImGui::TableSetupColumn("Package",  ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Status",   ImGuiTableColumnFlags_WidthFixed, ImGuiX::ButtonWidth(LE_ICON_LOCK_OPEN_VARIANT " Make Writable"));

                ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
                ImGui::TableSetColumnIndex(0);
                bool bCheckAll = false;
                if (ImGuiX::SelectAllCheckbox("##SelectAll", NumSelected, NumPackages, bCheckAll))
                {
                    for (uint32 Index = 0; Index < NumPackages; ++Index)
                    {
                        if (States[Index] == ESaveState::Pending)
                        {
                            Selection[Index] = bCheckAll;
                        }
                    }
                }
                ImGui::TableSetColumnIndex(1);
                ImGui::TableHeader("Package");
                ImGui::TableSetColumnIndex(2);
                ImGui::TableHeader("Status");

                for (uint32 Index = 0; Index < NumPackages; ++Index)
                {
                    const bool bToolRow = Index >= NumPackageRows;
                    CPackage* Package = bToolRow ? nullptr : Packages[Index];
                    FEditorTool* FileTool = bToolRow ? FileTools[Index - NumPackageRows] : nullptr;
                    const FString RowName = bToolRow ? FString(*FileTool->GetToolName()) : FString(*Package->GetName());
                    const FString RowPath = bToolRow ? FString(*FileTool->GetAssetVirtualPath()) : FString(*Package->GetPackagePath());
                    const bool bLocked = States[Index] == ESaveState::Saved || States[Index] == ESaveState::Failed;

                    ImGui::TableNextRow();
                    ImGui::PushID((int)Index);

                    // Submitted before the checkbox, since an overlapping item only wins the click when it comes later.
                    ImGui::TableSetColumnIndex(1);
                    ImGui::AlignTextToFramePadding();
                    if (ImGui::Selectable(*RowName, false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap) && !bLocked)
                    {
                        Selection[Index] = !Selection[Index];
                    }
                    ImGuiX::TextTooltip("{}", RowPath);
                    ImGui::SameLine();
                    ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
                    ImGui::TextUnformatted(*RowPath);
                    ImGui::PopStyleColor();
                    DrawUnsavedItems(RowItems[Index]);

                    ImGui::TableSetColumnIndex(0);
                    ImGui::BeginDisabled(bLocked);
                    ImGui::Checkbox("##Select", &Selection[Index]);
                    ImGui::EndDisabled();

                    ImGui::TableSetColumnIndex(2);
                    switch (States[Index])
                    {
                    case ESaveState::Saved:
                        ImGui::TextColored(EditorColors::Success(), LE_ICON_CHECK " Saved");
                        break;
                    case ESaveState::Failed:
                        ImGui::TextColored(EditorColors::Danger(), LE_ICON_ALERT_CIRCLE_OUTLINE " Failed");
                        break;
                    case ESaveState::ReadOnly:
                        if (Package != nullptr && ImGui::SmallButton(LE_ICON_LOCK_OPEN_VARIANT " Make Writable"))
                        {
                            const FFixedString Path = Package->GetPackagePath();
                            if (VFS::MakeWritable(FStringView(*Path, Path.Len())))
                            {
                                States[Index] = ESaveState::Pending;
                            }
                        }
                        ImGuiX::TextTooltip("{}", "Read-only on disk, so it cannot be saved. Click to make it writable.");
                        break;
                    default:
                        ImGui::TextColored(EditorColors::TextMuted(), "Modified");
                        break;
                    }

                    ImGui::PopID();
                }
                ImGui::EndTable();
            }

            ImGui::Spacing();
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%u of %u selected", NumSelected, NumPackages);

            // ImGui has no mnemonic escaping, so a doubled ampersand reached the screen literally.
            const char* SaveLabel    = "Save & Exit";
            const char* DiscardLabel = "Don't Save";
            const char* CancelLabel  = "Cancel";

            constexpr float MinButtonWidth = 96.0f;
            const float Gap      = ImGui::GetStyle().ItemSpacing.x;
            const float SaveW    = ImGuiX::ButtonWidth(SaveLabel, MinButtonWidth);
            const float DiscardW = ImGuiX::ButtonWidth(DiscardLabel, MinButtonWidth);
            const float CancelW  = ImGuiX::ButtonWidth(CancelLabel, MinButtonWidth);

            ImGui::SameLine();
            ImGuiX::AlignRight(SaveW + DiscardW + CancelW + Gap * 2.0f);

            bool bShouldClose = false;
            bool bCancel      = ImGui::IsKeyPressed(ImGuiKey_Escape, false);

            ImGui::BeginDisabled(NumSelected == 0);
            const bool bSave = ImGuiX::ToneButton(SaveLabel, ImGuiX::EButtonTone::Primary, ImVec2(SaveW, 0.0f))
                || (NumSelected > 0 && ImGui::IsKeyPressed(ImGuiKey_Enter, false));
            ImGui::EndDisabled();
            if (bSave)
            {
                // A failure keeps the dialog up with the row marked, so the user can pick another action.
                bool bAllSaved = true;
                for (uint32 Index = 0; Index < NumPackages; ++Index)
                {
                    if (!Selection[Index] || States[Index] == ESaveState::Saved)
                    {
                        continue;
                    }
                    if (States[Index] == ESaveState::ReadOnly)
                    {
                        bAllSaved = false;
                        continue;
                    }
                    bool bSaved = false;
                    if (Index >= NumPackageRows)
                    {
                        bSaved = FileTools[Index - NumPackageRows]->SaveFileChanges();
                    }
                    else if (FEditorTool* Owner = FindToolForPackage(Packages[Index]))
                    {
                        bSaved = SaveToolBeforeClose(Owner);
                    }
                    else
                    {
                        bSaved = CPackage::SavePackage(Packages[Index], Packages[Index]->GetPackagePath());
                    }
                    States[Index] = bSaved ? ESaveState::Saved : ESaveState::Failed;
                    bAllSaved &= bSaved;
                }
                bShouldClose = bAllSaved;
            }

            ImGui::SameLine(0.0f, Gap);
            if (ImGuiX::ToneButton(DiscardLabel, ImGuiX::EButtonTone::Danger, ImVec2(DiscardW, 0.0f)))
            {
                bShouldClose = true;
            }

            ImGui::SameLine(0.0f, Gap);
            bCancel |= ImGui::Button(CancelLabel, ImVec2(CancelW, 0.0f));
            if (bCancel)
            {
                FApplication::CancelExit();
                bVerifyingDirtyPackages = false;
                bShouldClose = true;
            }

            return bShouldClose;
        }, true, false);
    }

    uint32 FEditorUI::CountDirtyPackages() const
    {
        uint32 Count = 0;
        for (TObjectIterator<CPackage> Itr; Itr; ++Itr)
        {
            CPackage* Package = *Itr;

            // A package awaiting the destroy drain cannot be saved, so counting it would claim phantom work.
            if (Package->HasAnyFlag(OF_MarkedDestroy) || !Package->IsDirty())
            {
                continue;
            }
            ++Count;
        }

        return Count;
    }

    void FEditorUI::DrawTitleBarMenu(const FUpdateContext& UpdateContext)
    {
        DirtyPackageScanCountdown -= (float)UpdateContext.GetDeltaTime();
        if (DirtyPackageScanCountdown <= 0.0f)
        {
            DirtyPackageScanCountdown = DirtyPackageScanInterval;
            DirtyPackageCount = CountDirtyPackages();
        }

        const float Scale     = ImGuiX::GetUIScale();
        const float RowHeight = ImGuiX::FApplicationTitleBar::GetContentRowHeight();
        const float BarHeight = ImGui::GetWindowHeight();
        const float IconSize  = ImFloor(RowHeight * 1.5f);

        if (!bLuminaIconResolved)
        {
            LuminaIconTexture = ImGuiX::ToImTextureRef(Paths::GetEngineResourceDirectory() + "/Textures/Lumina.png");
            bLuminaIconResolved = true;
        }
        const float RowY = ImGui::GetCursorPosY();
        ImGui::SetCursorPosY(ImFloor((BarHeight - IconSize) * 0.5f));
        ImGui::Image(LuminaIconTexture, ImVec2(IconSize, IconSize));
        ImGui::SetCursorPosY(RowY);

        ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Small);
        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::WithAlpha(EditorColors::TextDim(), 0.6f));
        ImGuiX::Text("v{}", LUMINA_VERSION);
        ImGui::PopStyleColor();
        ImGuiX::Font::PopFont();
        ImGuiX::TextTooltip("Lumina {}, {} build", LUMINA_VERSION, LUMINA_CONFIGURATION_NAME);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImFloor(ImVec2(12.0f * Scale, 10.0f * Scale)));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImFloor(ImVec2(8.0f * Scale, 8.0f * Scale)));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f * Scale);

        ImGui::PushStyleColor(ImGuiCol_PopupBg, EditorColors::Lighten(EditorColors::TitleBg(), 0.02f));
        ImGui::PushStyleColor(ImGuiCol_Border, EditorColors::WithAlpha(EditorColors::Border(), 0.35f));
        ImGui::PushStyleColor(ImGuiCol_Separator, EditorColors::WithAlpha(EditorColors::Border(), 0.3f));
        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextPrimary());
        ImGui::PushStyleColor(ImGuiCol_Header, EditorColors::WithAlpha(EditorColors::Accent(), 0.22f));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, EditorColors::WithAlpha(EditorColors::Accent(), 0.32f));

        const ImVec2 MenuMinSize(200.0f * Scale, 0.0f);
        const ImVec2 MenuMaxSize(FLT_MAX, FLT_MAX);
        ImGui::SetNextWindowSizeConstraints(MenuMinSize, MenuMaxSize);
        DrawFileMenu();
        ImGui::SetNextWindowSizeConstraints(MenuMinSize, MenuMaxSize);
        DrawProjectMenu();
        ImGui::SetNextWindowSizeConstraints(MenuMinSize, MenuMaxSize);
        DrawToolsMenu();
        ImGui::SetNextWindowSizeConstraints(MenuMinSize, MenuMaxSize);
        DrawHelpMenu();

        ImGui::PopStyleColor(6);
        ImGui::PopStyleVar(3);

        // Sized from what is left over, so a long name clips only when it genuinely runs out of window.
        if (Global::GEditorEngine->HasLoadedProject())
        {
            const float DividerX   = ImFloor(ImGui::GetCursorScreenPos().x);
            const float DividerTop = ImGui::GetWindowPos().y + ImFloor((BarHeight - RowHeight) * 0.5f);
            ImGui::GetWindowDrawList()->AddLine(ImVec2(DividerX, DividerTop), ImVec2(DividerX, DividerTop + RowHeight),
                                                EditorColors::U32(EditorColors::WithAlpha(EditorColors::Border(), 0.45f)));
            ImGui::Dummy(ImVec2(1.0f, RowHeight));

            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
            ImGuiX::Text("{}", Global::GEditorEngine->GetProjectName());
            ImGui::PopStyleColor();

            if (DirtyPackageCount > 0)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::Warning());
                ImGuiX::Text(LE_ICON_CIRCLE_MEDIUM "{} unsaved", DirtyPackageCount);
                ImGui::PopStyleColor();
                ImGuiX::TextTooltip("{} package(s) with unsaved changes. Ctrl+Shift+S saves all of them.", DirtyPackageCount);
            }
        }
    }
    
    void FEditorUI::UpdateTitleBarStats(const FUpdateContext& UpdateContext)
    {
        const float DeltaSeconds     = (float)UpdateContext.GetDeltaTime();
        const float CurrentFrameTime = DeltaSeconds * 1000.0f;

        // Weighted by how long the frame took rather than by the frame merely happening.
        auto WeightFor = [DeltaSeconds](float TimeConstantSeconds) -> float
        {
            if (TimeConstantSeconds <= 0.0f || DeltaSeconds <= 0.0f)
            {
                return 1.0f;
            }

            return 1.0f - Math::Exp(-DeltaSeconds / TimeConstantSeconds);
        };

        // The mean of a reciprocal is not the reciprocal of the mean, so average frame time and invert.
        SmoothedFrameTime = (SmoothedFrameTime <= 0.0f)
            ? CurrentFrameTime
            : SmoothedFrameTime + (CurrentFrameTime - SmoothedFrameTime) * WeightFor(FrameTimeSmoothingSeconds);

        SmoothedFPS = (SmoothedFrameTime > 0.0f) ? 1000.0f / SmoothedFrameTime : 0.0f;

        const double NowSeconds = PlatformTime::Seconds();
        const double SinceSample = NowSeconds - LastStatsSampleSeconds;
        if (LastStatsSampleSeconds >= 0.0 && SinceSample < StatsSampleSeconds)
        {
            return;
        }

        LastStatsSampleSeconds = NowSeconds;
        const float SampleWeight = 1.0f - Math::Exp(-(float)Math::Min(SinceSample, 10.0) / MemorySmoothingSeconds);

        const float MemoryMiB = (float)Platform::GetProcessMemoryUsageBytes() / float(Constants::kMiB);
        SmoothedMemoryMiB = (SmoothedMemoryMiB <= 0.0f)
            ? MemoryMiB
            : SmoothedMemoryMiB + (MemoryMiB - SmoothedMemoryMiB) * SampleWeight;

        // Host-visible heaps are system RAM already counted in the working set, so they would double-count.
        RHI::FGPUMemoryStats GPUStats;
        RHI::GetGPUMemoryStats(GPUStats);

        uint64 GPUUsedBytes = 0;
        uint64 GPUBudgetBytes = 0;
        for (const RHI::FGPUMemoryHeapStats& Heap : GPUStats.Heaps)
        {
            if (Heap.bDeviceLocal)
            {
                GPUUsedBytes   += Heap.UsageBytes;
                GPUBudgetBytes += Heap.BudgetBytes;
            }
        }

        constexpr float BytesPerMiB = float(Constants::kMiB);
        const float GPUMemoryMiB = (float)GPUUsedBytes / BytesPerMiB;
        SmoothedGPUMemoryMiB = (SmoothedGPUMemoryMiB <= 0.0f)
            ? GPUMemoryMiB
            : SmoothedGPUMemoryMiB + (GPUMemoryMiB - SmoothedGPUMemoryMiB) * SampleWeight;
        GPUMemoryBudgetMiB = (float)GPUBudgetBytes / BytesPerMiB;

        auto FormatMemory = [](float MiB) -> TFixedString<48>
        {
            TFixedString<48> Result;
            if (MiB >= 1024.0f)
            {
                FormatTo(Result, "{:.1f} GiB", MiB / 1024.0f);
            }
            else
            {
                FormatTo(Result, "{:.0f} MiB", MiB);
            }
            return Result;
        };

        FTitleBarStats& Stats = TitleStats;
        Stats.Entries[0] = { "FPS", "Frame rate, smoothed." };
        FormatTo(Stats.Entries[0].Value, "{:.0f}", SmoothedFPS);

        Stats.Entries[1] = { "Frame", "Frame time, smoothed." };
        FormatTo(Stats.Entries[1].Value, "{:.2f} ms", SmoothedFrameTime);

        Stats.Entries[2] = { "Objects", "Live CObjects." };
        FormatTo(Stats.Entries[2].Value, "{}", Object::Internal::GetNumAliveObjects());

        Stats.Entries[3] = { "RAM", "Process working set (matches Task Manager), smoothed." };
        Stats.Entries[3].Value = FormatMemory(SmoothedMemoryMiB);

        Stats.Entries[4] = { "VRAM", "Device-local GPU memory in use against the driver's budget for this process, smoothed. "
                                     "Includes memory other processes forced us to share." };
        if (GPUMemoryBudgetMiB >= 1024.0f)
        {
            FormatTo(Stats.Entries[4].Value, "{:.1f} / {:.1f} GiB", SmoothedGPUMemoryMiB / 1024.0f, GPUMemoryBudgetMiB / 1024.0f);
        }
        else if (GPUMemoryBudgetMiB > 0.0f)
        {
            FormatTo(Stats.Entries[4].Value, "{:.0f} / {:.0f} MiB", SmoothedGPUMemoryMiB, GPUMemoryBudgetMiB);
        }
        else
        {
            Stats.Entries[4].Value = FormatMemory(SmoothedGPUMemoryMiB);
        }

        const float Scale = ImGuiX::GetUIScale();
        Stats.LabelGap = 5.0f * Scale;
        Stats.EntryGap = 16.0f * Scale;

        // One gap of slack, since the strings change width and a pixel short clips the last character.
        Stats.Width = Stats.EntryGap * (float)(std::size(Stats.Entries) - 1) + ImGui::GetStyle().ItemSpacing.x;
        for (const FTitleBarStat& Stat : Stats.Entries)
        {
            Stats.Width += ImGui::CalcTextSize(Stat.Label).x + Stats.LabelGap + ImGui::CalcTextSize(*Stat.Value).x;
        }
    }

    void FEditorUI::DrawTitleBarInfoStats(const FTitleBarStats& Stats)
    {
        bool bFirst = true;
        for (const FTitleBarStat& Stat : Stats.Entries)
        {
            if (!bFirst)
            {
                ImGui::SameLine(0.0f, Stats.EntryGap);
            }
            bFirst = false;

            ImGui::BeginGroup();
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
            ImGui::TextUnformatted(Stat.Label);
            ImGui::PopStyleColor();
            ImGui::SameLine(0.0f, Stats.LabelGap);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::WithAlpha(EditorColors::TextPrimary(), 0.78f));
            ImGui::TextUnformatted(*Stat.Value);
            ImGui::PopStyleColor();
            ImGui::EndGroup();
            ImGuiX::TextTooltip("{}", Stat.Tooltip);
        }
    }

    void FEditorUI::DrawFileMenu()
    {
        if (!ImGui::BeginMenu("File"))
        {
            return;
        }
        // Mirrors the Ctrl+S the focused tool handles, so the menu and shortcut do the same thing.
        ImGui::BeginDisabled(LastActiveTool == nullptr);
        if (ImGui::MenuItem(LE_ICON_ZIP_DISK " Save", "Ctrl+S"))
        {
            SaveActiveTool();
        }
        ImGui::EndDisabled();

        if (ImGui::MenuItem(LE_ICON_ZIP_DISK " Save All", "Ctrl+Shift+S"))
        {
            SaveAllDirtyPackages();
        }
        if (ImGui::MenuItem(LE_ICON_ZIP_DISK " Resave All Assets"))
        {
            ResaveAllAssets();
        }
        ImGui::SetItemTooltip("Saves every asset an older engine wrote in the current format, so a future engine can still read it.");

        ImGui::Separator();

        // Read from the binding rather than written out, so rebinding the chord relabels the menu with it.
        const FString ReloadChord = GetDefault<CEditorSettings>()->ReloadScriptsHotkey.GetDisplayName();
        if (ImGui::MenuItem(LE_ICON_LANGUAGE_CSHARP " Recompile C# Assemblies", *ReloadChord))
        {
            DotNet::RequestScriptReload();
        }

        ImGui::Separator();

        DrawToolMenuItem(GSettingsPanel);

        if (ImGui::BeginMenu(LE_ICON_ROTATE_LEFT " Recent"))
        {
            auto Recents = PruneMissingRecents();
            bool bAny = false;
            for (const auto& Item : Recents)
            {
                bAny = true;

                const FString DisplayName = DisplayNameFromLprojPath(Item);
                if (ImGui::MenuItem(*DisplayName, *Item))
                {
                    Global::GEditorEngine->LoadProject(FStringView(*Item, Item.Len()));
                    OnProjectLoaded();
                }
            }

            if (!bAny)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
                ImGui::TextUnformatted("(none)");
                ImGui::PopStyleColor();
            }

            ImGui::EndMenu();
        }

        ImGui::Separator();

        if (ImGui::BeginMenu(LE_ICON_HAMMER " Shaders"))
        {
            if (ImGui::MenuItem(LE_ICON_MATERIAL_DESIGN " Recompile Default Material", "F5"))
            {
                CMaterial::CreateDefaultMaterial();
            }

            if (ImGui::MenuItem(LE_ICON_FOLDER " Open Shaders Directory"))
            {
                Platform::LaunchURL(UTF8_TO_TCHAR(*Paths::GetEngineShadersDirectory()));
            }
            
            ImGui::EndMenu();
        }

        ImGui::Separator();

        if (ImGui::MenuItem(LE_ICON_DOOR_OPEN " Exit", "Alt+F4"))
        {
			FApplication::RequestExit();
        }

        ImGui::EndMenu();
    }

    void FEditorUI::DrawProjectMenu()
    {
        if (!ImGui::BeginMenu("Project"))
        {
            return;
        }
        
        if (ImGui::MenuItem(LE_ICON_FOLDER_PLUS " New Project..."))
        {
            NewProjectDialog();
        }
    
        ImGui::Separator();

        // Packaging compiles the game target, which an installed build has no sources or toolchain for.
        if (Paths::IsInstalledBuild())
        {
            ImGui::BeginDisabled();
            ImGui::MenuItem(LE_ICON_PACKAGE_VARIANT " Package Project...");
            ImGui::EndDisabled();
            ImGui::SetItemTooltip("Packaging a game needs a source build of the engine.");
        }
        else
        {
            DrawToolMenuItem(GPackagerPanel);
        }

        ImGui::EndMenu();
    }

    void FEditorUI::DrawToolsMenu()
    {
        if (!ImGui::BeginMenu("Tools"))
        {
            return;
        }

        ImGui::TextColored(EditorColors::TextDim(), "Workspace");
        ImGui::Separator();

        DrawToolMenuItem(GTerminalPanel);
        if (ImGui::MenuItem(LE_ICON_CODE_BRACES " Code", nullptr, IsToolActive<FCodeWorkspaceTool>()))
        {
            if (FCodeWorkspaceTool* Workspace = FindTool<FCodeWorkspaceTool>())
            {
                PromptCloseTools({ Workspace });
            }
            else
            {
                OpenCodeWorkspace();
            }
        }

        ImGui::Spacing();

        ImGui::TextColored(EditorColors::TextDim(), "Debug Windows");
        ImGui::Separator();

        for (const FToolPanel& Panel : GDebugToolPanels)
        {
            DrawToolMenuItem(Panel);
        }

        // Plugin-contributed standalone tools (see FToolsMenuRegistry). Section is hidden when empty.
        if (!FToolsMenuRegistry::Get().IsEmpty())
        {
            ImGui::Spacing();
            ImGui::TextColored(EditorColors::TextDim(), "Plugins");
            ImGui::Separator();

            for (const FToolsMenuEntry& Entry : FToolsMenuRegistry::Get().GetEntries())
            {
                const bool bActive = Entry.IsActive ? Entry.IsActive() : false;
                if (ImGui::MenuItem(*Entry.Label, nullptr, bActive) && Entry.OnToggle)
                {
                    Entry.OnToggle();
                }
            }
        }

        ImGui::Spacing();

        ImGui::TextColored(EditorColors::TextDim(), "ImGui Tools");
        ImGui::Separator();
        
        ImGui::MenuItem(LE_ICON_WINDOW_OPEN " ImGui Style Editor", nullptr, &bShowImGuiStyleEditor);
        ImGui::MenuItem(LE_ICON_WINDOW_OPEN " ImGui Demo", nullptr, &bShowDearImGuiDemoWindow);
        ImGui::MenuItem(LE_ICON_CHART_BAR " ImPlot Demo", nullptr, &bShowImPlotDemoWindow);
        
        ImGui::Spacing();
        
        ImGui::TextColored(EditorColors::TextDim(), "External Tools");
        ImGui::Separator();
        
        if (ImGui::MenuItem(LE_ICON_WATCH " Tracy Profiler", "F7"))
        {
            LaunchTracyProfiler();
        }
        
        if (ImGui::BeginMenu(LE_ICON_CAMERA " Screenshot"))
        {
            if (ImGui::MenuItem("Save PNG (Tonemapped)", "F9"))
            {
                Screenshot::CaptureActiveWorld(Screenshot::ECaptureSource::FinalLDR);
            }
            if (ImGui::MenuItem("Save HDR (Linear)", "Shift+F9"))
            {
                Screenshot::CaptureActiveWorld(Screenshot::ECaptureSource::SceneHDR);
            }
            ImGui::Separator();
            if (ImGui::MenuItem(LE_ICON_FOLDER " Open Screenshots Folder"))
            {
                FString Folder = Screenshot::GetScreenshotDirectory();
                Paths::CreateDirectories(FStringView(*Folder, Folder.Len()));
                Platform::LaunchURL(UTF8_TO_TCHAR(*Folder));
            }
            ImGui::EndMenu();
        }

        ImGui::Spacing();
        
        ImGui::TextColored(EditorColors::TextDim(), "Settings");
        ImGui::Separator();
        
        if (ImGui::BeginMenu(LE_ICON_PALETTE " Theme"))
        {
            if (ImGui::MenuItem("Dark", nullptr, true))  // Currently selected
            {
                // Apply dark theme
            }
            
            if (ImGui::MenuItem("Light", nullptr, false))
            {
                // Apply light theme
            }
            
            if (ImGui::MenuItem("Custom...", nullptr, false))
            {
                // Open theme editor
            }
            
            ImGui::EndMenu();
        }
        
        ImGui::EndMenu();
    }

    void FEditorUI::DrawHelpMenu()
    {
        if (!ImGui::BeginMenu("Help"))
        {
            return;
        }

        if (ImGui::MenuItem(LE_ICON_GROUP " Discord"))
        {
            Platform::LaunchURL(TEXT("https://discord.gg/UhTmzB8UdY"));
        }

        if (ImGui::BeginMenu(LE_ICON_BOOK " Documentation"))
        {
            if (ImGui::MenuItem(LE_ICON_GROUP " Lumina"))
            {
                Platform::LaunchURL(TEXT("https://luminagameengine.com/"));
            }

            ImGui::EndMenu();
        }
    
        if (ImGui::MenuItem(LE_ICON_ACCOUNT_QUESTION " Tutorials"))
        {
            Platform::LaunchURL(TEXT("https://luminagameengine.com"));
        }
    
        ImGui::Separator();

        if (ImGui::MenuItem(LE_ICON_GITHUB " GitHub Repository"))
        {
            Platform::LaunchURL(TEXT("https://github.com/MrDrElliot/LuminaEngine"));
        }
    
        if (ImGui::MenuItem(LE_ICON_BUG " Report Issue"))
        {
            Platform::LaunchURL(TEXT("https://github.com/MrDrElliot/LuminaEngine/issues"));
        }

        ImGui::Separator();

        if (ImGui::MenuItem(LE_ICON_PATREON " Support Lumina on Patreon"))
        {
            Platform::LaunchURL(TEXT("https://www.patreon.com/c/DrElliot"));
        }

        ImGui::Separator();
        
        // About + Contributors are now tabs of the same tool, so a single menu entry covers both.
        DrawToolMenuItem(GAboutPanel);

        ImGui::EndMenu();
    }

    void FEditorUI::OpenProjectDialog()
    {
        ModalManager.CreateDialogue("Open Project", ImVec2(720, 560), [this] () -> bool
        {
            bool bShouldClose = false;

            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::MediumBold);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextPrimary());
            ImGui::TextUnformatted(LE_ICON_FOLDER_OPEN " Open Project");
            ImGui::PopStyleColor();
            ImGuiX::Font::PopFont();
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            // The primary action, Create New Project.
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14, 12));
            if (SchemeButton(LE_ICON_FOLDER_PLUS "  Create New Project", ImVec2(-1, 0), kButtonPrimary))
            {
                DeferShowDialog([this] { NewProjectDialog(); });
                bShouldClose = true;
            }
            ImGui::PopStyleVar(2);

            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
            ImGui::BeginChild("##ProjectListBody", ImVec2(0, -52), false);
            {
                // Recent projects.
                DrawSectionHeader("RECENT PROJECTS");

                // Prunes a deleted project folder and a legacy name-only entry in one pass.
                auto Recents = PruneMissingRecents();

                bool bAnyRecent = false;
                FString PendingRemove;
                FFixedString PendingLoad;
                for (const auto& Entry : Recents)
                {
                    if (Entry.Find(".lproject") == Constants::kIndexNone)
                    {
                        continue;
                    }
                    bAnyRecent = true;

                    const FString DisplayName = DisplayNameFromLprojPath(Entry);
                    bool bCloseClicked = false;
                    const bool bClicked = DrawProjectRow(
                        LE_ICON_FOLDER,
                        *DisplayName,
                        *Entry,
                        EditorColors::AccentAlt(),
                        /*bCompact=*/false,
                        /*bShowClose=*/true,
                        &bCloseClicked);

                    if (bClicked)
                    {
                        PendingLoad = *Entry;
                    }
                    if (bCloseClicked)
                    {
                        PendingRemove = Entry;
                    }
                }

                if (!bAnyRecent)
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 8.0f);
                    ImGui::TextUnformatted("No recent projects yet.");
                    ImGui::PopStyleColor();
                }

                if (!PendingRemove.IsEmpty())
                {
                    RemoveRecentProject(PendingRemove);
                }
                if (!PendingLoad.IsEmpty())
                {
                    Global::GEditorEngine->LoadProject(PendingLoad);
                    OnProjectLoaded();
                    bShouldClose = true;
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();

            // Footer with Browse and Cancel.
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);

            if (ImGui::Button(LE_ICON_FOLDER_OPEN "  Browse for project file...", ImVec2(260, 30)))
            {
                FFixedString Project;
                if (Platform::OpenFileDialogue(
                        Project,
                        "Open Project",
                        "Lumina Project (*.lproject)\0*.lproject\0All Files (*.*)\0*.*\0",
                        nullptr))
                {
                    Global::GEditorEngine->LoadProject(Project);
                    OnProjectLoaded();
                    bShouldClose = true;
                }
            }

            ImGui::SameLine(ImGui::GetContentRegionAvail().x - 116);

            if (SchemeButton("Cancel", ImVec2(120, 30), kButtonNeutralDim))
            {
                bShouldClose = true;
            }

            ImGui::PopStyleVar();

            return bShouldClose;
        }, true, false);
    }

    void FEditorUI::NewProjectDialog()
    {
        NewProjectError.Reset();
        ModalManager.CreateDialogue("New Project", ImVec2(720, 600), [this] () -> bool
        {
            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::MediumBold);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextPrimary());
            ImGui::TextUnformatted(LE_ICON_FOLDER_PLUS " Create New Project");
            ImGui::PopStyleColor();
            ImGuiX::Font::PopFont();
            ImGui::Spacing();
            ImGui::Separator();

            // Scrollable body so the footer stays pinned.
            ImGui::BeginChild("##NewProjBody", ImVec2(0, -52), false);

            DrawSectionHeader("TEMPLATE");
            if (Paths::IsInstalledBuild())
            {
                DrawProjectRow(
                    LE_ICON_CUBE,
                    "Blank Project",
                    "C# scripts and content. Opens straight away, with nothing to build.",
                    kProjDialogAccentBlue,
                    /*bCompact=*/false);
            }
            else
            {
                DrawProjectRow(
                    LE_ICON_CUBE,
                    "Blank Project (C++)",
                    "Empty C++ module + C# scripting. F5 in the generated .slnx launches the editor with the project loaded.",
                    kProjDialogAccentBlue,
                    /*bCompact=*/false);
            }

            DrawSectionHeader("PROJECT NAME");
            ImGui::PushStyleColor(ImGuiCol_FrameBg,        ImVec4(0.15f, 0.15f, 0.18f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.20f, 0.20f, 0.25f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_FrameBgActive,  ImVec4(0.25f, 0.25f, 0.30f, 1.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 8.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
            ImGui::SetNextItemWidth(-1);
            ImGui::InputTextWithHint("##ProjectName", "Project name", NewProjectName, sizeof(NewProjectName));
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(3);

            DrawSectionHeader("LOCATION");
            ImGui::PushStyleColor(ImGuiCol_FrameBg,        ImVec4(0.15f, 0.15f, 0.18f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.20f, 0.20f, 0.25f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_FrameBgActive,  ImVec4(0.25f, 0.25f, 0.30f, 1.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 8.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
            ImGui::SetNextItemWidth(-120);
            ImGui::InputTextWithHint("##ProjectPath", "Folder the project is created in", NewProjectPath, sizeof(NewProjectPath));
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(3);
            ImGui::SameLine();
            // OpenFileDialogue with null filter → folder picker (FOS_PICKFOLDERS).
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
            if (ImGui::Button(LE_ICON_FOLDER " Browse", ImVec2(110, 0)))
            {
                FFixedString File;
                if (Platform::OpenFileDialogue(File, "Select project location"))
                {
                    const int32 Count = Math::Min(File.Len(), static_cast<int32>(sizeof(NewProjectPath) - 1));
                    Memory::Memcpy(NewProjectPath, *File, Count);
                    NewProjectPath[Count] = '\0';
                }
            }
            ImGui::PopStyleVar();

            // Inline error box (red bordered child, matching rename modal).
            if (!NewProjectError.IsEmpty())
            {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorColors::WithAlpha(EditorColors::Danger(), 0.15f));
                ImGui::PushStyleColor(ImGuiCol_Border, EditorColors::WithAlpha(EditorColors::Danger(), 0.40f));
                ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 4.0f);
                ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
                ImGui::BeginChild("##NewProjError", ImVec2(-1, 0),
                    ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                    ImGuiWindowFlags_NoScrollbar);
                ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::Danger());
                ImGui::TextUnformatted(LE_ICON_ALERT_OCTAGON);
                ImGui::SameLine();
                ImGui::TextWrapped("%s", *NewProjectError);
                ImGui::PopStyleColor();
                ImGui::EndChild();
                ImGui::PopStyleVar(2);
                ImGui::PopStyleColor(2);
            }

            ImGui::EndChild();

            // Footer with Back and Create.
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);

            // Deferred so the modal closes cleanly before the next CreateDialogue.
            const bool bBack = SchemeButton(LE_ICON_ARROW_LEFT "  Back", ImVec2(110, 30), kButtonNeutralDim);

            ImGui::SameLine(ImGui::GetContentRegionAvail().x - 156);

            ImGui::BeginDisabled(NewProjectName[0] == '\0' || NewProjectPath[0] == '\0');
            const bool bCreateClicked = SchemeButton(LE_ICON_CHECK "  Create Project", ImVec2(160, 30), kButtonPrimary);
            ImGui::EndDisabled();

            ImGui::PopStyleVar();

            if (bBack)
            {
                DeferShowDialog([this] { OpenProjectDialog(); });
                return true;
            }

            if (bCreateClicked)
            {
                FFixedString ProjectFile;
                if (Global::GEditorEngine->CreateProject(NewProjectName, NewProjectPath, ProjectFile, NewProjectError))
                {
                    PushRecentProject(*ProjectFile);

                    // Its template carries no C++ module, so there is no solution to wait for.
                    if (Paths::IsInstalledBuild())
                    {
                        Global::GEditorEngine->LoadProject(ProjectFile);
                        OnProjectLoaded();
                        return true;
                    }

                    Global::GEditorEngine->GenerateProjectFiles(VFS::Parent(ProjectFile));

                    // Chains into the Project Created dialog, since the editor still has no project loaded.
                    const FString ProjectFileCopy(*ProjectFile, ProjectFile.Len());
                    DeferShowDialog([this, ProjectFileCopy]
                    {
                        ProjectCreatedDialog(FStringView(*ProjectFileCopy, ProjectFileCopy.Len()));
                    });
                    return true;
                }
            }

            return false;
        });
    }

    void FEditorUI::ProjectCreatedDialog(FStringView ProjectFile)
    {
        const FString ProjectFileCopy(ProjectFile.GetData(), ProjectFile.Len());

        // Derive the .slnx path from the .lproject path (sibling file).
        FString SlnPath = ProjectFileCopy;
        {
            const int32 Dot = SlnPath.FindLastOf('.');
            if (Dot != Constants::kIndexNone)
            {
                SlnPath.LeftInline(Dot);
            }
            SlnPath.Append(".slnx");
        }

        ModalManager.CreateDialogue("Project Created", ImVec2(640, 400), [this, ProjectFileCopy, SlnPath] () -> bool
        {
            // Polled each frame; cheap (stat call on local disk).
            const bool bSlnReady = Filesystem::Exists(SlnPath);

            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::MediumBold);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextPrimary());
            ImGui::TextUnformatted(LE_ICON_CHECK_CIRCLE " Project Created");
            ImGui::PopStyleColor();
            ImGuiX::Font::PopFont();
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
            ImGui::TextWrapped(
                "Your project was created. premake is generating its Visual Studio "
                "solution in the background, watch the editor log for output.");
            ImGui::PopStyleColor();

            ImGui::Spacing();

            // Project path callout with a Copy button.
            ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorColors::RowBg());
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 4.0f);
            ImGui::BeginChild("##ProjectPath", ImVec2(-1, 38), true, ImGuiWindowFlags_NoScrollbar);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::AccentAlt());
            ImGui::TextUnformatted(LE_ICON_FOLDER);
            ImGui::PopStyleColor();
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextPrimary());
            ImGui::TextUnformatted(*ProjectFileCopy);
            ImGui::PopStyleColor();
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - 26);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
            if (ImGui::SmallButton(LE_ICON_CONTENT_COPY))
            {
                ImGui::SetClipboardText(*ProjectFileCopy);
                ImGuiX::Notifications::NotifyInfo("Project path copied.");
            }
            ImGui::PopStyleColor(2);
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();

            // Solution-status indicator.
            ImGui::Spacing();
            if (bSlnReady)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.85f, 0.55f, 1.0f));
                ImGui::TextUnformatted(LE_ICON_CHECK " Solution ready.");
                ImGui::PopStyleColor();
            }
            else
            {
                ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
                ImGui::TextUnformatted(LE_ICON_CLOCK_OUTLINE " Waiting for premake to finish...");
                ImGui::PopStyleColor();
            }

            ImGui::Spacing();
            ImGui::Spacing();

            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);

            const float Avail = ImGui::GetContentRegionAvail().x;
            const float BtnH  = 36.0f;
            const float Gap   = 8.0f;
            const float BtnW  = (Avail - Gap * 2.0f) / 3.0f;

            // Reveal in Explorer, always available.
            if (SchemeButton(LE_ICON_FOLDER_OPEN "  Reveal in Explorer", ImVec2(BtnW, BtnH), kButtonNeutral))
            {
                Platform::ShowFileInExplorer(UTF8_TO_TCHAR(*ProjectFileCopy));
            }

            ImGui::SameLine(0.0f, Gap);

            // Close Editor, secondary.
            bool bCloseEditor = false;
            if (SchemeButton(LE_ICON_POWER "  Close Editor", ImVec2(BtnW, BtnH), kButtonNeutral))
            {
                bCloseEditor = true;
            }

            ImGui::SameLine(0.0f, Gap);

            // Open Solution, primary blue, disabled until premake finishes.
            ImGui::BeginDisabled(!bSlnReady);
            bool bOpenSln = false;
            if (SchemeButton(LE_ICON_PLAY "  Open Solution", ImVec2(BtnW, BtnH), kButtonPrimary))
            {
                bOpenSln = true;
            }
            ImGui::EndDisabled();

            ImGui::PopStyleVar();

            if (bOpenSln)
            {
                Platform::LaunchURL(UTF8_TO_TCHAR(*SlnPath));
                FApplication::RequestExit();
                return true;
            }

            if (bCloseEditor)
            {
                FApplication::RequestExit();
                return true;
            }

            return false;
        }, /*bBlocking=*/true, /*bCloseable=*/false);
    }

    bool FEditorUI::TryOpenEditorStartupMap()
    {
        const FString RawEditorStartupMap = GetDefault<CProjectSettings>()->EditorStartupMap.GetPath();
        if (RawEditorStartupMap.IsEmpty())
        {
            LOG_INFO("No Project.EditorStartupMap set; opening no map.");
            return true;   // settled, nothing to wait for
        }

        // Tolerate legacy absolute paths from before the path resolver, same as FEngine::LoadStartupMap.
        const FFixedString EditorStartupMapFixed = VFS::ResolveToVirtualPath(RawEditorStartupMap);
        const FString EditorStartupMap(*EditorStartupMapFixed, EditorStartupMapFixed.Len());

        // A map on disk is invisible until discovery walks it, which is why the caller retries.
        if (FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(EditorStartupMap))
        {
            OpenAssetEditor(Data->AssetGUID);

            // OpenAssetEditor returns silently on failure, so logging before the call faked a success.
            const CWorld* Opened = WorldEditorTool->GetWorld();
            if (Opened != nullptr && Opened->GetGUID() == Data->AssetGUID)
            {
                LOG_DISPLAY("Opened editor startup map '{}' (resolved '{}').",
                            *RawEditorStartupMap, *EditorStartupMap);
            }
            else
            {
                LOG_ERROR("Editor startup map '{}' (resolved '{}') did not open; staying on the current world. "
                          "The package failed to load, or that path is not a world asset.",
                          *RawEditorStartupMap, *EditorStartupMap);
            }

            return true;
        }

        return false;
    }

    void FEditorUI::VisitObjectReferences(FObjectReferenceVisitor::FSlotFunc Func)
    {
        for (FEditorTool* Tool : EditorTools)
        {
            if (Tool != nullptr)
            {
                Tool->VisitObjectReferences(Func);
            }
        }

        // Keyed by the asset, so a repointed key is a rebuilt table since in-place it would sit in its old hash bucket.
        THashMap<CObject*, FEditorTool*> Rebuilt;
        Rebuilt.Reserve(ActiveAssetTools.Num());
        for (const auto& [Asset, Tool] : ActiveAssetTools)
        {
            if (CObject* const Replacement = Func(Asset))
            {
                Rebuilt.Add(Replacement, Tool);
            }
        }
        ActiveAssetTools = Move(Rebuilt);
    }

    void FEditorUI::OnProjectLoaded()
    {
        FCoreEditorDelegates::OnProjectLoaded.Broadcast();

        // The tab list lives in the project's own /Config, so it is unreadable until the project mounts.
        bSessionRestorePending = true;
        RestoredSessionTabs.Reset();

        ContentBrowser->RefreshContentBrowser();
        
        if (!TryOpenEditorStartupMap())
        {
            if (PendingStartupMapHandle.IsValid())
            {
                FAssetRegistry::Get().GetOnAssetRegistryUpdated().Remove(PendingStartupMapHandle);
                PendingStartupMapHandle = {};
            }

            PendingStartupMapHandle = FAssetRegistry::Get().GetOnAssetRegistryUpdated().AddLambda([this]
            {
                // One-shot, so retrying stops once the map opens or turns out not to be configured.
                if (TryOpenEditorStartupMap() && PendingStartupMapHandle.IsValid())
                {
                    FAssetRegistry::Get().GetOnAssetRegistryUpdated().Remove(PendingStartupMapHandle);
                    PendingStartupMapHandle = {};
                }
            });
        }

        // Normalized, since the join can double the slash.
        const FStringView ProjectDir  = Global::GEngine->GetProjectPath();
        const FStringView ProjectName = Global::GEngine->GetProjectName();
        if (!ProjectDir.IsEmpty() && !ProjectName.IsEmpty())
        {
            FFixedString LprojPath;
            LprojPath = FStringView(ProjectDir.GetData(), ProjectDir.Len());
            LprojPath.Append("/");
            LprojPath.Append(ProjectName.GetData(), ProjectName.Len());
            LprojPath.Append(".lproject");
            Paths::Normalize(LprojPath);

            PushRecentProject(FStringView(*LprojPath, LprojPath.Len()));
            GetMutableDefault<CEditorSettings>()->StartupProject = FString(*LprojPath, LprojPath.Len());
            Global::GConfig->SaveSettings(CEditorSettings::StaticClass());
        }
    }

}
