#include "EditorPCH.h"
#include "Tools/Import/MeshImporter.h"

#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Containers/StringFormat.h"
#include "Log/Log.h"
#include "Renderer/MeshData.h"
#include "Renderer/RendererUtils.h"
#include "Renderer/SkeletonResource.h"
#include "TaskSystem/TaskSystem.h"
#include "Tools/Import/TextureImport.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina
{
    using namespace Import::Mesh;

    void CMeshImporter::PrepareSettingsPreview()
    {
        if (SourceData.Images.IsEmpty())
        {
            return;
        }

        Jobs::ParallelFor((uint32)SourceData.Images.Num(), [this](uint32 Index)
        {
            FSourceImage& Image = SourceData.Images[Index];
            if (Image.Thumbnail.IsValid())
            {
                return;
            }
            if (Image.IsEmbedded())
            {
                Image.Thumbnail = RenderUtils::CreateImageFromPixels(Image.Bytes, true, FUIntVector2(128, 128), "MeshImport.EmbeddedThumbnail");
            }
            else if (!Image.ResolvedPath.IsEmpty())
            {
                Image.Thumbnail = Import::Textures::CreateTextureFromImport(Image.ResolvedPath, true, FUIntVector2(128, 128));
            }
        });
    }

    void CMeshImporter::DrawSourcePreview()
    {
        // The skeleton and every mesh's bone indices come out of the parse, so these flags cannot apply later.
        if (bImportUnskinnedBones != bParsedWithUnskinnedBones || bImportBlendShapes != bParsedWithBlendShapes)
        {
            FString Error;
            if (!ParseSource(ParsedRequest, Error, nullptr))
            {
                LOG_ERROR("[Import] Re-parse of '{}' failed, nothing will be imported: {}",
                          *ParsedRequest.SourcePath, *Error);
            }
            PrepareSettingsPreview();
        }

        auto Section = [](auto&& Draw)
        {
            Draw();
            ImGui::Spacing();
            ImGui::Spacing();
        };

        Section([&]
        {
            if (SourceData.Resources.IsEmpty())
            {
                return;
            }

            const FFixedString Header = FormatAs<FFixedString>("Meshes ({})###MeshStats", SourceData.Resources.Num());
            if (!ImGui::CollapsingHeader(*Header, ImGuiTreeNodeFlags_DefaultOpen))
            {
                return;
            }

            if (SourceData.SourceNodeCount > static_cast<uint32>(SourceData.Resources.Num()))
            {
                ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
                ImGui::Text("%u source nodes collapsed to %d unique meshes",
                            SourceData.SourceNodeCount, SourceData.Resources.Num());
                ImGui::PopStyleColor();
            }

            constexpr ImGuiTableFlags Flags =
                ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInner |
                ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY;

            const float Height = Math::Min<float>(180.0f, (SourceData.Resources.Num() + 1) * ImGui::GetTextLineHeightWithSpacing() + 8.0f);
            if (ImGui::BeginTable("MeshStatsTable", 4, Flags, ImVec2(0, Height)))
            {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("Name",     ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Verts",    ImGuiTableColumnFlags_WidthFixed, 80);
                ImGui::TableSetupColumn("Indices",  ImGuiTableColumnFlags_WidthFixed, 80);
                ImGui::TableSetupColumn("Surfaces", ImGuiTableColumnFlags_WidthFixed, 80);
                ImGui::TableHeadersRow();

                ImGuiListClipper Clipper;
                Clipper.Begin(SourceData.Resources.Num());
                while (Clipper.Step())
                {
                    for (int i = Clipper.DisplayStart; i < Clipper.DisplayEnd; ++i)
                    {
                        const FMeshResource& Resource = *SourceData.Resources[i];
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn(); ImGui::TextUnformatted(*Resource.Name);
                        ImGui::TableNextColumn(); ImGuiX::Text("{0}", Resource.GetNumVertices());
                        ImGui::TableNextColumn(); ImGuiX::Text("{0}", Resource.Indices.Num());
                        ImGui::TableNextColumn(); ImGuiX::Text("{0}", Resource.GeometrySurfaces.Num());
                    }
                }
                ImGui::EndTable();
            }
        });

        Section([&]
        {
            if (SourceData.SceneNodes.IsEmpty())
            {
                return;
            }

            uint32 Points = 0, Spots = 0, Directionals = 0, Cameras = 0;
            for (const FSourceSceneNode& Node : SourceData.SceneNodes)
            {
                Points       += (Node.Kind == ESourceNodeKind::PointLight);
                Spots        += (Node.Kind == ESourceNodeKind::SpotLight);
                Directionals += (Node.Kind == ESourceNodeKind::DirectionalLight);
                Cameras      += (Node.Kind == ESourceNodeKind::Camera);
            }

            const uint32 Lights = Points + Spots + Directionals;
            const FFixedString Header = FormatAs<FFixedString>("Scene ({} nodes, {} lights)###SceneGraph",
                                                               SourceData.SceneNodes.Num(), Lights);
            if (!ImGui::CollapsingHeader(*Header, ImGuiTreeNodeFlags_DefaultOpen))
            {
                return;
            }

            if (!bImportAsPrefab)
            {
                ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.45f, 1.0f),
                    LE_ICON_ALERT_CIRCLE_OUTLINE " Import As Prefab is off, so no entities, lights or cameras are created.");
            }
            else if (bMergeMeshes)
            {
                ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.45f, 1.0f),
                    LE_ICON_ALERT_CIRCLE_OUTLINE " Merge Meshes flattens the scene, which skips the prefab entirely.");
            }
            else if (Lights == 0)
            {
                ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.45f, 1.0f),
                    LE_ICON_ALERT_CIRCLE_OUTLINE " This source exports no lights, so the prefab relies on the world it is placed in.");
            }

            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
            ImGui::Text("Point %u   Spot %u   Directional %u   Cameras %u", Points, Spots, Directionals, Cameras);
            ImGui::PopStyleColor();
        });

        Section([&]
        {
            if (SourceData.Images.IsEmpty())
            {
                return;
            }

            const FFixedString Header = FormatAs<FFixedString>("Textures ({})###Textures", SourceData.Images.Num());
            if (!ImGui::CollapsingHeader(*Header))
            {
                return;
            }

            constexpr float ThumbSize = 64.0f;
            constexpr ImGuiTableFlags Flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInner;
            if (ImGui::BeginTable("TextureTable", 2, Flags))
            {
                ImGui::TableSetupColumn("##thumb", ImGuiTableColumnFlags_WidthFixed, ThumbSize + 8);
                ImGui::TableSetupColumn("Source",  ImGuiTableColumnFlags_WidthStretch);

                ImGuiListClipper Clipper;
                Clipper.Begin(SourceData.Images.Num(), ThumbSize + 8);
                while (Clipper.Step())
                {
                    for (int i = Clipper.DisplayStart; i < Clipper.DisplayEnd; ++i)
                    {
                        const FSourceImage& Image = SourceData.Images[i];
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        if (Image.Thumbnail.IsValid())
                        {
                            ImGui::Image(ImGuiX::ToImTextureRef(Image.Thumbnail), ImVec2(ThumbSize, ThumbSize));
                        }
                        ImGui::TableNextColumn();
                        ImGui::AlignTextToFramePadding();
                        ImGuiX::TextWrapped("{0}", Image.Key);
                    }
                }
                ImGui::EndTable();
            }
        });

        Section([&]
        {
            if (SourceData.Skeletons.IsEmpty())
            {
                return;
            }

            const FFixedString Header = FormatAs<FFixedString>("Skeletons ({})###Skeletons", SourceData.Skeletons.Num());
            if (!ImGui::CollapsingHeader(*Header))
            {
                return;
            }

            const FSkeletonResource* MeshTarget = TargetSkeleton != nullptr ? TargetSkeleton->GetSkeletonResource() : nullptr;
            if (MeshTarget != nullptr && !SourceData.Skeletons.IsEmpty() && SourceData.Skeletons[0])
            {
                const FSkeletonResource& FileSkeleton = *SourceData.Skeletons[0];

                int32 Matched = 0;
                for (const FSkeletonResource::FBoneInfo& Bone : FileSkeleton.Bones)
                {
                    Matched += MeshTarget->FindBoneIndex(Bone.Name) >= 0 ? 1 : 0;
                }

                ImGui::TextDisabled("Skinned meshes bind to %s; no skeleton is created from this file.",
                                    *TargetSkeleton->GetName());

                if (Matched == FileSkeleton.Bones.Num())
                {
                    ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.5f, 1.0f),
                        LE_ICON_CHECK_CIRCLE_OUTLINE " Every bone matches by name.");
                }
                else if (Matched > 0)
                {
                    ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.45f, 1.0f),
                        LE_ICON_ALERT_CIRCLE_OUTLINE " %d of %d bones match; unmatched influences are dropped.",
                        Matched, FileSkeleton.Bones.Num());
                }
                else
                {
                    ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f),
                        LE_ICON_ALERT_CIRCLE_OUTLINE " No bone matches; this file's own skeleton is used instead.");
                }
            }

            for (TUniquePtr<FSkeletonResource>& Skeleton : SourceData.Skeletons)
            {
                ImGui::PushID(Skeleton.get());

                bool bImport = Skeleton->bShouldImport;
                if (ImGui::Checkbox("##import", &bImport))
                {
                    Skeleton->bShouldImport = bImport;
                }
                ImGui::SameLine();
                if (ImGui::TreeNodeEx(*Skeleton->Name, ImGuiTreeNodeFlags_SpanAvailWidth))
                {
                    auto DrawBone = [&](int32 BoneIdx, auto& Self) -> void
                    {
                        const FSkeletonResource::FBoneInfo& Bone = Skeleton->Bones[BoneIdx];
                        TVector<int32> Children = Skeleton->GetChildBones(BoneIdx);
                        const ImGuiTreeNodeFlags Flags = Children.IsEmpty()
                            ? ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen
                            : ImGuiTreeNodeFlags_None;
                        if (ImGui::TreeNodeEx(*Bone.Name, Flags))
                        {
                            for (int32 ChildIdx : Children)
                            {
                                Self(ChildIdx, Self);
                            }
                            if (!Children.IsEmpty())
                            {
                                ImGui::TreePop();
                            }
                        }
                    };
                    for (int32 RootIdx : Skeleton->GetRootBones())
                    {
                        DrawBone(RootIdx, DrawBone);
                    }
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
        });

        Section([&]
        {
            if (SourceData.Animations.IsEmpty())
            {
                return;
            }

            const FFixedString Header = FormatAs<FFixedString>("Animations ({})###Animations", SourceData.Animations.Num());
            if (!ImGui::CollapsingHeader(*Header))
            {
                return;
            }

            const FSkeletonResource* Target = TargetSkeleton != nullptr ? TargetSkeleton->GetSkeletonResource() : nullptr;
            if (TargetSkeleton != nullptr)
            {
                ImGui::TextDisabled("Binding to %s", *TargetSkeleton->GetName());
            }

            for (int32 i = 0; i < SourceData.Animations.Num(); ++i)
            {
                const FAnimationResource& Anim = *SourceData.Animations[i];
                ImGui::PushID((int)i);
                if (ImGui::TreeNodeEx(*Anim.Name, ImGuiTreeNodeFlags_SpanAvailWidth))
                {
                    ImGui::TextDisabled("Duration: %.2fs   Channels: %d", Anim.Duration, Anim.Channels.Num());

                    // An unmatched channel silently freezes its bone at bind pose, so surface it here.
                    if (Target != nullptr)
                    {
                        int32 Unmatched = 0;
                        for (const FAnimationChannel& Channel : Anim.Channels)
                        {
                            Unmatched += Target->FindBoneIndex(Channel.TargetBone) < 0 ? 1 : 0;
                        }

                        if (Unmatched == 0)
                        {
                            ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.5f, 1.0f),
                                LE_ICON_CHECK_CIRCLE_OUTLINE " Every channel matches a bone.");
                        }
                        else
                        {
                            ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.45f, 1.0f),
                                LE_ICON_ALERT_CIRCLE_OUTLINE " %d of %d channels have no bone of that name.",
                                Unmatched, Anim.Channels.Num());
                        }
                    }

                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
        });
    }
}
