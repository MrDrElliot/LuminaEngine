#include "TextureEditorTool.h"
#include "UI/InfoTable.h"

#include "Assets/AssetTypes/Textures/Texture.h"
#include "Platform/Process/PlatformProcess.h"
#include "Tools/Export/AssetExport.h"
#include "Assets/AssetTypes/Textures/TextureArray.h"
#include "Assets/AssetTypes/Textures/TextureAtlas.h"
#include "Assets/AssetTypes/Textures/TextureRenderTarget.h"
#include "Assets/Factories/TextureFactory/TextureFactory.h"
#include "Assets/Factories/TextureFactory/TextureArrayFactory.h"
#include "Assets/Factories/TextureFactory/TextureAtlasFactory.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Package/Package.h"
#include "Core/Object/Package/Thumbnail/PackageThumbnail.h"
#include "Renderer/RenderManager.h"
#include "Renderer/TextureStreamingManager.h"
#include "Tools/UI/ImGui/ImGuiFonts.h"
#include "Tools/UI/ImGui/ImGuiRenderer.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Tools/UI/ImGui/ImGuiXNumeric.h"
#include "Core/Reflection/PropertyChangedEvent.h"
#include "Log/Log.h"
#include "Containers/StringFormat.h"

namespace Lumina
{
    const char* TexturePreviewName           = "TexturePreview";
    const char* TexturePropertiesName        = "TextureProperties";

    static const char* StockSamplerLabel(RHI::EStockSampler Sampler)
    {
        switch (Sampler)
        {
        case RHI::EStockSampler::LinearClamp:  return "Linear, Clamp";
        case RHI::EStockSampler::LinearMirror: return "Linear, Mirror";
        case RHI::EStockSampler::PointWrap:    return "Nearest, Wrap";
        case RHI::EStockSampler::PointClamp:   return "Nearest, Clamp";
        case RHI::EStockSampler::PointMirror:  return "Nearest, Mirror";
        case RHI::EStockSampler::AnisoWrap:    return "Anisotropic, Wrap";
        case RHI::EStockSampler::AnisoClamp:   return "Anisotropic, Clamp";
        case RHI::EStockSampler::AnisoMirror:  return "Anisotropic, Mirror";
        case RHI::EStockSampler::LinearWrap:
        default:                               return "Linear, Wrap";
        }
    }

    void FTextureEditorTool::OnPropertyEditFinished(const FPropertyChangedEvent& Event)
    {
        if (CTextureRenderTarget* RenderTarget = Cast<CTextureRenderTarget>(Asset.Get()))
        {
            RenderTarget->BuildResource();
            return;
        }

        // Never Stream, Filter and Address Mode carry no RequiresRecook, since no stored pixel depends on them.
        if (Event.Property == nullptr || !Event.Property->HasEditorFlag(EPropertyEditorFlags::RequiresRecook))
        {
            return;
        }

        CTexture* Texture = Cast<CTexture>(Asset.Get());
        if (Texture == nullptr)
        {
            return;
        }

        if (RecookForPropertyChange(Texture))
        {
            ImGuiX::Notifications::NotifySuccess("Recooked '{0}' ({1})",
                *Texture->GetName(), *Event.PropertyName);
        }
        else
        {
            ImGuiX::Notifications::NotifyError("Recook failed for '{0}' -- check log",
                *Texture->GetName());
        }
    }

    // Undo restores only the settings, so the pixels are cooked again to match them.
    void FTextureEditorTool::OnPostUndoRedo()
    {
        FAssetEditorTool::OnPostUndoRedo();

        if (CTextureRenderTarget* RenderTarget = Cast<CTextureRenderTarget>(Asset.Get()))
        {
            RenderTarget->BuildResource();
            return;
        }

        CTexture* Texture = Cast<CTexture>(Asset.Get());
        if (Texture != nullptr && !RecookForPropertyChange(Texture))
        {
            ImGuiX::Notifications::NotifyError("Recook failed for '{0}', see the log.", *Texture->GetName());
        }
    }

    bool FTextureEditorTool::RecookForPropertyChange(CTexture* Texture)
    {
        if (CTextureArray* Array = Cast<CTextureArray>(Texture))
        {
            return CTextureArrayFactory::Rebuild(Array);
        }

        if (CTextureAtlas* Atlas = Cast<CTextureAtlas>(Texture))
        {
            return CTextureAtlasFactory::Rebuild(Atlas);
        }

        // Pristine bytes, on disk or stored on the asset, make an edit replace the last cook rather than layer on it.
        if (!Texture->SourcePath.IsEmpty() || Texture->HasSourceFile())
        {
            return CTextureFactory::Recook(Texture);
        }

        if (!SourcelessBaseline.IsSet())
        {
            Import::Textures::FTextureImportResult Recovered;
            if (!CTextureFactory::RecoverSourceImage(Texture, Recovered))
            {
                LOG_ERROR("TextureEditor: '{0}' has no source file and its cooked format cannot be decoded; "
                          "settings changes cannot be applied.", *Texture->GetName());
                return false;
            }

            // Only an asset imported before sources were stored lands here; a reimport fixes it for good.
            SourcelessBaseline = Move(Recovered);
        }

        // Copied, since CookFromSource consumes what it is given and the baseline has to survive.
        Import::Textures::FTextureImportResult Working = SourcelessBaseline.GetValue();
        return CTextureFactory::CookFromSource(Texture, Working);
    }

