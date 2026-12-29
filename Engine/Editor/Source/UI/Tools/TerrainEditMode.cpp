#include "TerrainEditMode.h"
#include "BrushModeUI.h"
#include "World/ECS/Registry.h"

#include <cmath>
#include "Core/Math/Math.h"
#include "Memory/Memcpy.h"

#include "Platform/Process/PlatformProcess.h"
#include "Renderer/Format.h"
#include "World/Terrain/TerrainHeightImage.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Tools/UI/ImGui/ImGuiXNumeric.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/SplineComponent.h"
#include "World/Entity/Components/TerrainAreaComponent.h"
#include "World/Entity/Components/TerrainComponent.h"
#include "World/Entity/Components/TerrainErosionComponent.h"
#include "World/Entity/Components/TerrainLandformComponent.h"
#include "World/Entity/Components/TerrainPaintRuleComponent.h"
#include "World/Entity/Components/TerrainSplineComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Scene/RenderScene/TerrainRenderTypes.h"
#include "World/Subsystems/TerrainSculptSystem.h"
#include "World/Terrain/TerrainStoreRegistry.h"
#include "Core/Templates/NumericLimits.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "World/World.h"
#include "Containers/StringFormat.h"

namespace Lumina
{
    namespace
    {
        // In ETerrainBrushMode order, so a mode indexes its own entry.
        constexpr BrushUI::FTool kTerrainTools[] =
        {
            { LE_ICON_ELEVATION_RISE,      "Sculpt",  "Raise the ground, or lower it while Alt is held.",                                   IM_COL32(235, 175,  70, 255) },
            { LE_ICON_BLUR,                "Smooth",  "Relax bumps and creases, over a wider area with a wider brush. Shift smooths from any sculpt tool.", IM_COL32( 95, 200, 120, 255) },
            { LE_ICON_FORMAT_ALIGN_MIDDLE, "Flatten", "Level the ground to the height where the stroke starts, or to a fixed height.",       IM_COL32( 80, 200, 230, 255) },
            { LE_ICON_SLOPE_UPHILL,        "Ramp",    "Drag from A to B for a straight slope between the heights there.",                    IM_COL32( 95, 150, 240, 255) },
            { LE_ICON_GRAIN,               "Noise",   "Add fractal bumps, or carve them in while Alt is held.",                              IM_COL32(185, 130, 230, 255) },
            { LE_ICON_LANDSLIDE,           "Erode",   "Slump slopes steeper than the talus angle into scree, the way loose rock settles.",   IM_COL32(215, 120,  80, 255) },
            { LE_ICON_STAIRS,              "Terrace", "Step the ground into flat treads, sharper the longer the brush is held.",             IM_COL32(210, 205, 100, 255) },
            { LE_ICON_FORMAT_PAINT,        "Paint",   "Paint the selected layer, or erase it while Alt is held.",                            IM_COL32(230, 100, 150, 255) },
        };
        static_assert(IM_ARRAYSIZE(kTerrainTools) == size_t(ETerrainBrushMode::Num));

        constexpr const char* kFlattenSideNames[] = { "Raise and lower", "Raise only", "Lower only" };
        static_assert(IM_ARRAYSIZE(kFlattenSideNames) == size_t(ETerrainFlattenSide::Num));

        // Capped at the shader's layer maximum, so the editor cannot paint a slot nothing reads.
        constexpr ImU32 kLayerSwatchColors[GTerrainMaxLayers] =
        {
            IM_COL32(220,  80,  80, 255),
            IM_COL32( 80, 200, 110, 255),
            IM_COL32( 80, 140, 230, 255),
            IM_COL32(220, 200,  80, 255),
            IM_COL32(200, 110, 220, 255),
            IM_COL32( 80, 210, 210, 255),
            IM_COL32(230, 140,  60, 255),
            IM_COL32(170, 170, 180, 255),
        };

        constexpr ImU32 kLowerColor = IM_COL32(90, 150, 255, 255);
        constexpr float kMaxRadius  = 8192.0f;

        const BrushUI::FTool& GetTerrainTool(ETerrainBrushMode Mode)
        {
            return kTerrainTools[Math::Min(int32(Mode), int32(IM_ARRAYSIZE(kTerrainTools)) - 1)];
        }
    }

    ECS::FEntity FTerrainEditMode::FindPreferredTerrain(CWorld* World) const
    {
        if (!World)
        {
            return ECS::NullEntity;
        }
        auto View = World->View<STerrainComponent>();
        for (auto Entity : View)
        {
            return Entity;
        }
        return ECS::NullEntity;
    }

    ECS::FEntity FTerrainEditMode::CreateDefaultTerrain(CWorld* World)
    {
        if (!World)
        {
            return ECS::NullEntity;
        }

        ECS::FEntity Entity = World->ConstructEntity("Terrain");
        STerrainComponent& Terrain = World->EmplaceComponent<STerrainComponent>(Entity);
        Terrain.Resolution      = 513;
        Terrain.TileWorldSize   = 4096.0f;
        Terrain.MaxHeight       = 256.0f;

        // Weights start at zero, painting raises them, and the shader normalizes at sample time.
        for (int32 i = 0; i < 4; ++i)
        {
            STerrainLayer& L = Terrain.Layers.EmplaceGetRef();
            L.Name    = Format("Layer{}", i);
            L.UVScale = 1.0f / 16.0f;
        }

        Terrain.SetStore(FTerrainStore::CreateFlat(Terrain.Resolution, 0.0f));
        return Entity;
    }

    ECS::FEntity FTerrainEditMode::CreateTerrainTransacted(CWorld* World)
    {
        if (Context)
        {
            Context->BeginModeCreationTransaction();
        }
        ECS::FEntity Entity = CreateDefaultTerrain(World);
        if (Context)
        {
            Context->EndModeTransaction("Create Terrain");
        }
        return Entity;
    }

    namespace
    {
        // Edits in place up to this size so undo keeps the old tiles, and past it streams into a new data file.
        constexpr int32 kLargestInPlaceImport = 8193;

        bool IsRawHeightmap(FStringView Path)
        {
            return Path.EndsWith(".r16") || Path.EndsWith(".raw");
        }

