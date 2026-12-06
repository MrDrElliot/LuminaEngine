#pragma once

#include "Audio/AudioTypes.h"
#include "Audio/Graph/AudioGraphTypes.h"
#include "Containers/Name.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Memory/SmartPtr.h"
#include "UI/Tools/AssetEditors/NodeGraphAssetEditorTool.h"

namespace Lumina
{
    class FAudioGraphInstance;

    /** Editor for CAudioGraph, offering the node canvas, a properties panel and an audition transport. */
    class FAudioGraphEditorTool : public FNodeGraphAssetEditorTool
    {
    public:

        LUMINA_EDITOR_TOOL(FAudioGraphEditorTool)

        FAudioGraphEditorTool(IEditorToolContext* Context, CObject* InAsset);

        bool ShouldGenerateThumbnailOnSave() const override { return false; }
        const char* GetTitlebarIcon() const override { return LE_ICON_WAVEFORM; }

        void OnInitialize() override;
        void OnDeinitialize(const FUpdateContext& UpdateContext) override;
        void Update(const FUpdateContext& UpdateContext) override;
        void InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const override;

    protected:

        const char* GetGraphWindowName() const override { return "Audio Graph"; }
        const char* GetDetailsWindowName() const override { return "Properties"; }
        void OnGraphCreated(CEdNodeGraph* Graph) override;
        bool CompileGraph(CEdNodeGraph* Graph, FString& OutLog) override;
        void OnGraphCompiled(bool bSucceeded) override;
        void DrawDetails() override;

    private:

        void DrawTransportWindow();
        void DrawLevelMeters();

        void StartPreview();
        void StopPreview();

        /** Live value behind each transport slider, since the instance owns no readable copy. */
        struct FPreviewParameter
        {
            FName           Name;
            EAudioGraphType Type = EAudioGraphType::Float;
            float           FloatValue = 0.0f;
            int32           IntValue = 0;
            bool            BoolValue = false;
        };

        TSharedPtr<FAudioGraphInstance> PreviewInstance;
        SAudioHandle                    PreviewHandle;
        TVector<FPreviewParameter>      PreviewParameters;
        float                           MeterLevels[2] = {};
    };
}
