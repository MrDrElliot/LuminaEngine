#include "RuntimePCH.h"
#include "EngineSettings.h"

#include "Renderer/RenderManager.h"
#include "Renderer/RHI.h"
#include "Renderer/RHISwapchain.h"
#include "Platform/CrashReporter.h"

namespace Lumina
{
    void CEditorSettings::PostInitSettings()
    {
        Super::PostInitSettings();

        // Applied the moment the setting is read, so a crash during startup still carries it.
        if (!CrashReportContactEmail.IsEmpty())
        {
            CrashReporting::SetUser("", CrashReportContactEmail);
        }
    }

    void CRendererSettings::PostInitSettings()
    {
        Super::PostInitSettings();
        ApplyPresentMode();
    }

    void CRendererSettings::ApplyPresentMode() const
    {
        if (RHI::GetPresentMode() == PresentMode)
        {
            return;
        }

        RHI::SetPresentMode(PresentMode);

        if (FRenderManager* Manager = TryRender())
        {
            Manager->RecreatePrimarySwapchain();
        }
    }
}