        // Square little-endian 16-bit samples, whose side becomes the terrain's resolution.
        bool OpenRawHeightmap(const char* FilePath, int32& OutSide, Filesystem::FFileHandle& OutFile, FString& OutError)
        {
            const int64 Bytes = Filesystem::FileSize(FilePath);
            const int64 Side  = Math::RoundToInt64(Math::Sqrt((double)Math::Max<int64>(Bytes, 0) / 2.0));
            if (Side < 2 || Side * Side * 2 != Bytes || Side > TNumericLimits<int32>::Max())
            {
                OutError = "A raw heightmap must be a square of 16-bit samples.";
                return false;
            }
            OutFile = Filesystem::Open(FilePath, Filesystem::EAccess::Read, Filesystem::ECreateMode::OpenExisting,
                                       Filesystem::EShare::Read, Filesystem::EHint::Sequential);
            if (!OutFile.IsValid())
            {
                OutError = "Could not open the raw heightmap.";
                return false;
            }
            OutSide = (int32)Side;
            return true;
        }
    }

    bool FTerrainEditMode::ImportHeightmap(STerrainComponent& Terrain, const char* FilePath, FString& OutError, int32& OutSrcW, int32& OutSrcH)
    {
        OutSrcW = 0;
        OutSrcH = 0;

        if (FilePath == nullptr || *FilePath == '\0')
        {
            OutError = "No file selected.";
            return false;
        }

        FTerrainStore::FRowSource Rows;
        FTerrainHeightImage Image;
        const int32 OldResolution = Terrain.Resolution;
        Filesystem::FFileHandle RawFile;
        TVector<uint16> RawRow;
        bool bReadFailed = false;
        if (IsRawHeightmap(FilePath))
        {
            int32 Side = 0;
            if (!OpenRawHeightmap(FilePath, Side, RawFile, OutError))
            {
                return false;
            }
            OutSrcW = Side;
            OutSrcH = Side;
            Terrain.Resolution = Side;
            RawRow.SetNum(Side);
            Rows = [&](int32, float* Out)
            {
                const int64 RowBytes = int64(RawRow.Num()) * sizeof(uint16);
                bReadFailed = bReadFailed || RawFile.Read(RawRow.GetData(), RowBytes) != RowBytes;
                for (int32 X = 0; X < RawRow.Num(); ++X)
                {
                    Out[X] = (float)RawRow[X] / 65535.0f;
                }
            };
        }
        else
        {
            if (!Image.Load(FStringView(FilePath), OutError))
            {
                return false;
            }
            OutSrcW = Image.Width;
            OutSrcH = Image.Height;

            // Bilinear resampling means any image size works.
            const float Step = 1.0f / (float)Math::Max(Terrain.Resolution - 1, 1);
            Rows = [&Image, Step, Side = Terrain.Resolution](int32 Row, float* Out)
            {
                for (int32 X = 0; X < Side; ++X)
                {
                    Out[X] = Image.Sample((float)X * Step, (float)Row * Step);
                }
            };
        }

        const int32 Res = Terrain.Resolution;
        if (Res < 2)
        {
            OutError = "Terrain resolution is invalid.";
            Terrain.Resolution = OldResolution;
            return false;
        }

        const FTerrainStore* Current = Terrain.GetStore();
        if (Current != nullptr && Current->GetResolution() == Res && Res <= kLargestInPlaceImport)
        {
            FTerrainStore* Store = Terrain.EnsureStore();
            TVector<float> Strip(GTerrainTileSamples * Res);
            for (int32 Row = 0; Row < Res; ++Row)
            {
                const int32 StripRow = Row % GTerrainTileSamples;
                Rows(Row, &Strip[StripRow * Res]);
                if (StripRow == GTerrainTileSamples - 1 || Row == Res - 1)
                {
                    Store->WriteHeights(FIntVector2(0, Row - StripRow), FIntVector2(Res, StripRow + 1), Strip.GetData());
                }
            }
        }
        else
        {
            // A new data file, so undo hands the component its old one back.
            const FString DataFile = FTerrainStoreRegistry::MakeDataFile();
            const FString DiskPath = FTerrainStoreRegistry::ResolveDiskPath(DataFile);
            TSharedPtr<FTerrainStore> Imported = DiskPath.IsEmpty() ? nullptr : FTerrainStore::Import(DiskPath, Res, Rows);
            if (Imported == nullptr || bReadFailed)
            {
                OutError = "Could not write the imported terrain data.";
                Terrain.Resolution = OldResolution;
                return false;
            }
            Terrain.SetStore(Imported, DataFile);
        }
        if (bReadFailed)
        {
            OutError = "The raw heightmap ended early.";
            Terrain.Resolution = OldResolution;
            return false;
        }

        Terrain.MarkHeightmapReplaced();
        return true;
    }

    void FTerrainEditMode::OnEnter(CWorld* World)
    {
        // Spawning a default terrain makes the mode self-bootstrapping, with something to paint on.
        if (World && FindPreferredTerrain(World) == ECS::NullEntity)
        {
            CreateTerrainTransacted(World);
        }
    }

    void FTerrainEditMode::OnExit(CWorld* World)
    {
        // Leaving mid-stroke must still commit the in-flight transaction so undo stays balanced.
        if (bTransactionOpen)
        {
            EndStoreEdit("Terrain Edit");
        }
        bTransactionOpen = false;
        bHasStrokeHit    = false;
        bRampStarted     = false;
        CloseLayerEditTransaction();
    }

    void FTerrainEditMode::BeginStoreEdit(STerrainComponent& Terrain)
    {
        Terrain.EnsureStore();
        EditingStore = Terrain.Store;
        EditingStore->BeginEdit();
    }

    void FTerrainEditMode::EndStoreEdit(const char* Name)
    {
        if (EditingStore != nullptr)
        {
            TUniquePtr<IUndoableCommand> Command = MakeStoreEditCommand(FName(Name), EditingStore, EditingStore->EndEdit());
            if (Context && Command != nullptr)
            {
                Context->RecordModeCommand(Move(Command));
            }
            EditingStore = nullptr;
        }
        if (Context)
        {
            Context->EndModeTransaction(Name);
        }
    }

    TUniquePtr<IUndoableCommand> FTerrainEditMode::MakeStoreEditCommand(FName Name, const TSharedPtr<FTerrainStore>& Store, FTerrainStore::FEdit&& Done)
    {
        if (Done.Nodes.IsEmpty())
        {
            return nullptr;
        }
        TSharedPtr<FTerrainStore::FEdit> Edit = MakeShared<FTerrainStore::FEdit>(Move(Done));
        return MakeUnique<FCustomCommand>(Name,
            [Store, Edit] { Store->ApplyEdit(*Edit, true); },
            [Store, Edit] { Store->ApplyEdit(*Edit, false); });
    }

    void FTerrainEditMode::RunStoreTransaction(const char* Name, STerrainComponent& Terrain, const TFunction<void()>& Edit)
    {
        if (Context)
        {
            Context->BeginModeTransaction();
        }
        BeginStoreEdit(Terrain);
        Edit();
        EndStoreEdit(Name);
    }

