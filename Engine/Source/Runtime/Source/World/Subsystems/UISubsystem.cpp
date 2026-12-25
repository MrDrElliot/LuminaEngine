#include "World/Subsystems/UISubsystem.h"
#include "UI/UIScript.h"

#include "Core/Delegates/ScriptDelegate.h"
#include "UI/RmlUiBridge.h"
#include "World/Subsystems/CameraSubsystem.h"
#include "World/World.h"

namespace Lumina
{
    using RmlUi::AsPtr;
    using RmlUi::FromPtr;

    FVector2 CUISubsystem::GetLayoutSize()
    {
        const FUIntVector2 Size = RmlUi::GetWorldLayoutSize(GetWorld());
        return FVector2((float)Size.x, (float)Size.y);
    }

    FVector2 CUISubsystem::ScreenToLayout(FVector2 ScreenPosition)
    {
        const FVector2 Viewport = GetWorld()->GetCamera()->GetViewportSize();
        const FVector2 Layout = GetLayoutSize();
        const bool bSized = Viewport.x > 0.0f && Viewport.y > 0.0f && Layout.x > 0.0f && Layout.y > 0.0f;
        return bSized ? ScreenPosition * Layout / Viewport : ScreenPosition;
    }

    SScreenProjection CUISubsystem::WorldToLayout(FVector3 WorldLocation)
    {
        SScreenProjection Projection = GetWorld()->GetCamera()->WorldToScreen(WorldLocation);
        Projection.Position = ScreenToLayout(Projection.Position);
        return Projection;
    }

    bool CUISubsystem::IsCursorOverUI()
    {
        return RmlUi::IsCursorOverWorldUI(GetWorld());
    }

    SUIDocument CUISubsystem::LoadDocument(const FString& Path)
    {
        return FromPtr<SUIDocument>(RmlUi::LoadScreenDocument(GetWorld(), Path));
    }

    SUIDocument CUISubsystem::LoadDocumentFromMemory(const FString& Rml, const FString& SourceUrl)
    {
        return FromPtr<SUIDocument>(RmlUi::LoadScreenDocumentFromMemory(GetWorld(), Rml, SourceUrl));
    }

    void CUISubsystem::UnloadDocument(SUIDocument Document)
    {
        RmlUi::UnloadScreenDocument(GetWorld(), AsPtr(Document));
    }

    SUIEventListener CUISubsystem::AddEventListener(SUIElement Element, const FString& EventType)
    {
        return FromPtr<SUIEventListener>(RmlUi::AddElementEventListener(GetWorld(), AsPtr(Element), EventType));
    }

    void CUISubsystem::RemoveEventListener(SUIEventListener Listener)
    {
        RmlUi::RemoveElementEventListener(GetWorld(), AsPtr(Listener));
    }

    SUIEventListener CUISubsystem::AddEventHandler(SUIElement Element, const FString& EventType, FUIEventHandler Handler)
    {
        void* Listener = Handler ? RmlUi::AddElementEventListener(GetWorld(), AsPtr(Element), EventType) : nullptr;
        if (Listener == nullptr)
        {
            return {};
        }

        auto* Event = static_cast<TScriptDelegate<RmlUi::FUIEventData>*>(static_cast<FScriptDelegateBase*>(RmlUi::GetElementEventListenerDelegate(Listener)));
        Event->AddLambda([Handler = Move(Handler)](const RmlUi::FUIEventData& Data)
        {
            FUIEvent Native;
            Native.Current       = FromPtr<SUIElement>(Data.CurrentElement);
            Native.Target        = FromPtr<SUIElement>(Data.TargetElement);
            Native.Mouse         = FVector2(Data.MouseX, Data.MouseY);
            Native.MouseButton   = Data.MouseButton;
            Native.KeyIdentifier = Data.KeyIdentifier;
            Native.bCtrl         = (Data.Modifiers & 0x1) != 0;
            Native.bShift        = (Data.Modifiers & 0x2) != 0;
            Native.bAlt          = (Data.Modifiers & 0x4) != 0;
            Native.bMeta         = (Data.Modifiers & 0x8) != 0;
            Handler(Native);
        });
        return FromPtr<SUIEventListener>(Listener);
    }

    SUIDataModel CUISubsystem::BindObject(CObject* Object, const FString& Name)
    {
        Rml::Context* Context = RmlUi::GetContextForWorld(GetWorld());
        if (Object == nullptr || Context == nullptr)
        {
            return {};
        }

        const FString ModelName = Name.IsEmpty() ? UIBinding::ModelName(Object->GetClass()) : Name;
        void* Model = RmlUi::CreateObjectModel(Context, FStringView(*ModelName, ModelName.Len()), Object, false);
        if (Model == nullptr)
        {
            return {};
        }
        BoundObjects.Add({ Model, TStrongObjectPtr<CObject>(Object) });
        return FromPtr<SUIDataModel>(Model);
    }

    void CUISubsystem::UnbindObject(SUIDataModel Model)
    {
        void* Ptr = AsPtr(Model);
        const int32 Index = BoundObjects.IndexOfByPredicate([Ptr](const FBoundObject& Bound) { return Bound.Model == Ptr; });
        if (Index == Constants::kIndexNone)
        {
            return;
        }
        RmlUi::DestroyObjectModel(Ptr);
        BoundObjects.RemoveAtSwap(Index);
    }

    void CUISubsystem::OnTeardown()
    {
        for (const FBoundObject& Bound : BoundObjects)
        {
            RmlUi::DestroyObjectModel(Bound.Model);
        }
        BoundObjects.Reset();
    }

    SUIDataModel CUISubsystem::CreateDataModel(const FString& Name, SScriptCallback OnSet, SScriptCallback OnEvent)
    {
        return FromPtr<SUIDataModel>(RmlUi::CreateDataModel(GetWorld(), Name, OnSet, OnEvent));
    }
}