    void FTextureEditorTool::OnAssetDataChangedExternally()
    {
        // The baseline describes pixels that have just been replaced.
        SourcelessBaseline.Reset();
        FAssetEditorTool::OnAssetDataChangedExternally();
    }

    bool FTextureEditorTool::DrawSourceTextureList(TVector<TStrongObjectPtr<CTexture>>& Sources, const char* EntryNoun)
    {
        int RemoveIndex = -1;
        int MoveFrom    = -1;
        int MoveTo      = -1;
        for (int32 i = 0; i < Sources.Num(); ++i)
        {
            const TStrongObjectPtr<CTexture>& Entry = Sources[i];

            ImGui::PushID((int)i);
            ImGui::Text("%2d", i);
            ImGui::SameLine(40);
            ImGui::TextUnformatted(Entry.IsValid() ? *Entry->GetName() : "<missing>");

            // An array's slice index is its list position, so reordering must not need a clear and re-add.
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - 66.0f);
            ImGui::BeginDisabled(i == 0);
            if (ImGui::SmallButton("^")) { MoveFrom = (int)i; MoveTo = (int)i - 1; }
            ImGui::EndDisabled();

            ImGui::SameLine();
            ImGui::BeginDisabled(i + 1 >= Sources.Num());
            if (ImGui::SmallButton("v")) { MoveFrom = (int)i; MoveTo = (int)i + 1; }
            ImGui::EndDisabled();

            ImGui::SameLine();
            if (ImGui::SmallButton("X")) { RemoveIndex = (int)i; }
            ImGui::PopID();
        }

        bool bChanged = false;
        if (MoveFrom >= 0)
        {
            BeginAssetTransaction(*Format("Reorder {}", EntryNoun));
            Sources.Swap(MoveFrom, MoveTo);
            EndAssetTransaction();
            bChanged = true;
        }
        if (RemoveIndex >= 0)
        {
            BeginAssetTransaction(*Format("Remove {}", EntryNoun));
            Sources.RemoveAt(RemoveIndex);
            EndAssetTransaction();
            bChanged = true;
        }

        ImGui::Spacing();

        // Sources are texture assets, so they come from the browser and survive the project moving machines.
        ImGui::Button("Drop textures here to add them", ImVec2(-1, 0));
        if (ImGui::BeginDragDropTarget())
        {
            if (CTexture* Dropped = DragDrop::AcceptAsset<CTexture>())
            {
                // Arrays, atlases and render targets have no single source image to copy or pack.
                if (Dropped->IsA<CTextureArray>() || Dropped->IsA<CTextureAtlas>() || Dropped->IsA<CTextureRenderTarget>())
                {
                    ImGuiX::Notifications::NotifyError("'{0}' is not a plain texture", *Dropped->GetName());
                }
                else
                {
                    BeginAssetTransaction(*Format("Add {}", EntryNoun));
                    Sources.Add(Dropped);
                    EndAssetTransaction();
                    bChanged = true;
                }
            }
            ImGui::EndDragDropTarget();
        }