    void FTerrainEditMode::TrackLayerEditTransaction(const char* Name)
    {
        if (ImGui::IsItemActivated() && Context && !OpenLayerEditName)
        {
            Context->BeginModeTransaction();
            OpenLayerEditName = Name;
        }
        else if (ImGui::IsItemDeactivated())
        {
            CloseLayerEditTransaction();
        }
    }

    void FTerrainEditMode::CloseLayerEditTransaction()
    {
        if (OpenLayerEditName && Context)
        {
            Context->EndModeTransaction(OpenLayerEditName);
        }
        OpenLayerEditName = nullptr;
    }

    void FTerrainEditMode::DrawToolbar(CWorld* World, float ButtonSize)
    {
        if (!World)
        {
            return;
        }

        ImGui::SameLine();
        if (ImGui::Button("+ Terrain", ImVec2(0, ButtonSize)))
        {
            CreateTerrainTransacted(World);
        }

        ImGui::SameLine();
        if (ImGui::Button(LE_ICON_IMPORT " Heightmap", ImVec2(0, ButtonSize)))
        {
            // Import a heightmap image onto the active terrain (creating a default one first if none exists).
            ECS::FEntity TerrainEntity = FindPreferredTerrain(World);
            if (TerrainEntity == ECS::NullEntity)
            {
                TerrainEntity = CreateTerrainTransacted(World);
            }

            FFixedString File;
            const char* Filter =
                "Heightmap (*.png;*.tga;*.hdr;*.jpg;*.r16;*.raw)\0*.png;*.tga;*.hdr;*.jpg;*.r16;*.raw\0"
                "PNG (*.png)\0*.png\0"
                "All Files (*.*)\0*.*\0";
            if (TerrainEntity != ECS::NullEntity && Platform::OpenFileDialogue(File, "Select Heightmap Image", Filter))
            {
                STerrainComponent& Terrain = World->GetComponent<STerrainComponent>(TerrainEntity);

                FString Error;
                int32 SrcW = 0;
                int32 SrcH = 0;
                bool bOk = false;
                // The image becomes the ground modifiers shape, so what they did to the old ground comes out first.
                if (Terrain.Store != nullptr)
                {
                    Terrain.Store->GetModifierLayer().RemoveAll(*Terrain.Store);
                }
                RunStoreTransaction("Import Heightmap", Terrain, [&] { bOk = ImportHeightmap(Terrain, *File, Error, SrcW, SrcH); });

                if (bOk)
                {
                    ImGuiX::Notifications::NotifySuccess("Heightmap imported: {}x{} -> {}^2 grid.", SrcW, SrcH, Terrain.Resolution);
                }
                else
                {
                    ImGuiX::Notifications::NotifyError("Heightmap import failed: {}", *Error);
                }
            }
        }

        ImGui::SameLine();
        if (ImGui::Button(bShowSettings ? "Hide Brush" : "Brush", ImVec2(0, ButtonSize)))
        {
            bShowSettings = !bShowSettings;
        }

        if (!bShowSettings)
        {
            return;
        }

        // Four tool buttons a row with their labels set the width.
        BrushUI::BeginPanel("##TerrainBrushSettings", 400.0f);

        const ECS::FEntity TerrainEntity = FindPreferredTerrain(World);
        STerrainComponent* Terrain = TerrainEntity != ECS::NullEntity ? World->TryGetComponent<STerrainComponent>(TerrainEntity) : nullptr;

        EPage Shown = Page;
        if (ImGui::BeginTabBar("##TerrainPages"))
        {
            if (ImGui::BeginTabItem(LE_ICON_BRUSH " Sculpt"))
            {
                Shown = EPage::Sculpt;
                int32 Tool = int32(Brush.Mode);
                if (BrushUI::ToolPalette(kTerrainTools, IM_ARRAYSIZE(kTerrainTools), Tool))
                {
                    Brush.Mode    = ETerrainBrushMode(Tool);
                    bRampStarted  = false;
                    bHasStrokeHit = false;
                }
                BrushUI::BrushSection(Brush.Radius, kMaxRadius, Brush.Strength, Brush.Falloff, Brush.FalloffShape, GetTerrainTool(Brush.Mode).Color);

                DrawToolSettings(World);

                ImGui::Separator();
                BrushUI::Hint("[ ] size   Shift+[ ] strength   Shift smooths   Alt inverts");
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(LE_ICON_LAYERS " Layers"))
            {
                Shown = EPage::Layers;
                if (Terrain != nullptr)
                {
                    DrawLayersPage(*Terrain);
                }
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(LE_ICON_IMAGE_FILTER_HDR " Modifiers"))
            {
                Shown = EPage::Modifiers;
                DrawModifiersPage(World);
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        if (Shown != Page)
        {
            Page          = Shown;
            bRampStarted  = false;
            bHasStrokeHit = false;
        }

        ImGui::End();
    }

    void FTerrainEditMode::DrawToolSettings(CWorld* World)
    {
        const BrushUI::FTool& Tool = GetTerrainTool(Brush.Mode);
        ImGui::SeparatorText(Tool.Label);
        BrushUI::Hint(Tool.Tip);

        const ECS::FEntity TerrainEntity = FindPreferredTerrain(World);
        STerrainComponent* Terrain = TerrainEntity != ECS::NullEntity ? World->TryGetComponent<STerrainComponent>(TerrainEntity) : nullptr;
        const float MaxHeight = Terrain != nullptr ? Terrain->MaxHeight : 1024.0f;

        switch (Brush.Mode)
        {
        case ETerrainBrushMode::Sculpt:
            ImGui::Checkbox("Lower instead of raise", &bInvertSculpt);
            break;

        case ETerrainBrushMode::Noise:
        {
            float FeatureSize = 1.0f / Math::Max(Brush.NoiseFrequency, 1e-6f);
            if (BrushUI::Slider("Feature", &FeatureSize, 4.0f, 4096.0f, "%.0f m", Tool.Color, true))
            {
                Brush.NoiseFrequency = 1.0f / Math::Max(FeatureSize, 1.0f);
            }
            BrushUI::SliderInt("Octaves", &Brush.NoiseOctaves, 1, 8, "%d", Tool.Color);
            ImGui::Checkbox("Carve instead of add", &bInvertSculpt);
            break;
        }

        case ETerrainBrushMode::Flatten:
        {
            ImGui::Checkbox("Fixed height", &bFixedFlattenHeight);
            if (bFixedFlattenHeight)
            {
                BrushUI::Slider("Height", &Brush.FlattenHeight, 0.0f, MaxHeight, "%.1f m", Tool.Color);
                ImGui::TextDisabled("Ctrl+Click samples the ground under the cursor.");
            }
            else
            {
                ImGui::TextDisabled("Levels to %.1f m, where the last stroke started.", Brush.FlattenHeight);
            }
            int32 Side = int32(Brush.FlattenSide);
            if (BrushUI::Combo("Direction", &Side, kFlattenSideNames, IM_ARRAYSIZE(kFlattenSideNames)))
            {
                Brush.FlattenSide = ETerrainFlattenSide(Side);
            }
            break;
        }

        case ETerrainBrushMode::Ramp:
            BrushUI::Slider("Half width", &Brush.RampHalfWidth, 1.0f, 4096.0f, "%.0f m", Tool.Color, true);
            ImGui::Checkbox("Fixed end heights", &Brush.RampUseExplicitHeights);
            ImGui::SetItemTooltip("Use fixed start and end heights instead of the ground under A and B.");
            if (Brush.RampUseExplicitHeights)
            {
                BrushUI::Slider("Start", &Brush.RampStartHeight, 0.0f, MaxHeight, "%.1f m", Tool.Color);
                BrushUI::Slider("End", &Brush.RampEndHeight, 0.0f, MaxHeight, "%.1f m", Tool.Color);
            }
            break;

        case ETerrainBrushMode::Erode:
            BrushUI::Slider("Talus", &Brush.TalusAngle, 5.0f, 80.0f, "%.0f\xc2\xb0", Tool.Color);
            ImGui::SetItemTooltip("The steepest slope that stays standing.");
            break;

        case ETerrainBrushMode::Terrace:
            BrushUI::Slider("Step", &Brush.TerraceStep, 0.5f, Math::Max(MaxHeight * 0.5f, 1.0f), "%.1f m", Tool.Color, true);
            break;

        case ETerrainBrushMode::Paint:
            if (Terrain != nullptr)
            {
                DrawLayerPanel(*Terrain);
            }
            break;

        default:
            break;
        }
    }

    void FTerrainEditMode::AddLayer(STerrainComponent& Terrain)
    {
        RunModeTransaction("Add Terrain Layer", [&]
        {
            STerrainLayer& L = Terrain.Layers.EmplaceGetRef();
            L.Name    = Format("Layer{}", Terrain.Layers.Num() - 1);
            L.UVScale = 1.0f / 16.0f;
            Terrain.CPUState.bFullWeightsDirty = true;
        });
    }

    void FTerrainEditMode::DrawLayerPanel(STerrainComponent& Terrain)
    {
        const int32 LayerCount = Terrain.Layers.Num();
        Brush.ActiveLayer = Math::Clamp(Brush.ActiveLayer, 0, Math::Max(LayerCount - 1, 0));

        ImGui::Separator();
        const ImVec2 SwatchSize(28, 28);
        for (int32 i = 0; i < LayerCount; ++i)
        {
            ImGui::PushID(i);
            const bool bSelected = (Brush.ActiveLayer == i);
            const ImU32 Border  = bSelected ? IM_COL32(255, 255, 255, 255) : IM_COL32(80, 80, 80, 255);

            ImVec2 Pos = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("##Swatch", SwatchSize))
            {
                Brush.ActiveLayer = i;
            }
            ImDrawList* Dl = ImGui::GetWindowDrawList();
            Dl->AddRectFilled(Pos, ImVec2(Pos.x + SwatchSize.x, Pos.y + SwatchSize.y), kLayerSwatchColors[i % GTerrainMaxLayers], 4.0f);
            Dl->AddRect(Pos, ImVec2(Pos.x + SwatchSize.x, Pos.y + SwatchSize.y), Border, 4.0f, bSelected ? 2.5f : 1.0f, 0);
            ImGui::SetItemTooltip("%d  %s", i, *Terrain.Layers[i].Name);
            ImGui::PopID();
            ImGui::SameLine();
        }
        if (LayerCount < (int32)GTerrainMaxLayers)
        {
            if (ImGui::Button(LE_ICON_PLUS, SwatchSize))
            {
                AddLayer(Terrain);
            }
            ImGui::SetItemTooltip("Add a layer");
        }
        else
        {
            ImGui::NewLine();
        }
        if (Brush.ActiveLayer < LayerCount)
        {
            ImGui::Text("Painting %d  %s", Brush.ActiveLayer, *Terrain.Layers[Brush.ActiveLayer].Name);
        }
    }

    void FTerrainEditMode::DrawLayersPage(STerrainComponent& Terrain)
    {
        BrushUI::Hint("A layer's number is what modifiers and grass refer to, and the terrain material decides how each one looks. Layer 0 shows wherever nothing else is painted.");

        // Reorder and removal remap the weight channels, so paint follows its layer instead of swapping under it.
        int32 MoveFrom = -1, MoveTo = -1, Remove = -1;
        if (ImGui::BeginTable("##TerrainLayers", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
        {
            ImGui::TableSetupColumn("##Pick");
            ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("UV scale", ImGuiTableColumnFlags_WidthFixed, 80.0f);
            ImGui::TableSetupColumn("##Order");
            ImGui::TableHeadersRow();

            const int32 LayerCount = Terrain.Layers.Num();
            for (int32 i = 0; i < LayerCount; ++i)
            {
                STerrainLayer& L = Terrain.Layers[i];
                ImGui::PushID(i);
                ImGui::TableNextRow();

                ImGui::TableNextColumn();
                ImGui::PushStyleColor(ImGuiCol_Text, kLayerSwatchColors[i % GTerrainMaxLayers]);
                char Label[16];
                snprintf(Label, sizeof(Label), LE_ICON_SQUARE " %d", i);
                if (ImGui::Selectable(Label, Brush.ActiveLayer == i))
                {
                    Brush.ActiveLayer = i;
                }
                ImGui::PopStyleColor();
                ImGui::SetItemTooltip("Paint with this layer");

                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-FLT_MIN);
                ImGuiX::InputText("##LayerName", L.Name, ImGuiInputTextFlags_AutoSelectAll);
                TrackLayerEditTransaction("Rename Terrain Layer");

                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-FLT_MIN);
                ImGuiX::DragFloat("##UVScale", &L.UVScale, 0.001f, 1.0f / 1024.0f, 1.0f, "%.4f", ImGuiSliderFlags_Logarithmic);
                TrackLayerEditTransaction("Edit Terrain Layer UV Scale");

                ImGui::TableNextColumn();
                ImGui::BeginDisabled(i == 0);
                if (ImGui::SmallButton(LE_ICON_ARROW_UP))
                {
                    MoveFrom = i;
                    MoveTo   = i - 1;
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::BeginDisabled(i + 1 >= LayerCount);
                if (ImGui::SmallButton(LE_ICON_ARROW_DOWN))
                {
                    MoveFrom = i;
                    MoveTo   = i + 1;
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::BeginDisabled(LayerCount <= 1);
                if (ImGui::SmallButton(LE_ICON_TRASH_CAN_OUTLINE))
                {
                    Remove = i;
                }
                ImGui::SetItemTooltip("Remove the layer and its paint");
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            ImGui::EndTable();
        }

        if (MoveFrom >= 0)
        {
            RunStoreTransaction("Move Terrain Layer", Terrain, [&] { SwapLayers(Terrain, MoveFrom, MoveTo); });
            Brush.ActiveLayer = Brush.ActiveLayer == MoveFrom ? MoveTo : (Brush.ActiveLayer == MoveTo ? MoveFrom : Brush.ActiveLayer);
        }
        if (Remove >= 0)
        {
            RunStoreTransaction("Remove Terrain Layer", Terrain, [&] { RemoveLayer(Terrain, Remove); });
        }
        Brush.ActiveLayer = Math::Clamp(Brush.ActiveLayer, 0, Math::Max(Terrain.Layers.Num() - 1, 0));

        ImGui::BeginDisabled(Terrain.Layers.Num() >= (int32)GTerrainMaxLayers);
        if (ImGui::Button(LE_ICON_PLUS " Add Layer"))
        {
            AddLayer(Terrain);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("%d of %d", Terrain.Layers.Num(), GTerrainMaxLayers);
    }

    template<typename T, typename TSetup>
    void FTerrainEditMode::AddModifier(CWorld* World, const char* Name, TSetup&& Setup)
    {
        if (Context)
        {
            Context->BeginModeCreationTransaction();
        }
        FTransform Transform;
        Transform.SetLocation(SpawnPoint);
        const ECS::FEntity Entity = World->ConstructEntity(Name, Transform);
        Setup(World->EmplaceComponent<T>(Entity), Entity);
        if (Context)
        {
            Context->EndModeTransaction("Add Terrain Modifier");
            Context->SetModeSelection(Entity);
        }
    }

    void FTerrainEditMode::DrawModifiersPage(CWorld* World)
    {
        ECS::FRegistry& Registry = World->GetEntityRegistry();

        constexpr const char* kLandformPresets[] = { "Mountain", "Alpine Peak", "Hill", "Mesa", "Volcano", "Crater", "Basin", "Dunes", "Badlands" };
        constexpr const char* kSplinePresets[]   = { "Road", "Path", "River", "Stream", "Trench", "Embankment", "Ridge" };
        constexpr const char* kAreaShapes[]      = { "Box", "Ellipse" };

        // A straight run along X through the spawn point, which the spline handles then bend into place.
        const auto LayPath = [World](ECS::FEntity Entity, float HalfLength)
        {
            SSplineComponent& Spline = World->GetOrEmplaceComponent<SSplineComponent>(Entity);
            Spline.Points.Reset();
            for (int32 i = -1; i <= 1; ++i)
            {
                Spline.Points.EmplaceGetRef().Location = FVector3(float(i) * HalfLength, 0.0f, 0.0f);
            }
            Spline.UpdateTangents();
        };

        ImGui::SeparatorText("Add");
        if (ImGui::Button(LE_ICON_IMAGE_FILTER_HDR " Landform"))
        {
            ImGui::OpenPopup("##AddLandform");
        }
        ImGui::SameLine();
        if (ImGui::Button(LE_ICON_VECTOR_POLYLINE " Spline"))
        {
            ImGui::OpenPopup("##AddSpline");
        }
        ImGui::SameLine();
        if (ImGui::Button(LE_ICON_SQUARE_OUTLINE " Area"))
        {
            ImGui::OpenPopup("##AddArea");
        }
        if (ImGui::Button(LE_ICON_WEATHER_POURING " Erosion"))
        {
            AddModifier<STerrainErosionComponent>(World, "Terrain Erosion", [](STerrainErosionComponent&, ECS::FEntity) {});
        }
        ImGui::SetItemTooltip("Wears the ground inside a box with simulated rain, after the landforms, areas and splines have shaped it.");
        ImGui::SameLine();
        if (ImGui::Button(LE_ICON_BRUSH " Paint Rule"))
        {
            AddModifier<STerrainPaintRuleComponent>(World, "Terrain Paint Rule", [this](STerrainPaintRuleComponent& Rule, ECS::FEntity) { Rule.Layer = Brush.ActiveLayer; });
        }
        ImGui::SetItemTooltip("Paints the layer picked on the Layers page wherever the finished ground matches a slope, altitude or relief.");

        if (ImGui::BeginPopup("##AddLandform"))
        {
            for (int32 i = 0; i < IM_ARRAYSIZE(kLandformPresets); ++i)
            {
                if (ImGui::MenuItem(kLandformPresets[i]))
                {
                    AddModifier<STerrainLandformComponent>(World, kLandformPresets[i], [i](STerrainLandformComponent& Landform, ECS::FEntity)
                    {
                        Landform.Preset = ETerrainLandformPreset(i + 1);
                        Landform.ApplyPreset();
                    });
                }
            }
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("##AddSpline"))
        {
            for (int32 i = 0; i < IM_ARRAYSIZE(kSplinePresets); ++i)
            {
                if (ImGui::MenuItem(kSplinePresets[i]))
                {
                    AddModifier<STerrainSplineComponent>(World, kSplinePresets[i], [i, &LayPath](STerrainSplineComponent& Shape, ECS::FEntity Entity)
                    {
                        Shape.Preset = ETerrainSplinePreset(i + 1);
                        Shape.ApplyPreset();
                        LayPath(Entity, 60.0f);
                    });
                }
            }
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("##AddArea"))
        {
            for (int32 i = 0; i < IM_ARRAYSIZE(kAreaShapes); ++i)
            {
                if (ImGui::MenuItem(kAreaShapes[i]))
                {
                    AddModifier<STerrainAreaComponent>(World, "Terrain Area", [i](STerrainAreaComponent& Area, ECS::FEntity) { Area.Shape = ETerrainAreaShape(i); });
                }
            }
            if (ImGui::MenuItem("Spline Outline"))
            {
                AddModifier<STerrainAreaComponent>(World, "Terrain Area", [&LayPath](STerrainAreaComponent& Area, ECS::FEntity Entity)
                {
                    Area.Shape = ETerrainAreaShape::Spline;
                    LayPath(Entity, 30.0f);
                });
            }
            ImGui::EndPopup();
        }
        BrushUI::Hint("A new modifier lands on the ground in the middle of the view. Pick one in the list or the viewport, then move it with the gizmo and edit it in Details.");

        struct FRow
        {
            ECS::FEntity Entity;
            const char*  Icon;
            const char*  Kind;
            int32        Pass;
            int32        Priority;
            bool         bEnabled;
            // Writes the row's edited values back to its component.
            TFunction<void(ECS::FRegistry&, const FRow&)> Write;
        };
        TVector<FRow> Rows;
        const auto Gather = [&]<typename T>(const char* Icon, const char* Kind, int32 Pass)
        {
            Registry.View<ECS::Read<T>>().ForEach([&](ECS::FEntity Entity, const T& Shape)
            {
                Rows.Add({ Entity, Icon, Kind, Pass, Shape.Priority, Shape.bEnabled, [](ECS::FRegistry& Target, const FRow& Row)
                {
                    T& Edited = Target.Get<T>(Row.Entity);
                    Edited.Priority = Row.Priority;
                    Edited.bEnabled = Row.bEnabled;
                } });
            });
        };
        Gather.template operator()<STerrainLandformComponent>(LE_ICON_IMAGE_FILTER_HDR, "Landform", 0);
        Gather.template operator()<STerrainAreaComponent>(LE_ICON_SQUARE_OUTLINE, "Area", 1);
        Gather.template operator()<STerrainSplineComponent>(LE_ICON_VECTOR_POLYLINE, "Spline", 1);
        Gather.template operator()<STerrainErosionComponent>(LE_ICON_WEATHER_POURING, "Erosion", 2);
        Gather.template operator()<STerrainPaintRuleComponent>(LE_ICON_BRUSH, "Paint Rule", 3);
        // The order the ground is shaped in, where a later row works on what the rows above it left.
        Algo::Sort(Rows, [](const FRow& A, const FRow& B)
        {
            return A.Priority != B.Priority ? A.Priority < B.Priority : A.Pass != B.Pass ? A.Pass < B.Pass : uint32(A.Entity) < uint32(B.Entity);
        });

        ImGui::SeparatorText("Stack");
        Registry.View<STerrainComponent>().ForEach([&](ECS::FEntity Entity, STerrainComponent& Terrain)
        {
            FTerrainStore* Store = Terrain.GetStore();
            if (Store == nullptr)
            {
                return;
            }
            FTerrainModifierLayer& Layer = Store->GetModifierLayer();
            const SNameComponent* Name = Registry.TryGet<ECS::Read<SNameComponent>>(Entity);
            ImGui::PushID((int)Entity.GetPacked());
            ImGui::Text(LE_ICON_TERRAIN " %s", Name != nullptr ? *Name->Name.ToString() : "Terrain");
            ImGui::SameLine();
            ImGui::TextDisabled("%d blocks shaped", Layer.NumBlocks());
            if (Layer.IsSealed())
            {
                ImGui::TextWrapped(LE_ICON_LOCK " The record of this terrain's modifiers is missing, so the ground stays as it was saved and modifiers leave it alone.");
                if (ImGui::Button("Shape It Again") && Context)
                {
                    RunModeTransaction("Shape Terrain Again", [&]
                    {
                        Layer.Unseal();
                        TSharedPtr<FTerrainStore> Shaped = Terrain.Store;
                        Context->RecordModeCommand(MakeUnique<FCustomCommand>(FName("Shape Terrain Again"),
                            [Shaped] { Shaped->GetModifierLayer().RemoveAll(*Shaped); Shaped->GetModifierLayer().Seal(); },
                            [Shaped] { Shaped->GetModifierLayer().Unseal(); }));
                    });
                }
                ImGui::SetItemTooltip("Modifiers apply on top of the saved ground, which already holds what they did before. Sculpt out what doubles up.");
            }
            ImGui::PopID();
        });

        if (Rows.IsEmpty())
        {
            BrushUI::Hint("No terrain modifiers in this world yet.");
            return;
        }

        ECS::FEntity Doomed = ECS::NullEntity;
        const ECS::FEntity Focus = Context ? Context->GetModeSelectionFocus() : ECS::NullEntity;
        if (ImGui::BeginTable("##TerrainModifiers", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit))
        {
            ImGui::TableSetupColumn("On");
            ImGui::TableSetupColumn("Kind");
            ImGui::TableSetupColumn("Entity", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Priority", ImGuiTableColumnFlags_WidthFixed, 80.0f);
            ImGui::TableSetupColumn("##Remove");
            ImGui::TableHeadersRow();

            for (FRow& Row : Rows)
            {
                ImGui::PushID((int)Row.Entity.GetPacked());
                ImGui::PushID(Row.Kind);
                ImGui::TableNextRow();

                ImGui::TableNextColumn();
                bool bWrite = ImGui::Checkbox("##On", &Row.bEnabled);

                ImGui::TableNextColumn();
                ImGui::Text("%s %s", Row.Icon, Row.Kind);

                ImGui::TableNextColumn();
                const SNameComponent* Name = Registry.TryGet<ECS::Read<SNameComponent>>(Row.Entity);
                if (ImGui::Selectable(Name != nullptr ? *Name->Name.ToString() : "Entity", Focus == Row.Entity) && Context)
                {
                    Context->SetModeSelection(Row.Entity);
                }

                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-FLT_MIN);
                ImGuiX::InputInt("##Priority", &Row.Priority, 0, 0);
                bWrite = bWrite || ImGui::IsItemDeactivatedAfterEdit();
                ImGui::SetItemTooltip("Higher priorities shape the ground the lower ones left.");

                ImGui::TableNextColumn();
                if (ImGui::SmallButton(LE_ICON_TRASH_CAN_OUTLINE))
                {
                    Doomed = Row.Entity;
                }
                ImGui::SetItemTooltip("Delete the modifier, which takes its shape back out of the ground");

                if (bWrite)
                {
                    RunModeTransaction("Edit Terrain Modifier", [&] { Row.Write(Registry, Row); });
                }
                ImGui::PopID();
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (Doomed != ECS::NullEntity)
        {
            RunModeTransaction("Delete Terrain Modifier", [&] { World->DestroyEntity(Doomed); });
        }
    }

    void FTerrainEditMode::SwapLayers(STerrainComponent& Terrain, int32 A, int32 B)
    {
        const int32 LayerCount = Terrain.Layers.Num();
        if (A == B || A < 0 || B < 0 || A >= LayerCount || B >= LayerCount)
        {
            return;
        }
        Terrain.Layers.Swap(A, B);
        int32 Source[GTerrainMaxLayers];
        for (int32 Channel = 0; Channel < (int32)GTerrainMaxLayers; ++Channel)
        {
            Source[Channel] = Channel;
        }
        Source[A] = B;
        Source[B] = A;
        Terrain.EnsureStore()->RemapLayers(Source);
        Terrain.CPUState.bFullWeightsDirty = true;
    }

    void FTerrainEditMode::RemoveLayer(STerrainComponent& Terrain, int32 Index)
    {
        const int32 LayerCount = Terrain.Layers.Num();
        if (Index < 0 || Index >= LayerCount || LayerCount <= 1)
        {
            return;
        }
        int32 Source[GTerrainMaxLayers];
        for (int32 Channel = 0; Channel < (int32)GTerrainMaxLayers; ++Channel)
        {
            Source[Channel] = Channel < Index ? Channel : (Channel + 1 < (int32)GTerrainMaxLayers ? Channel + 1 : -1);
        }
        Terrain.EnsureStore()->RemapLayers(Source);
        Terrain.Layers.RemoveAt(Index);
        Terrain.CPUState.bFullWeightsDirty = true;
    }

    void FTerrainEditMode::Tick(CWorld* World, const SCameraComponent& Camera, bool bViewportHovered, ImVec2 ViewportScreenOrigin, ImVec2 ViewportSize)
    {
        bHitValid      = false;
        ReadoutSeconds = Math::Max(ReadoutSeconds - ImGui::GetIO().DeltaTime, 0.0f);

        // The moment the button is released anywhere, commit the stroke's undo transaction.
        if (bTransactionOpen && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            EndStoreEdit("Terrain Edit");
            bTransactionOpen = false;
        }

        if (!World)
        {
            bRampStarted  = false;
            bHasStrokeHit = false;
            return;
        }

        ECS::FEntity TerrainEntity = FindPreferredTerrain(World);
        if (TerrainEntity == ECS::NullEntity)
        {
            return;
        }
        STerrainComponent& Terrain = World->GetComponent<STerrainComponent>(TerrainEntity);
        if (Terrain.Resolution < 2)
        {
            return;
        }

        // The renderer centers on the entity transform, so sculpting needs that origin to match.
        const FVector3 TerrainOrigin = World->GetEntityTransform(TerrainEntity).GetLocation();

        if (Page == EPage::Modifiers)
        {
            FVisualizerView CenterView;
            CenterView.SetFromCamera(Camera, ViewportScreenOrigin, ViewportSize);
            FVector3 CenterOrigin, CenterDir;
            CenterView.ScreenToRay(ImVec2(ViewportScreenOrigin.x + ViewportSize.x * 0.5f, ViewportScreenOrigin.y + ViewportSize.y * 0.5f), CenterOrigin, CenterDir);
            if (!FTerrainSculptSystem::Raycast(Terrain, TerrainOrigin, CenterOrigin, CenterDir, SpawnPoint))
            {
                SpawnPoint = CenterOrigin + CenterDir * 100.0f;
            }
            bRampStarted  = false;
            bHasStrokeHit = false;
            return;
        }

        if (BrushUI::HandleBrushKeys(Brush.Radius, kMaxRadius, Brush.Strength))
        {
            ReadoutSeconds = 1.5f;
        }

        if (!bViewportHovered)
        {
            bRampStarted  = false;
            bHasStrokeHit = false;
            return;
        }

        const ImVec2 MousePos = ImGui::GetMousePos();
        const ImVec2 Local    = ImVec2(MousePos.x - ViewportScreenOrigin.x, MousePos.y - ViewportScreenOrigin.y);
        if (Local.x < 0.0f || Local.y < 0.0f || Local.x > ViewportSize.x || Local.y > ViewportSize.y)
        {
            return;
        }

        FVisualizerView View;
        View.SetFromCamera(Camera, ViewportScreenOrigin, ViewportSize);
        FVector3 RayOrigin, RayDir;
        View.ScreenToRay(MousePos, RayOrigin, RayDir);

        FVector3 Hit;
        if (!FTerrainSculptSystem::Raycast(Terrain, TerrainOrigin, RayOrigin, RayDir, Hit))
        {
            // No hit this frame -> stroke is broken; reset continuity bookkeeping.
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                bRampStarted  = false;
                bHasStrokeHit = false;
            }
            return;
        }

        LastHit   = Hit;
        bHitValid = true;

        const ImGuiIO& IO = ImGui::GetIO();

        // On click rather than down, so a held stroke cannot accidentally retarget itself.
        if (Brush.Mode == ETerrainBrushMode::Flatten && IO.KeyCtrl && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            Brush.FlattenHeight = Hit.y - TerrainOrigin.y;
            bFixedFlattenHeight = true;
            return;
        }

        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            bRampStarted  = false;
            bHasStrokeHit = false;
            return;
        }

        // The host suppresses gizmo manipulation entirely here, so nothing under the cursor belongs to it.

        if (Brush.Mode == ETerrainBrushMode::Flatten && !bFixedFlattenHeight && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            Brush.FlattenHeight = Hit.y - TerrainOrigin.y;
        }

        // Ramp captures the start of the stroke once, then drags the end while held.
        if (Brush.Mode == ETerrainBrushMode::Ramp)
        {
            if (!bRampStarted)
            {
                Brush.RampStart = Hit;
                bRampStarted    = true;
            }
            Brush.RampEnd = Hit;
        }

        // Wall-clock delta, since the simulated tick is zero in edit mode and every dab a no-op.
        const float RealDelta = Math::Max(IO.DeltaTime, 0.0f);

        // Applied every frame while held, including a stationary cursor, which is how you dig in place.
        FTerrainSculptDab Dab = Brush;
        Dab.Mode          = IsMomentarySmooth() ? ETerrainBrushMode::Smooth : Brush.Mode;
        Dab.WorldPosition = Hit;
        Dab.TerrainOrigin = TerrainOrigin;
        Dab.DeltaSeconds  = RealDelta;
        Dab.SculptSign    = (bInvertSculpt != IO.KeyAlt) ? int8(-1) : int8(1);

        // Opened before the first edit so the snapshot captures the pre-stroke heightmap.
        if (!bTransactionOpen && Context)
        {
            Context->BeginModeTransaction();
            BeginStoreEdit(Terrain);
            bTransactionOpen = true;
        }

        // Ramp re-applies the whole line each frame, while footprint brushes interpolate dabs along travel.
        if (Dab.Mode == ETerrainBrushMode::Ramp || !bHasStrokeHit)
        {
            FTerrainSculptSystem::ApplyDab(Terrain, Dab);
        }
        else
        {
            const FVector3 Delta = Hit - LastStrokeHit;
            const float Dist    = Math::Length(FVector2(Delta.x, Delta.z));
            const float Spacing = Math::Max(Brush.Radius * 0.25f, 1.0f);
            const int   Steps   = Math::Clamp((int)std::ceil(Dist / Spacing), 1, 32);
            const float StepDt  = RealDelta / float(Steps);
            for (int i = 1; i <= Steps; ++i)
            {
                Dab.WorldPosition = Math::Mix(LastStrokeHit, Hit, float(i) / float(Steps));
                Dab.DeltaSeconds  = StepDt;
                FTerrainSculptSystem::ApplyDab(Terrain, Dab);
            }
        }

        LastStrokeHit = Hit;
        bHasStrokeHit = true;
    }

    bool FTerrainEditMode::IsMomentarySmooth() const
    {
        // Paint and Ramp keep Shift, since smoothing in their place would surprise rather than help.
        return ImGui::GetIO().KeyShift && Brush.Mode != ETerrainBrushMode::Paint && Brush.Mode != ETerrainBrushMode::Ramp;
    }

    void FTerrainEditMode::DrawOverlay(CWorld* World, ImVec2 ViewportScreenOrigin, ImVec2 ViewportSize, const SCameraComponent& Camera)
    {
        if (!bHitValid || !World)
        {
            return;
        }

        FVisualizerView View;
        View.SetFromCamera(Camera, ViewportScreenOrigin, ViewportSize);

        ImVec2 Center;
        if (!View.WorldToScreen(LastHit, Center))
        {
            return;
        }

        ImDrawList* Draw = ImGui::GetWindowDrawList();

        const ECS::FEntity TerrainEntity = FindPreferredTerrain(World);
        const STerrainComponent* Terrain = TerrainEntity != ECS::NullEntity ? World->TryGetComponent<STerrainComponent>(TerrainEntity) : nullptr;
        const FVector3 TerrainOrigin     = Terrain != nullptr ? World->GetEntityTransform(TerrainEntity).GetLocation() : FVector3(0.0f);
        auto OnGround = [&](FVector3& P)
        {
            if (Terrain != nullptr)
            {
                FTerrainSculptSystem::SampleHeight(*Terrain, TerrainOrigin, P.x, P.z, P.y);
            }
        };

        const ETerrainBrushMode StrokeMode = IsMomentarySmooth() ? ETerrainBrushMode::Smooth : Brush.Mode;
        const bool bInverted = bInvertSculpt != ImGui::GetIO().KeyAlt;
        ImU32 Color = GetTerrainTool(StrokeMode).Color;
        if (bInverted && (StrokeMode == ETerrainBrushMode::Sculpt || StrokeMode == ETerrainBrushMode::Noise))
        {
            Color = kLowerColor;
        }
        else if (StrokeMode == ETerrainBrushMode::Paint)
        {
            Color = kLayerSwatchColors[Math::Clamp(Brush.ActiveLayer, 0, int32(GTerrainMaxLayers) - 1)];
        }

        BrushUI::DrawRing(Draw, View, LastHit, Brush.Radius, BrushUI::ScaleColor(Color, 1.0f, 0.9f), 2.0f, OnGround);
        // The core, inside which the brush works at full strength.
        if (Brush.Falloff > 0.02f)
        {
            BrushUI::DrawRing(Draw, View, LastHit, Brush.Radius * (1.0f - Brush.Falloff), BrushUI::ScaleColor(Color, 1.0f, 0.45f), 1.0f, OnGround);
        }
        if (StrokeMode == ETerrainBrushMode::Flatten)
        {
            const float TargetY = TerrainOrigin.y + Brush.FlattenHeight;
            BrushUI::DrawRing(Draw, View, LastHit, Brush.Radius, BrushUI::ScaleColor(Color, 1.0f, 0.6f), 1.0f, [TargetY](FVector3& P) { P.y = TargetY; });
        }
        Draw->AddCircleFilled(Center, 3.0f, IM_COL32(255, 255, 255, 220));

        // What the brush will do and how strongly, shown when a modifier changes it or a shortcut just did.
        char Readout[96] = {};
        if (ReadoutSeconds > 0.0f)
        {
            ImFormatString(Readout, sizeof(Readout), "%.0f m  %.0f%%", Brush.Radius, Brush.Strength * 100.0f);
        }
        else if (StrokeMode != Brush.Mode)
        {
            ImFormatString(Readout, sizeof(Readout), "%s", GetTerrainTool(StrokeMode).Label);
        }
        else if (bInverted && (StrokeMode == ETerrainBrushMode::Sculpt || StrokeMode == ETerrainBrushMode::Noise || StrokeMode == ETerrainBrushMode::Paint))
        {
            ImFormatString(Readout, sizeof(Readout), "%s", StrokeMode == ETerrainBrushMode::Paint ? "Erase" : "Lower");
        }
        if (Readout[0] != '\0')
        {
            BrushUI::CursorLabel(Draw, Center, Readout, Color);
        }

        // Anchor, live cursor and a thin perpendicular pair showing the half-width corridor.
        if (Brush.Mode == ETerrainBrushMode::Ramp && bRampStarted)
        {
            ImVec2 Anchor;
            if (View.WorldToScreen(Brush.RampStart, Anchor))
            {
                Draw->AddCircleFilled(Anchor, 4.0f, IM_COL32( 80, 220, 255, 220));
                Draw->AddLine(Anchor, Center, IM_COL32( 80, 220, 255, 220), 2.0f);
            }

            const FVector2 AB2 = FVector2(Brush.RampEnd.x - Brush.RampStart.x, Brush.RampEnd.z - Brush.RampStart.z);
            const float Len = Math::Length(AB2);
            if (Len > 1e-3f)
            {
                const FVector2 N = FVector2(-AB2.y, AB2.x) / Len;
                const FVector3 N3 = FVector3(N.x, 0.0f, N.y) * Brush.RampHalfWidth;

                ImVec2 P0, P1;
                if (View.WorldToScreen(Brush.RampStart + N3, P0) && View.WorldToScreen(Brush.RampEnd + N3, P1))
                {
                    Draw->AddLine(P0, P1, IM_COL32( 80, 220, 255, 160), 1.0f);
                }
                if (View.WorldToScreen(Brush.RampStart - N3, P0) && View.WorldToScreen(Brush.RampEnd - N3, P1))
                {
                    Draw->AddLine(P0, P1, IM_COL32( 80, 220, 255, 160), 1.0f);
                }
            }
        }
    }
}
