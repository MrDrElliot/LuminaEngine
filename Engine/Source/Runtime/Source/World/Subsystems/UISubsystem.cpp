#include "World/Subsystems/UISubsystem.h"

#include "Containers/Algorithm.h"
#include "UI/UIObjectModel.h"
#include "UI/UIScreen.h"
#include "UI/UIScript.h"
#include "World/Entity/Components/WidgetComponent.h"
#include "World/Subsystems/CameraSubsystem.h"
#include "World/World.h"

namespace Lumina
{
    namespace
    {
        void PassWritten(FScriptCallbackOwner& Callback, const FUIValueModel& Model, int32 Value, const FUIData& Written)
        {
            const EUIVarType Type = Model.GetType(Value);
            const FString Text = Type == EUIVarType::String ? Written.AsText() : FString();
            FUIDataSet Set;
            Set.Field = Value;
            Set.Type = int32(Type);
            Set.Number = Type == EUIVarType::String ? 0.0 : Written.AsNumber();
            Set.Str = *Text;
            Set.StrLen = Text.Len();
            Callback.Invoke(reinterpret_cast<uint64>(&Set));
        }

        // Hands values to a script as text.
        struct FTextArguments
        {
            explicit FTextArguments(TSpan<const FUIData> Arguments)
            {
                for (const FUIData& Argument : Arguments)
                {
                    Texts.Add(Argument.AsText());
                }
                for (const FString& Text : Texts)
                {
                    Args.Add({ *Text, Text.Len() });
                }
            }

            TVector<FString, 8> Texts;
            TVector<FUIArg, 8>  Args;
        };

        void PassCommand(FScriptCallbackOwner& Callback, int32 Command, TSpan<const FUIData> Arguments)
        {
            const FTextArguments Passed(Arguments);
            const FUIDataEvent Event{ Command, Passed.Args.Num(), Passed.Args.GetData() };
            Callback.Invoke(reinterpret_cast<uint64>(&Event));
        }

        FUIData PassFunction(FScriptCallbackOwner& Callback, TSpan<const FUIData> Arguments)
        {
            const FTextArguments Passed(Arguments);
            FString Answer;
            const FUIFunctionCall Call{ reinterpret_cast<uint64>(&Answer), Passed.Args.GetData(), Passed.Args.Num() };
            Callback.Invoke(reinterpret_cast<uint64>(&Call));
            return FUIData(Move(Answer));
        }
    }

