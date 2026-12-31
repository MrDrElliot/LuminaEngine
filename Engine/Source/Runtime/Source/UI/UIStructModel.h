#pragma once

#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Reflection/PropertySnapshot.h"
#include "Scripting/ManagedTypeRegistry.h"
#include "UI/Core/UIBindings.h"
#include "UI/UIDesignModel.h"
#include "World/ECS/SparseSet.h"

namespace Lumina
{
    class CStruct;
    class FFunction;
    class FProperty;

    namespace ECS
    {
        class FRegistry;
    }

    // What a struct exposes to a page through PROPERTY(Bind) and FUNCTION(Bind), shared by the game and the editor's preview.
    namespace UIBinding
    {
        struct FBoundValue
        {
            FString    Name;
            FProperty* Property = nullptr;
        };

        struct FBoundFunction
        {
            FString          Name;
            const FFunction* Function = nullptr;
            bool             bComputed = false;
        };

        RUNTIME_API void GetBoundValues(const CStruct& Type, TVector<FBoundValue>& Out);
        RUNTIME_API void GetBoundFunctions(const CStruct& Type, TVector<FBoundFunction>& Out);

        // The data-model name of a struct, REFLECT(DataModel = ...) or its own name without the S prefix.
        RUNTIME_API FString ModelName(const CStruct& Type);

        // The component registering as Name that binds anything, or null.
        RUNTIME_API CStruct* FindModelType(FStringView Name);

        // Every component that binds anything, by model name, for the editor's model list.
        RUNTIME_API void EnumerateModelTypes(TVector<FUIModelInfo>& Out);

        // Members, values and commands of the struct at Data as the editor preview shows them.
        RUNTIME_API void Describe(const CStruct& Type, const void* Data, FUIDesignModel& Out);

        // The property a bound path such as Player.Name reaches from Data, with OutContainer set to whatever holds it.
        RUNTIME_API const FProperty* ResolvePath(const CStruct& Type, void* Data, FStringView Path, void*& OutContainer);
    }

    // The component types pages can read, looked over again after a type was added or a script reload changed one.
    class FUIModelTypes final : public Scripting::IScriptReloadListener
    {
    public:

        struct FEntry
        {
            ECS::FComponentTypeID Id = ECS::InvalidComponentTypeID;
            const CStruct*        Type = nullptr;
            FName                 Name;
            // The page an entity with this component shows unless it names another.
            FString               Document;
            // The same as long as pages bound to the type can stay as they are, which a reload that only changed code leaves alone.
            uint64                Shape = 0;
        };

        void Refresh();
        NODISCARD TSpan<const FEntry> GetEntries() const { return Entries; }

        void OnScriptsReloaded(const Scripting::FScriptReload& Reload) override { bStale = true; }

    private:

        TVector<FEntry> Entries;
        int32           NumSeen = 0;
        bool            bStale = true;
    };

    // Shows a struct's bound values to pages and runs its bound functions as their commands.
    class RUNTIME_API FUIStructModel final : public FUIModel, public Scripting::IScriptReloadListener
    {
    public:

        // A component of an entity, looked up at every use since its pool moves and a reload can lay its type out again.
        FUIStructModel(const FUIModelTypes::FEntry& Type, ECS::FRegistry& InRegistry, ECS::FEntity InEntity);
        // A struct of the editor's own, whose code never runs.
        FUIStructModel(FName InName, CStruct& InType, void* InMemory);

        // Shows again whatever changed in the struct since the last call.
        void Poll();
        // Call before the struct goes away. The model stays usable and shows nothing.
        void Release();
        // Whether this still shows that type the way it is now.
        NODISCARD bool Shows(const FUIModelTypes::FEntry& Entry) const;
        // Points PROPERTY(Element) members at the elements of their id.
        void FindElements(const FUIDocument& Page);

        // These take a path such as Player.Name.
        NODISCARD FString GetText(FStringView Path) const;
        bool SetText(FStringView Path, FStringView Text);

        void Read(int32 Variable, TSpan<const FUIPathStep> Path, FUIData& Out) const override;
        NODISCARD int32 Num(int32 Variable, TSpan<const FUIPathStep> Path) const override;
        void ListMembers(int32 Variable, TSpan<const FUIPathStep> Path, TVector<FName>& Out) const override;
        bool Write(int32 Variable, TSpan<const FUIPathStep> Path, const FUIData& Value) override;
        void Run(int32 Command, TSpan<const FUIData> Arguments) override;
        // What the new code works out may differ although the data did not change.
        void OnScriptsReloaded(const Scripting::FScriptReload& Reload) override { LastSeen = {}; }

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

        void Bind();
        // Null once the component is gone, or is laid out in a way this model does not know.
        NODISCARD void* Find() const;
        // Tells everybody who watches the component for changes.
        void MarkWritten() const;
        // Follows the path as far as it goes and leaves what is still to be looked up in Path.
        const FProperty* Follow(const FEntry& Entry, TSpan<const FUIPathStep>& Path, void*& OutValue) const;
        NODISCARD FUIData Evaluate(const FFunction& Function, void* Data) const;
        void RunChangeHandler(int32 Variable, void* Data);
        NODISCARD bool ShouldWarn(FString Key);

        // Declared first so that the properties below outlive the values held of them.
        TStrongObjectPtr<CStruct> Type;
        uint64                    Shape = 0;
        ECS::FRegistry*           Registry = nullptr;
        ECS::FSparseSet*          Pool = nullptr;
        ECS::FComponentTypeID     TypeId = ECS::InvalidComponentTypeID;
        ECS::FEntity              Entity = ECS::NullEntity;
        // Only for a preview, which has no pool.
        void*                     Memory = nullptr;
        ECS::FChangeCursor        LastSeen;
        // Properties come first, in the order of the snapshot.
        TVector<FEntry>           Entries;
        TVector<const FFunction*> Functions;
        FPropertySnapshot         Snapshot;
        TVector<FString>          Warned;
    };
}
