#include "RuntimePCH.h"
#include "UISettings.h"

#include "UI/UIManager.h"

namespace Lumina
{
    namespace
    {
        void LoadFontsIntoUI()
        {
            if (FUIManager* Manager = FUIManager::TryGet())
            {
                Manager->LoadProjectFonts();
            }
        }
    }

    void CUISettings::PostInitSettings()
    {
        Super::PostInitSettings();
        LoadFontsIntoUI();
    }

    const SHardwareCursor* CUISettings::FindHardwareCursor(EMouseCursor Cursor) const
    {
        for (const SHardwareCursor& Entry : HardwareCursors)
        {
            if (Entry.Cursor == Cursor && !Entry.Image.IsEmpty())
            {
                return &Entry;
            }
        }
        return nullptr;
    }

    void CUISettings::PostPropertyChange(FProperty* ChangedProperty)
    {
        Super::PostPropertyChange(ChangedProperty);
        LoadFontsIntoUI();
    }
}