        if (bChanged)
        {
            Asset->MarkPackageDirty();
        }
        return bChanged;
    }

    const SAtlasSprite* FTextureEditorTool::DrawAtlasSpriteOutlines(ImDrawList* DrawList, const CTextureAtlas* Atlas, ImVec2 ImageMin, ImVec2 ImageSize) const
    {
        const ImVec2 Mouse = ImGui::GetMousePos();
        const SAtlasSprite* Hovered = nullptr;
        for (const SAtlasSprite& Sprite : Atlas->Sprites)
        {
            const ImVec2 Min(ImageMin.x + Sprite.UVRect.x * ImageSize.x, ImageMin.y + Sprite.UVRect.y * ImageSize.y);
            const ImVec2 Max(ImageMin.x + Sprite.UVRect.z * ImageSize.x, ImageMin.y + Sprite.UVRect.w * ImageSize.y);
            const bool bHovered = Mouse.x >= Min.x && Mouse.x < Max.x && Mouse.y >= Min.y && Mouse.y < Max.y;
            Hovered = bHovered ? &Sprite : Hovered;
            DrawList->AddRect(Min, Max, bHovered ? IM_COL32(255, 210, 80, 255) : IM_COL32(90, 200, 255, 110), 0.0f, bHovered ? 2.0f : 1.0f);
        }
        return Hovered;
    }

    void FTextureEditorTool::PackAtlas(CTextureAtlas* Atlas)
    {
        if (CTextureAtlasFactory::Rebuild(Atlas))
        {
            ImGuiX::Notifications::NotifySuccess("Packed {0} sprites into '{1}'", Atlas->GetNumSprites(), *Atlas->GetName());
        }
        else
        {
            ImGuiX::Notifications::NotifyError("Packing failed for '{0}', see the log.", *Atlas->GetName());
        }
    }

    void FTextureEditorTool::OnInitialize()
    {
        CreateToolWindow(TexturePreviewName, [&](bool bFocused)
        {
            CTexture* Texture = Cast<CTexture>(Asset.Get());
            if (!Texture || Texture->TextureResource == nullptr)
            {
                return;
            }

            // Set before the early-outs, since an array still building is as much on screen as one that draws.
            bPreviewDrawnSinceUpdate = true;

            // An unbuilt array or atlas has no GPU image, so say what to do rather than sample the null slot.
            const CTextureArray* PreviewArray = Cast<CTextureArray>(Texture);
            const CTextureAtlas* PreviewAtlas = Cast<CTextureAtlas>(Texture);
            const bool bUnbuiltArray = PreviewArray != nullptr && PreviewArray->GetNumLayers() == 0;
            const bool bUnbuiltAtlas = PreviewAtlas != nullptr && PreviewAtlas->Sprites.IsEmpty();
            if (bUnbuiltArray || bUnbuiltAtlas)
            {
                auto CenteredText = [](const char* Text)
                {
                    const float Width = ImGui::GetContentRegionAvail().x;
                    const float TextW = ImGui::CalcTextSize(Text).x;
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImMax((Width - TextW) * 0.5f, 0.0f));
                    ImGui::TextUnformatted(Text);
                };

                ImGui::Dummy(ImVec2(0.0f, ImGui::GetContentRegionAvail().y * 0.4f));
                CenteredText(bUnbuiltArray ? "No layers built yet." : "No sprites packed yet.");
                CenteredText(bUnbuiltArray ? "Add sources under Array Layers, then press Build Array."
                                           : "Drop textures under Atlas Sprites to pack them.");
                return;
            }

            // New-heap sampling by ResourceID (per-mip preview deferred until the new RHI exposes mip SRVs).
            const int32 TexResourceID = Texture->GetResourceID();
            ImTextureID TextureID = (ImTextureID)(TexResourceID >= 0 ? (uint32)TexResourceID : 0u);

            const FTextureResource::FDescription& ImageDesc = Texture->TextureResource->ImageDescription;

            // Float texels are linear radiance, which drives both the display transform and the exposure control.
            const bool bIsHDRPreview =
                ImageDesc.Format == EFormat::RGBA16_FLOAT ||
                ImageDesc.Format == EFormat::RGBA32_FLOAT ||
                ImageDesc.Format == EFormat::R11G11B10_FLOAT;

            // Clamped every frame, since a rebuild can shorten the array and an out-of-range layer is undefined.
            if (PreviewArray != nullptr)
            {
                const uint32 Layers = PreviewArray->GetNumLayers();
                PreviewSlice = ImMin(PreviewSlice, Layers - 1u);

                ImGui::TextUnformatted("Slice");
                ImGui::SameLine(60);
                ImGui::SetNextItemWidth(-1);
                if (Layers > 1)
                {
                    int SliceInt = (int)PreviewSlice;
                    if (ImGuiX::SliderInt("##ArraySlice", &SliceInt, 0, (int)Layers - 1, "%d"))
                    {
                        PreviewSlice = (uint32)ImClamp(SliceInt, 0, (int)Layers - 1);
                    }
                }
                else
                {
                    ImGui::TextDisabled("0 (single layer)");
                }
                ImGui::Separator();
            }

            // Captured AFTER the picker, or the checkerboard and image would paint over the slider.
            ImVec2 WindowSize = ImGui::GetContentRegionAvail();
            ImVec2 WindowPos  = ImGui::GetCursorScreenPos();

            if (ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows))
            {
                float Wheel = ImGui::GetIO().MouseWheel;
                if (Wheel != 0.0f)
                {
                    float ZoomSpeed = ImGui::GetIO().KeyCtrl ? 0.025f : 0.25f;
                    ZoomFactor += Wheel * ZoomSpeed;
                    ZoomFactor = ImClamp(ZoomFactor, 0.1f, 20.0f);
                }

                if (ImGui::IsMouseDragging(ImGuiMouseButton_Right) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
                {
                    ImVec2 MouseDelta = ImGui::GetIO().MouseDelta;
                    PanOffset.x += MouseDelta.x;
                    PanOffset.y += MouseDelta.y;
                }

                // Reset view on double-click
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                {
                    ZoomFactor = 1.0f;
                    PanOffset = ImVec2(0, 0);
                }
            }

            ImDrawList* DrawList = ImGui::GetWindowDrawList();
            const int CheckerSize = 16;
            const ImU32 CheckerColor1 = IM_COL32(50, 50, 55, 255);
            const ImU32 CheckerColor2 = IM_COL32(40, 40, 45, 255);

            for (int y = 0; y < (int)WindowSize.y; y += CheckerSize)
            {
                for (int x = 0; x < (int)WindowSize.x; x += CheckerSize)
                {
                    bool isEven = ((x / CheckerSize) + (y / CheckerSize)) % 2 == 0;
                    ImU32 color = isEven ? CheckerColor1 : CheckerColor2;
                    DrawList->AddRectFilled(ImVec2(WindowPos.x + x, WindowPos.y + y), ImVec2(WindowPos.x + x + CheckerSize, WindowPos.y + y + CheckerSize), color);
                }
            }

            ImVec2 TextureSize = ImVec2((float)ImageDesc.Extent.x, (float)ImageDesc.Extent.y);
            ImVec2 ScaledSize = ImVec2(TextureSize.x * ZoomFactor, TextureSize.y * ZoomFactor);
            ImVec2 CenterPos = ImVec2(WindowPos.x + (WindowSize.x - ScaledSize.x) * 0.5f + PanOffset.x,WindowPos.y + (WindowSize.y - ScaledSize.y) * 0.5f + PanOffset.y);

            // Draw border around texture
            DrawList->AddRect(
                ImVec2(CenterPos.x - 1, CenterPos.y - 1),
                ImVec2(CenterPos.x + ScaledSize.x + 1, CenterPos.y + ScaledSize.y + 1),
                IM_COL32(100, 100, 120, 255),
                0.0f,
                2.0f,
                0);

            const bool bIsArrayPreview = (PreviewArray != nullptr);
            if (bIsArrayPreview)
            {
                ImGuiX::BeginArrayPreview(DrawList, PreviewSlice, Texture->SamplesLinearColor());
            }
            else
            {
                ImGuiX::BeginTextureDisplay(DrawList, Texture, bIsHDRPreview ? ExposureStops : 0.0f, bToneMapPreview);
            }

            DrawList->AddImage(
                TextureID,
                CenterPos,
                ImVec2(CenterPos.x + ScaledSize.x, CenterPos.y + ScaledSize.y),
                ImVec2(0, 0),
                ImVec2(1, 1)
            );

            if (bIsArrayPreview)
            {
                ImGuiX::EndArrayPreview(DrawList);
            }
            else
            {
                ImGuiX::EndTextureDisplay(DrawList);
            }

            const SAtlasSprite* HoveredSprite = nullptr;
            if (PreviewAtlas != nullptr)
            {
                HoveredSprite = DrawAtlasSpriteOutlines(DrawList, PreviewAtlas, CenterPos, ScaledSize);
            }

            ImVec2 MousePos = ImGui::GetMousePos();
            bool isOverTexture = MousePos.x >= CenterPos.x && MousePos.x <= CenterPos.x + ScaledSize.x &&
                MousePos.y >= CenterPos.y && MousePos.y <= CenterPos.y + ScaledSize.y;

            if (ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows) && isOverTexture)
            {
                float NormX = (MousePos.x - CenterPos.x) / ScaledSize.x;
                float NormY = (MousePos.y - CenterPos.y) / ScaledSize.y;
                int PixelX = (int)(NormX * TextureSize.x);
                int PixelY = (int)(NormY * TextureSize.y);

                // Draw crosshair
                const ImU32 CrosshairColor = IM_COL32(255, 255, 255, 180);
                DrawList->AddLine(ImVec2(CenterPos.x, MousePos.y), ImVec2(CenterPos.x + ScaledSize.x, MousePos.y), CrosshairColor);
                DrawList->AddLine(ImVec2(MousePos.x, CenterPos.y), ImVec2(MousePos.x, CenterPos.y + ScaledSize.y), CrosshairColor);

                // Pixel info tooltip
                ImGui::BeginTooltip();
                ImGui::Text("Pixel: [%d, %d]", PixelX, PixelY);
                ImGui::Text("UV: [%.3f, %.3f]", NormX, NormY);
                if (HoveredSprite != nullptr)
                {
                    const FVector4& UV = HoveredSprite->UVRect;
                    ImGui::Separator();
                    ImGui::Text("Sprite: %s", *HoveredSprite->Name.ToString());
                    ImGui::Text("UV Rect: [%.4f, %.4f] to [%.4f, %.4f]", UV.x, UV.y, UV.z, UV.w);
                }
                ImGui::EndTooltip();
            }

            ImGui::SetCursorScreenPos(ImVec2(WindowPos.x + 10, WindowPos.y + 10));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(20, 20, 25, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12, 10));

            if (ImGui::BeginChild("##Toolbar", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding))
            {
                // The preview samples through the bindless 2D path, which takes no explicit LOD to slide.

                // Only for float-format textures, so the toolbar carries no unused controls on an LDR asset.
                if (bIsHDRPreview)
                {
                    if (ImageDesc.NumMips > 1)
                    {
                        ImGui::SameLine(0, 20);
                    }
                    ImGui::Text("Exposure:");
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(140);
                    ImGuiX::SliderFloat("##Exposure", &ExposureStops, -8.0f, 4.0f, "%+.1f stops");
                    ImGuiX::TextTooltip("Exposure bias on the preview, in stops. The image is tone-mapped with the same transform the viewport uses, so 0 stops shows the texture as the scene sees it; dial down to read detail in bright regions.");

                    ImGui::SameLine(0, 20);
                    ImGui::Checkbox("Tone Map", &bToneMapPreview);
                    ImGuiX::TextTooltip("{}", "Off shows the stored values with only sRGB encoding, so an image cooked from an 8-bit source reads as that source.");
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor();

            ImGui::SetCursorScreenPos(ImVec2(WindowPos.x + 10, WindowPos.y + WindowSize.y - 35));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(20, 20, 25, 230));
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12, 8));

            if (ImGui::BeginChild("##InfoBar", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding))
            {
                ImGui::Text("%.0f%% | %dx%d | Pan: [%.0f, %.0f]",
                    ZoomFactor * 100.0f,
                    (int)TextureSize.x,
                    (int)TextureSize.y,
                    PanOffset.x,
                    PanOffset.y
                );
                ImGui::SameLine(0, 20);
                ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f), "RMB/MMB: Pan | Scroll: Zoom | Ctrl+Scroll: Fine Zoom | Double-Click: Reset");
            }
            ImGui::EndChild();
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor();
        });
    
        CreateToolWindow(TexturePropertiesName, [&](bool bFocused)
        {
            CTexture* Texture = Cast<CTexture>(Asset.Get());
            if (!Texture)
            {
                return;
            }
            // A texture created empty has no image until one is imported into it.
            if (Texture->TextureResource == nullptr)
            {
                ImGui::TextDisabled("%s has no image yet. Import one to see its details.", *Texture->GetName());
                return;
            }
        
            const FTextureResource::FDescription& ImageDesc = Texture->TextureResource->ImageDescription;
        
            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Large);
            ImGui::TextColored(ImVec4(0.4f, 0.8f, 1.0f, 1.0f), "%s", *Texture->GetName());
            ImGuiX::Font::PopFont();
            
            ImGui::Spacing();
        
            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Large);
            ImGui::SeparatorText("Texture Information");
            ImGuiX::Font::PopFont();
            
            ImGui::Spacing();
        
            if (ImGui::BeginTable("##TextureInfo", 2, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
            {
                ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 150.0f);
                ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableHeadersRow();
            
                ImVec4 dimensionColor(0.5f, 0.9f, 0.5f, 1.0f);
                const char* TypeLabel = Texture->IsA<CTextureRenderTarget>() ? "Render Target"
                                      : Texture->IsA<CTextureArray>() ? "2D Texture Array"
                                      : Texture->IsA<CTextureAtlas>() ? "Texture Atlas" : "2D Texture";
                InfoTable::Row("Type", TypeLabel, &dimensionColor);
                InfoTable::Row("Resolution", Format("{}", ImageDesc.Extent.x) + " x " + Format("{}", ImageDesc.Extent.y));

                // Format
                const FFormatInfo& FormatInfo = RHI::Format::Info(ImageDesc.Format);
                InfoTable::Row("Pixel Format", FString(FormatInfo.Name));
                
                // Memory
                const size_t MemorySizeBytes = Texture->TextureResource->CalcTotalSizeBytes();
                const ImVec4 memoryColor = MemorySizeBytes > 50 * Constants::kMiB ? ImVec4(1.0f, 0.4f, 0.4f, 1.0f)
                                         : MemorySizeBytes > 10 * Constants::kMiB ? ImVec4(1.0f, 0.7f, 0.3f, 1.0f)
                                         : ImVec4(0.7f, 1.0f, 0.7f, 1.0f);
                InfoTable::Row("Memory Size", ImGuiX::FormatSize(MemorySizeBytes), &memoryColor);
            
                ImGui::EndTable();
            }
        
            ImGui::Spacing();
            ImGui::Spacing();
        
            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Large);
            ImGui::SeparatorText("Mipmap Chain");
            ImGuiX::Font::PopFont();
            
            ImGui::Spacing();
        
            if (ImageDesc.NumMips > 1)
            {
                // Summary stats
                uint64 totalMipMemory = 0;
                uint64 baseMipMemory = 0;
                
                if (!Texture->TextureResource->Mips.IsEmpty())
                {
                    // SizeBytes(), not Pixels.Num(), since a non-resident streamed mip would report as 0 B.
                    baseMipMemory = Texture->TextureResource->Mips[0].SizeBytes();
                    for (const auto& Mip : Texture->TextureResource->Mips)
                    {
                        totalMipMemory += Mip.SizeBytes();
                    }
                }
                
                float mipOverhead = baseMipMemory > 0 ? ((float)(totalMipMemory - baseMipMemory) / (float)baseMipMemory * 100.0f) : 0.0f;
                
                ImGui::Text("Total Mip Levels: ");
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(0.5f, 0.9f, 1.0f, 1.0f), "%u", ImageDesc.NumMips);
                
                ImGui::Text("Memory Overhead: ");
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(0.9f, 0.7f, 0.4f, 1.0f), "%.1f%%", mipOverhead);
                ImGui::SameLine();
                ImGui::TextDisabled("(~33%% is typical)");
        
                ImGui::Spacing();
        
                // Mip level table
                if (ImGui::BeginTable("##MipLevels", 5, 
                    ImGuiTableFlags_Borders | 
                    ImGuiTableFlags_RowBg | 
                    ImGuiTableFlags_ScrollY |
                    ImGuiTableFlags_SizingFixedFit,
                    ImVec2(0.0f, Math::Min(300.0f, ImGui::GetContentRegionAvail().y * 0.5f))))
                {
                    ImGui::TableSetupScrollFreeze(0, 1);
                    ImGui::TableSetupColumn("Level", ImGuiTableColumnFlags_WidthFixed, 50.0f);
                    ImGui::TableSetupColumn("Resolution", ImGuiTableColumnFlags_WidthFixed, 100.0f);
                    ImGui::TableSetupColumn("Texels", ImGuiTableColumnFlags_WidthFixed, 90.0f);
                    ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 80.0f);
                    ImGui::TableSetupColumn("% of Total", ImGuiTableColumnFlags_WidthFixed, 80.0f);
                    ImGui::TableHeadersRow();
        
                    for (uint32 i = 0; i < ImageDesc.NumMips; ++i)
                    {
                        ImGui::TableNextRow();
                        
                        uint32 mipWidth = Math::Max<uint32>(1u, ImageDesc.Extent.x >> i);
                        uint32 mipHeight = Math::Max<uint32>(1u, ImageDesc.Extent.y >> i);
                        uint32 mipTexels = mipWidth * mipHeight;
                        
                        // Calculate expected memory size
                        uint32 bytesPerBlock = RHI::Format::BytesPerBlock(ImageDesc.Format);
                        uint64 expectedSize = (uint64)mipWidth * mipHeight * bytesPerBlock;
                        
                        // Get actual size if available
                        uint64 actualSize = expectedSize;
                        if (i < static_cast<uint32>(Texture->TextureResource->Mips.Num()))
                        {
                            actualSize = Texture->TextureResource->Mips[i].SizeBytes();
                        }
                        
                        float percentOfTotal = totalMipMemory > 0 ? ((float)actualSize / (float)totalMipMemory * 100.0f) : 0.0f;
        
                        // Level number
                        ImGui::TableSetColumnIndex(0);
                        if (i == 0)
                        {
                            ImGui::TextColored(ImVec4(0.5f, 0.9f, 1.0f, 1.0f), "%u", i);
                        }
                        else
                        {
                            ImGui::Text("%u", i);
                        }
        
                        // Resolution
                        ImGui::TableSetColumnIndex(1);
                        ImGui::Text("%ux%u", mipWidth, mipHeight);
        
                        // Texel count
                        ImGui::TableSetColumnIndex(2);
                        if (mipTexels >= 1000000)
                        {
                            ImGui::Text("%.2fM", mipTexels / 1000000.0f);
                        }
                        else if (mipTexels >= 1000)
                        {
                            ImGui::Text("%.1fK", mipTexels / 1000.0f);
                        }
                        else
                        {
                            ImGui::Text("%u", mipTexels);
                        }
        
                        // Size
                        ImGui::TableSetColumnIndex(3);
                        ImGuiX::TextUnformatted(ImGuiX::FormatSize(actualSize));
        
                        // Percentage
                        ImGui::TableSetColumnIndex(4);
                        if (i == 0)
                        {
                            ImGui::TextColored(ImVec4(0.9f, 0.7f, 0.4f, 1.0f), "%.1f%%", percentOfTotal);
                        }
                        else
                        {
                            ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f), "%.1f%%", percentOfTotal);
                        }
                    }
        
                    ImGui::EndTable();
                }
            }
            else
            {
                ImGui::TextDisabled("No mipmaps generated (single mip level only)");
            }
        
            ImGui::Spacing();
            ImGui::Spacing();

            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Large);
            ImGui::SeparatorText("Statistics");
            ImGuiX::Font::PopFont();

            ImGui::Spacing();

            float aspectRatio = (float)ImageDesc.Extent.x / (float)ImageDesc.Extent.y;
            uint32 baseTexels = ImageDesc.Extent.x * ImageDesc.Extent.y;
            
            if (ImGui::BeginTable("##Stats", 2, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp))
            {
                ImGui::TableSetupColumn("##Label", ImGuiTableColumnFlags_WidthFixed, 150.0f);
                ImGui::TableSetupColumn("##Value", ImGuiTableColumnFlags_WidthStretch);
                
                char aspectStr[32];
                snprintf(aspectStr, sizeof(aspectStr), "%.3f:1", aspectRatio);
                InfoTable::Row("Aspect Ratio:", aspectStr);
                
                InfoTable::Row("Base Mip Texels:", Format("{}", baseTexels));
                
                if (ImageDesc.NumMips > 1)
                {
                    uint64 mipChainTexels = 0;
                    for (uint32 i = 0; i < ImageDesc.NumMips; ++i)
                    {
                        uint32 mipWidth = Math::Max<uint32>(1u, ImageDesc.Extent.x >> i);
                        uint32 mipHeight = Math::Max<uint32>(1u, ImageDesc.Extent.y >> i);
                        mipChainTexels += mipWidth * mipHeight;
                    }
                    InfoTable::Row("Total Mip Texels:", Format("{}", mipChainTexels));
                    
                    float texelIncrease = ((float)mipChainTexels / (float)baseTexels - 1.0f) * 100.0f;
                    char texelIncStr[32];
                    snprintf(texelIncStr, sizeof(texelIncStr), "+%.1f%%", texelIncrease);
                    InfoTable::Row("Texel Increase:", texelIncStr);
                }
        
                ImGui::EndTable();
            }
        
            ImGui::Spacing();
            ImGui::Spacing();
            
            // Only for CTextureArray, since a plain texture has no layers and the section would be dead UI.
            if (CTextureArray* Array = Cast<CTextureArray>(Texture))
            {
                ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Large);
                ImGui::SeparatorText("Array Layers");
                ImGuiX::Font::PopFont();

                ImGui::Spacing();
                ImGui::Text("%u layer(s) built", Array->GetNumLayers());
                ImGuiX::TextTooltip("Sample a layer in a material with TextureSampleArray; Slice 0 is the first entry below.");

                ImGui::Spacing();
                DrawSourceTextureList(Array->SourceTextures, "Texture Array Layer");
                ImGuiX::TextTooltip("Appended as the next slice. Every layer must match layer 0's size and format, "
                                    "or enable Resize Layers To First.");

                ImGui::Spacing();
                const bool bCanBuild = !Array->SourceTextures.IsEmpty();
                ImGui::BeginDisabled(!bCanBuild);
                if (ImGui::Button("Build Array##TextureArray", ImVec2(-1, 0)))
                {
                    if (CTextureArrayFactory::Rebuild(Array))
                    {
                        ImGuiX::Notifications::NotifySuccess("Built '{0}' with {1} layers",
                            *Array->GetName(), Array->GetNumLayers());
                    }
                    else
                    {
                        ImGuiX::Notifications::NotifyError("Build failed for '{0}' -- check log",
                            *Array->GetName());
                    }
                }
                ImGui::EndDisabled();
                ImGuiX::TextTooltip("Re-cooks every layer from its source file, in list order, into one Texture2DArray.");

                ImGui::Spacing();
                ImGui::Spacing();
            }

            if (CTextureAtlas* Atlas = Cast<CTextureAtlas>(Texture))
            {
                ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Large);
                ImGui::SeparatorText("Atlas Sprites");
                ImGuiX::Font::PopFont();

                ImGui::Spacing();
                ImGui::Text("%d sprite(s) packed", Atlas->GetNumSprites());
                ImGuiX::TextTooltip("Each sprite is named after its source texture. Look its UV rectangle up with "
                                    "GetSpriteUVRect, or hover the preview to read it.");

                ImGui::Spacing();
                if (DrawSourceTextureList(Atlas->SourceTextures, "Texture Atlas Sprite") && !Atlas->SourceTextures.IsEmpty())
                {
                    PackAtlas(Atlas);
                }
                ImGuiX::TextTooltip("Any size mixes freely. The atlas repacks when this list changes, and with Auto "
                                    "Rebuild on, whenever one of these textures is reimported or recooked.");

                ImGui::Spacing();
                ImGui::BeginDisabled(Atlas->SourceTextures.IsEmpty());
                if (ImGui::Button("Pack Atlas##TextureAtlas", ImVec2(-1, 0)))
                {
                    PackAtlas(Atlas);
                }
                ImGui::EndDisabled();
                ImGuiX::TextTooltip("Packs every source into one sheet and cooks it with the compression and mip settings below.");

                ImGui::Spacing();
                ImGui::Spacing();
            }

            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Large);
            ImGui::SeparatorText("Settings");
            ImGuiX::Font::PopFont();

            ImGui::Spacing();

            // Reflected rather than hand-drawn, so the table stays complete as settings are added.
            PropertyTable.DrawTree();

            ImGui::Spacing();

            // The settings above are recorded, not applied, so the chain is whatever the last cook produced.
            if (Texture->TextureResource != nullptr && !Texture->IsA<CTextureRenderTarget>() && !Texture->IsA<CTextureArray>())
            {
                const FTextureResource::FDescription& CookedDesc = Texture->TextureResource->ImageDescription;
                const FTextureGroupPolicy Policy = Texture->GetResolvedPolicy();

                const bool bMipsStale = Policy.bGenerateMips != (CookedDesc.NumMips > 1);
                const bool bSizeStale = Policy.MaxDimension > 0
                    && ImMax(CookedDesc.Extent.x, CookedDesc.Extent.y) > Policy.MaxDimension;

                if (bMipsStale || bSizeStale)
                {
                    ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.35f, 1.0f),
                        "Settings changed since the last cook. Recook to apply them.");
                    ImGui::Spacing();
                }

                if (ImGui::Button("Recook##Texture", ImVec2(-1, 0)))
                {
                    if (CTextureFactory::Recook(Texture))
                    {
                        ImGuiX::Notifications::NotifySuccess("Recooked '{0}'", *Texture->GetName());
                    }
                    else
                    {
                        ImGuiX::Notifications::NotifyError("Recook failed for '{0}' -- check log",
                            *Texture->GetName());
                    }
                }

                if (Texture->IsA<CTextureAtlas>())
                {
                    ImGuiX::TextTooltip("Packs the source textures again and cooks the sheet with the settings above.");
                }
                // A missing source is a quality note, since the cooked mips still decode back to an image.
                else if (Texture->SourcePath.IsEmpty())
                {
                    ImGuiX::TextTooltip("Re-encodes the pixels already in this asset with the settings above. "
                                        "It has no source file (mesh-embedded, or the file moved), so a "
                                        "block-compressed texture takes a second compression generation and "
                                        "tonal adjustments stack on the previous pass instead of replacing it.");
                }
                else
                {
                    ImGuiX::TextTooltip("Re-reads the source file and re-encodes it with the settings above: color space, "
                                        "compression quality, mip policy, size cap and every source adjustment. "
                                        "Source: %s", *Texture->SourcePath);
                }

                ImGui::Spacing();

                // The live split, not the setting, since bNeverStream only reaches it on the next save.
                ImGui::TextUnformatted("Streaming");
                ImGui::SameLine(150);
                if (Texture->IsStreamable())
                {
                    ImGui::TextColored(ImVec4(0.6f, 0.85f, 0.6f, 1.0f), "on (mips 0-%u stream)",
                        (uint32)CookedDesc.FirstInlineMip - 1u);
                }
                else
                {
                    ImGui::TextDisabled("off (whole chain resident)");
                }
                ImGuiX::TextTooltip("Never Stream, a group that disables it, or a single-mip texture all turn "
                                    "streaming off. The split is rebuilt when the package is saved.");

                ImGui::TextUnformatted("Sampler");
                ImGui::SameLine(150);
                ImGui::TextUnformatted(StockSamplerLabel(Texture->GetStockSampler()));
                ImGuiX::TextTooltip("What a material samples this texture through when its TextureSample node is "
                                    "left at FromTexture. Materials bake it at compile time, so they need "
                                    "recompiling after a change here.");
            }

            ImGui::Spacing();
            ImGui::Spacing();

            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Large);
            ImGui::SeparatorText("Actions");
            ImGuiX::Font::PopFont();

            ImGui::Spacing();
            if (ImGui::Button("Export to File...", ImVec2(-1, 0)))
            {
                FFixedString Directory;
                if (Platform::OpenFileDialogue(Directory, "Export To Folder", nullptr))
                {
                    FString Written;
                    FString Error;
                    if (AssetExport::Export(Texture, FStringView(*Directory, Directory.Len()), Written, Error))
                    {
                        ImGuiX::Notifications::NotifySuccess("Exported '{0}' to {1}", *Texture->GetName(), Written);
                    }
                    else
                    {
                        ImGuiX::Notifications::NotifyWarning("'{0}' {1}", *Texture->GetName(), Error);
                    }
                }
            }
            ImGuiX::TextTooltip("Write the image this texture was imported from to a folder on disk.");
        });
    }

    void FTextureEditorTool::OnDeinitialize(const FUpdateContext& UpdateContext)
    {
        // A tool can be torn down without another Update, and a pinned texture is exempt from eviction.
        bPreviewDrawnSinceUpdate = false;
        UpdateStreamingPin();
    }

    void FTextureEditorTool::Update(const FUpdateContext& UpdateContext)
    {
        FAssetEditorTool::Update(UpdateContext);

        UpdateStreamingPin();
    }

    void FTextureEditorTool::UpdateStreamingPin()
    {
        // Reconciled against LAST frame's draw flag, since EditorUI calls Update before drawing windows.
        const bool bWantPin = bPreviewDrawnSinceUpdate;
        bPreviewDrawnSinceUpdate = false;

        FTextureStreamingManager* Streaming = FTextureStreamingManager::TryGet();
        if (Streaming == nullptr)
        {
            // No streamer means no pin counts to balance, so forget ours rather than release against nothing.
            PinnedTexture.Reset();
            return;
        }

        CTexture* Desired = bWantPin ? Cast<CTexture>(Asset.Get()) : nullptr;
        CTexture* Current = PinnedTexture.Get();
        if (Current == Desired)
        {
            return;
        }

        // Unpin first, so a reimport that swapped the asset releases the OLD texture rather than leaking.
        if (Current != nullptr)
        {
            Streaming->Unpin(Current);
        }
        if (Desired != nullptr)
        {
            Streaming->Pin(Desired);
        }

        PinnedTexture = Desired;
    }

    void FTextureEditorTool::DrawToolMenu(const FUpdateContext& UpdateContext)
    {
        FAssetEditorTool::DrawToolMenu(UpdateContext);
    }

    void FTextureEditorTool::DrawHelpMenu()
    {
        DrawHelpTextRow("Pan / Zoom",
            "Middle-mouse drag pans, mouse wheel zooms. Hold Ctrl while scrolling to zoom finer. "
            "The status bar shows current zoom percentage.");
        DrawHelpTextRow("Mip Levels",
            "If the texture has mips, the Mip slider lets you preview each level. The on-disk pixel "
            "data is unchanged, this only changes which level is sampled for display.");
        DrawHelpTextRow("HDR / Exposure",
            "HDR textures (RGBA16F, RGB9E5, etc.) store linear radiance, so they are tone-mapped for "
            "display using the same transform the scene viewport applies. At 0 stops the preview shows "
            "the texture as the renderer sees it; the Exposure slider biases that to read into very "
            "bright or very dark regions.");
        DrawHelpTextRow("Channels",
            "Toggle R/G/B/A channels from the View menu to inspect them in isolation. "
            "Useful for verifying packed maps (e.g. ORM, normal maps with alpha height).");
        DrawHelpTextRow("Compression / Format",
            "Format and size are shown in the Details panel. Re-import via Content Browser to change "
            "compression settings (BC1/BC3/BC5/BC7).");
    }

    void FTextureEditorTool::InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const
    {
        SplitDockingLayoutLeftRight(InDockspaceID, TexturePreviewName, TexturePropertiesName, 0.3f);
    }
}
