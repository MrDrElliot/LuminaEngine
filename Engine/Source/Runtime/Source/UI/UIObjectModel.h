#pragma once

#include "Core/Reflection/PropertySnapshot.h"
#include "UI/Core/UIBindings.h"

namespace Lumina
{
    class CObject;
    class FFunction;
    class FProperty;

    // Shows an object's bound values to pages and runs its bound functions as their commands.
    class RUNTIME_API FUIObjectModel final : public FUIModel
    {
    public:

        // A preview shows the object without ever running its code.
        FUIObjectModel(FName InName, CObject& InObject, bool bInPreview);

        // Shows again whatever changed in the object since the last call.
        void Poll();
        // Call before the object goes away. The model stays usable and shows nothing.
        void Release() { Object = nullptr; }

        // These take a path such as Player.Name.
        NODISCARD FString GetText(FStringView Path) const;
        bool SetText(FStringView Path, FStringView Text);

        void Read(int32 Variable, TSpan<const FUIPathStep> Path, FUIData& Out) const override;
        NODISCARD int32 Num(int32 Variable, TSpan<const FUIPathStep> Path) const override;
        void ListMembers(int32 Variable, TSpan<const FUIPathStep> Path, TVector<FName>& Out) const override;
        bool Write(int32 Variable, TSpan<const FUIPathStep> Path, const FUIData& Value) override;
        void Run(int32 Command, TSpan<const FUIData> Arguments) override;

        // Commands a preview was asked to run, written the way the page calls them.
        TVector<FString> Fired;

    private:

        // Either a property or a function whose result is shown like one.
        struct FEntry
        {
            FProperty*       Property = nullptr;
            const FFunction* Function = nullptr;
            FUIData          Last;
        };

        // Follows the path as far as it goes and leaves what is still to be looked up in Path.
        const FProperty* Follow(const FEntry& Entry, TSpan<const FUIPathStep>& Path, void*& OutValue) const;
        NODISCARD FUIData Evaluate(int32 Variable) const;
        void RunChangeHandler(int32 Variable);
        NODISCARD bool ShouldWarn(FString Key);

        CObject*                  Object = nullptr;
        bool                      bPreview = false;
        // Properties come first, in the order of the snapshot.
        TVector<FEntry>           Entries;
        TVector<const FFunction*> Functions;
        FPropertySnapshot         Snapshot;
        TVector<FString>          Warned;
    };
}