    FVector2 CUISubsystem::GetLayoutSize()
    {
        FUIManager* Manager = FUIManager::TryGet();
        const FUIntVector2 Size = Manager ? Manager->GetLayoutSize(*GetWorld()) : FUIntVector2(0, 0);
        return FVector2(float(Size.x), float(Size.y));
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

    void CUISubsystem::OpenKeyboard()
    {
        if (FWorldUI* UI = GetWorld()->GetUIState())
        {
            UI->Keyboard.Open(*GetWorld());
        }
    }

    void CUISubsystem::CloseKeyboard()
    {
        if (FWorldUI* UI = GetWorld()->GetUIState())
        {
            UI->Keyboard.Close(*GetWorld());
        }
    }

    bool CUISubsystem::IsKeyboardOpen()
    {
        const FWorldUI* UI = GetWorld()->GetUIState();
        return UI && UI->Keyboard.IsOpen();
    }

    bool CUISubsystem::IsCursorOverUI()
    {
        const FUIPageLock Pages;
        const FUIScreen* Screen = Pages.FindScreen(GetWorld());
        const FUIElement* Hovered = Screen ? Screen->Context.GetHovered() : nullptr;
        // The page itself covers the whole screen.
        return (Hovered && Hovered != Hovered->Document->Root) || GetPointedWidget() != ECS::NullEntity;
    }

    SUIDocument CUISubsystem::GetWidgetDocument(ECS::FEntity Entity)
    {
        FUIManager* Manager = FUIManager::TryGet();
        SWidgetComponent* Widget = Manager ? GetWorld()->TryGetComponent<SWidgetComponent>(Entity) : nullptr;
        const FUIDocument* Page = Widget ? Manager->OpenWidgetPage(*Widget) : nullptr;
        return { Page ? Page->Root->Handle : 0 };
    }

    ECS::FEntity CUISubsystem::GetPointedWidget()
    {
        const FWorldUI* UI = GetWorld()->GetUIState();
        return UI ? UI->WidgetPointer.GetWidget() : ECS::FEntity(ECS::NullEntity);
    }

    bool CUISubsystem::PressWidget(bool bDown)
    {
        FWorldUI* UI = GetWorld()->GetUIState();
        if (UI && bDown)
        {
            UI->Keyboard.FieldPressed();
        }
        return UI && UI->WidgetPointer.Button(0, bDown, 0);
    }

    bool CUISubsystem::ScrollWidget(float Lines)
    {
        FWorldUI* UI = GetWorld()->GetUIState();
        return UI && UI->WidgetPointer.Wheel(FVector2(0.0f, Lines), 0);
    }

    void CUISubsystem::PointWithRay(FVector3 Origin, FVector3 Direction)
    {
        if (FWorldUI* UI = GetWorld()->GetUIState())
        {
            UI->WidgetPointer.SetRay(FWidgetRay{ Origin, Math::Normalize(Direction) });
        }
    }

    void CUISubsystem::PointWithMouse()
    {
        if (FWorldUI* UI = GetWorld()->GetUIState())
        {
            UI->WidgetPointer.SetRay({});
        }
    }

    void CUISubsystem::SetTheme(const FString& Name, bool bActive)
    {
        const FUIPageLock Pages;
        if (FUIScreen* Screen = Pages.OpenScreen(GetWorld()))
        {
            Screen->Context.SetTheme(FName(Name), bActive);
        }
    }

    bool CUISubsystem::IsThemeActive(const FString& Name)
    {
        const FUIPageLock Pages;
        const FUIScreen* Screen = Pages.FindScreen(GetWorld());
        return Screen && Algo::Contains(Screen->Context.GetThemes(), FName(Name));
    }

    void CUISubsystem::AddFunction(const FString& Name, FUIFunction Function)
    {
        const FUIPageLock Pages;
        if (FUIScreen* Screen = Pages.OpenScreen(GetWorld()))
        {
            Screen->Context.Models->AddFunction(FName(Name), Move(Function));
        }
    }

    void CUISubsystem::AddScriptFunction(const FString& Name, SScriptCallback Function)
    {
        const auto Callback = MakeShared<FScriptCallbackOwner>(Function);
        AddFunction(Name, [Callback](TSpan<const FUIData> Arguments) { return PassFunction(*Callback, Arguments); });
    }

    void CUISubsystem::RemoveFunction(const FString& Name)
    {
        AddFunction(Name, FUIFunction());
    }

    SUIDocument CUISubsystem::LoadDocument(const FString& Path)
    {
        const FUIPageLock Pages;
        FUIScreen* Screen = Pages.OpenScreen(GetWorld());
        const FUIDocument* Page = Screen ? Screen->Load(FName(Path)) : nullptr;
        return { Page ? Page->Root->Handle : 0 };
    }

    SUIDocument CUISubsystem::LoadDocumentFromMemory(const FString& Rml, const FString& SourceUrl)
    {
        const FUIPageLock Pages;
        FUIScreen* Screen = Pages.OpenScreen(GetWorld());
        const FUIDocument* Page = Screen ? Screen->LoadMarkup(Rml, FName(SourceUrl)) : nullptr;
        return { Page ? Page->Root->Handle : 0 };
    }

    void CUISubsystem::UnloadDocument(SUIDocument Document)
    {
        const FUIPageLock Pages;
        if (FUIDocument* Page = Pages.Find(Document))
        {
            Page->Context.Unload(*Page);
        }
    }

    SUIEventListener CUISubsystem::AddEventListener(SUIElement Element, const FString& EventType)
    {
        const FUIPageLock Pages;
        FUIElement* Target = Pages.Find(Element);
        return Target ? Pages.ScreenOf(Element.Handle)->Listen(*Target, EventType) : SUIEventListener();
    }

    void CUISubsystem::RemoveEventListener(SUIEventListener Listener)
    {
        const FUIPageLock Pages;
        if (FUIScreen* Screen = Pages.ScreenOf(Listener.Handle))
        {
            Screen->Unlisten(Listener);
        }
    }

    SUIEventListener CUISubsystem::AddEventHandler(SUIElement Element, const FString& EventType, FUIEventHandler Handler)
    {
        const FUIPageLock Pages;
        const SUIEventListener Listener = Handler ? AddEventListener(Element, EventType) : SUIEventListener();
        if (Listener.Handle == 0)
        {
            return {};
        }
        Pages.ScreenOf(Listener.Handle)->Listeners.Find(Listener.Handle)->Get()->AddLambda([Handler = Move(Handler)](const FUIEventData& Data)
        {
            const auto Holds = [&Data](EUIModifier Modifier) { return (Data.Modifiers & Modifier) != 0; };
            FUIEvent Native;
            Native.Current       = Data.CurrentElement;
            Native.Target        = Data.TargetElement;
            Native.Mouse         = FVector2(Data.MouseX, Data.MouseY);
            Native.MouseButton   = Data.MouseButton;
            Native.KeyIdentifier = Data.KeyIdentifier;
            Native.bCtrl         = Holds(UIControlKey);
            Native.bShift        = Holds(UIShiftKey);
            Native.bAlt          = Holds(UIAltKey);
            Native.bMeta         = Holds(UIMetaKey);
            Native.Text          = FString(FStringView(Data.Text, Data.TextLen));
            Native.Wheel         = FVector2(Data.WheelX, Data.WheelY);
            Native.Dragged       = Data.DraggedElement;
            Handler(Native);
        });
        return Listener;
    }

    SUIDataModel CUISubsystem::BindObject(CObject* Object, const FString& Name)
    {
        const FUIPageLock Pages;
        FUIScreen* Screen = Object ? Pages.OpenScreen(GetWorld()) : nullptr;
        if (!Screen)
        {
            return {};
        }
        const FString ModelName = Name.IsEmpty() ? UIBinding::ModelName(Object->GetClass()) : Name;
        const auto Model = MakeShared<FUIObjectModel>(FName(ModelName), *Object, false);
        if (!Screen->AddObject(Model))
        {
            return {};
        }
        const uint64 Handle = NextBoundObject++;
        BoundObjects.Add({ Handle, Model, TStrongObjectPtr<CObject>(Object) });
        return { Handle };
    }

    void CUISubsystem::Release(FBoundObject& Bound)
    {
        const FUIPageLock Pages;
        Bound.Model->Release();
        if (FUIScreen* Screen = Pages.FindScreen(GetWorld()))
        {
            Screen->RemoveObject(*Bound.Model);
        }
    }

    void CUISubsystem::UnbindObject(SUIDataModel Model)
    {
        const int32 Index = BoundObjects.IndexOfByPredicate([&](const FBoundObject& Bound) { return Bound.Handle == Model.Handle; });
        if (Index != Constants::kIndexNone)
        {
            Release(BoundObjects[Index]);
            BoundObjects.RemoveAtSwap(Index);
        }
    }

    void CUISubsystem::OnTeardown()
    {
        for (FBoundObject& Bound : BoundObjects)
        {
            Release(Bound);
        }
        BoundObjects.Reset();
    }

    SUIDataModel CUISubsystem::CreateDataModel(const FString& Name, SScriptCallback OnSet, SScriptCallback OnEvent)
    {
        // These let go of the script's side whether or not a model comes of it.
        const auto Set = MakeShared<FScriptCallbackOwner>(OnSet);
        const auto Event = MakeShared<FScriptCallbackOwner>(OnEvent);
        const FUIPageLock Pages;
        FUIScreen* Screen = Pages.OpenScreen(GetWorld());
        if (!Screen)
        {
            return {};
        }
        const auto Model = MakeShared<FUIValueModel>(FName(Name));
        Model->OnWritten = [Set, &Values = *Model](int32 Value, const FUIData& Written) { PassWritten(*Set, Values, Value, Written); };
        Model->OnCommand = [Event](int32 Command, TSpan<const FUIData> Arguments) { PassCommand(*Event, Command, Arguments); };
        return Screen->AddModel(Model);
    }
}
