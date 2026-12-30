#pragma once

#include <clang-c/Index.h>
#include <cstdint>
#include <string_view>
#include <vector>
#include "Reflector/Public/PropertyFlags.h"
#include "Reflector/Public/SpecifierRegistry.h"
#include "Reflector/Utils/MetadataUtils.h"

namespace Lumina::Reflection
{
    // Rows are Name, Form, Consumer, Doc; the built-in generators claim them, and one nobody claims fails with LRT1009 at its call site.

#define LUMINA_REFLECT_SPECIFIERS(X) \
    X(ReflectedName,        Value,  Reflector, "Registers the type under this name instead of its C++ spelling. Required on a REFLECT'd alias or template instantiation.") \
    X(MinimalAPI,           Flag,   Reflector, "Exports only StaticStruct()/StaticClass() across the module boundary instead of force-exporting every member.") \
    X(Component,            Flag,   Runtime,   "Marks the struct as an ECS component. Registers component meta.") \
    X(System,               Flag,   Reflector,   "Marks the struct as an ECS system and registers it with the system registry.") \
    X(Event,                Flag,   Reflector,   "Documents the struct as an ECS event. The dispatcher is type-driven, so this emits no registration.") \
    X(BitMask,              Flag,   Runtime,   "Marks an enum as a set of bit flags. CEnum::IsBitmaskEnum() reports it and the editor draws checkboxes.") \
    X(Abstract,             Flag,   Runtime,   "A base other classes derive from. It is never instantiated, created as a system or subsystem, or listed in a class picker; its subclasses are unaffected. C# spells it with the abstract keyword. A C++ class that leaves a pure virtual unimplemented must carry it, or the build stops.") \
    X(ParallelUpdate,       Flag,   Runtime,   "An entity script's promise that its OnUpdate and OnFixedUpdate read and write only its own entity, so the driver runs it in parallel with other such scripts. Inherited by subclasses.") \
    X(UpdateWhilePaused,    Flag,   Runtime,   "An entity script whose OnUpdate keeps running while its world is paused, with unscaled time, as a pause menu needs. Inherited, and spelled [Reflect(UpdateWhilePaused = true)] in C#.") \
    X(HostOnly,             Flag,   Runtime,   "A script, system or world subsystem that runs only on the host, a dedicated server or a standalone game. Inherited, and spelled [Reflect(HostOnly = true)] in C#.") \
    X(ClientOnly,           Flag,   Runtime,   "A script, system or world subsystem that runs only on a client joined to a host. Inherited, and spelled [Reflect(ClientOnly = true)] in C#.") \
    X(Networked,            Flag,   Runtime,   "A script, system or world subsystem that runs only in a networked session, host or client, never in a standalone game. With HostOnly it runs only on a listen or dedicated server. Inherited, and spelled [Reflect(Networked = true)] in C#.") \
    X(Cosmetic,             Flag,   Runtime,   "A script, system or world subsystem that runs only where something is drawn or played, never on a dedicated server, a bot or a headless process. Inherited, and spelled [Reflect(Cosmetic = true)] in C#.") \
    X(Replicated,           Either, Runtime,   "Sends the component to every client with its entity, then every change the host makes to it, and takes it away when the entity loses it. Sync fields, where it has any, narrow the changes to those, and Replicated = Once sends none. A component with a Sync field needs no mark, and any other stays on the peer that added it. Spelled [Reflect(Replicated = true)] or [Reflect(ReplicatedOnce = true)] in C#.") \
    X(Rollback,             Flag,   Runtime,   "Marks a component as deterministic simulation state, saved every tick and restored when a late input rewinds the simulation. Spelled [Reflect(Rollback = true)] in C#.") \
    X(ConfigFile,           Value,  Runtime,   "Backs the class with the named config file. The config system loads and saves its properties there.") \
    X(DataModel,            Value,  Runtime,   "The name a UI document's data-model attribute uses for this class. The class name without its C prefix when absent.") \
    X(UIDocument,           Value,  Runtime,   "The .rml a UI script shows when its Document property is empty.")     X(Group,                Value,  Runtime,   "Puts every asset of the class and its subclasses in the named asset group, found and loaded by name through FAssetManager.") \
    X(Category,             Value,  Editor,    "Groups the type under a named heading in the component picker and the settings list.") \
    X(DisplayName,          Value,  Editor,    "Overrides the label shown for the type in editor UI.") \
    X(ToolTip,              Value,  Editor,    "Hover text for the type. Filled from the declaration's doc comment when not written by hand.") \
    X(HideInComponentList,  Flag,   Editor,    "Hides the component from the scene editor's add-component list.") \
    X(HideInDetails,        Flag,   Editor,    "Hides the type from the details panel.") \
    X(NotPlaceable,         Flag,   Editor,    "Excludes the class from the node graph's placeable node registry.") \
    X(Scriptable,           Flag,   Script,    "Every reflected virtual on the class becomes overridable from a C# subclass. Any reflected class can be subclassed in C# without it.") \
    X(ScriptFastCalls,      Flag,   Script,    "Applies SuppressGCTransition to every binding on the type. FUNCTION(NoSuppressGCTransition) opts one back out.") \
    X(CSharpValueMirror,    Flag,   Script,    "The type has a hand-written blittable C# value struct. The emitter marshals it by value and generates no wrapper.") \
    X(NoCSharp,             Flag,   Script,    "Suppresses C# binding generation for the type.") \
    X(TopLevel,             Flag,   Editor,    "A CAgentToolset whose tools are named without the toolset prefix, as an MCP server's own discovery tools are.") \
    X(OnScriptWrite,        Value,  Script,    "After C# writes any property of the type or a type derived from it, the generated setter calls this reflected function, the way an editor edit calls PostEditChange.")

#define LUMINA_PROPERTY_SPECIFIERS(X) \
    X(Getter,               Either, Reflector, "Routes reads through the named accessor. Defaults to Get<PropertyName> when no value is given.") \
    X(Setter,               Either, Reflector, "Routes writes through the named accessor. Defaults to Set<PropertyName> when no value is given.") \
    X(ReflectAs,            Value,  Reflector, "Reflects the field as the named type instead of its declared type.") \
    X(NoSerialize,          Flag,   Runtime,   "Excludes the property from serialization.") \
    X(Aliases,              Value,  Runtime,   "Former names of a renamed property, joined with ';', so saves and stored property paths written under them still resolve.") \
    X(EditorOnly,           Flag,   Runtime,   "The property exists for editor tooling only and is stripped from cooked packages.") \
    X(Sync,                 Either, Runtime,   "Replicates the field from the host, the C++ spelling of C# [Property(Sync)]. Sync = FromOwner lets the owning client write it too, Sync = OwnerOnly sends it to no other client, Sync = SkipOwner to every client but that one, and Sync = Once only with its component. On a Replicated component a field marked Sync alone makes the unmarked ones arrive once.") \
    X(Change,               Value,  Runtime,   "A FUNCTION() run whenever the Sync field changes, or a Bind field is changed by its UI, taking nothing or (Old, New).") \
    X(Bind,                 Either, Runtime,   "Exposes the value to a UI document as {{ Name }} and the data-* views, under this name or its own. A struct binds its members and a TVector binds for data-for.") \
    X(Element,              Either, Runtime,   "Fills an SUIElement with the element of this id, or of the property's name, each time the script's UI document loads.")     X(Component,            Either, Runtime,   "Binds a TComponentRef to the owner entity's component before OnAttach, adding it first. Component = Get only finds it, leaving the reference unbound when the entity has none.") \
    X(Rate,                 Number,  Runtime,   "The most times a second the host sends the Sync field. A change sooner than that waits for the next slot.") \
    X(Quantize,             Number,  Runtime,   "Snaps a numeric Sync field to multiples of this step, so a smaller wobble never reaches the wire.") \
    X(Validate,             Value,  Runtime,   "For a Sync = FromOwner field, a FUNCTION() taking the proposed value and returning whether the host accepts it.") \
    X(DuplicateTransient,   Flag,   Runtime,   "Resets the property to its default when the owning object is duplicated.") \
    X(SaveGame,             Flag,   Runtime,   "Writes the property into save games, its whole value included. A SaveGame field marked NoSerialize is saved in games but kept out of levels and assets.") \
    X(StructBase,           Value,  Runtime,   "Constrains a bare FInstancedStruct to structs deriving from the named base.")     X(Bundle,               Value,  Runtime,   "Soft references inside the property load with their owner when this bundle is asked for. Several bundles separate with a comma.") \
    X(Editable,             Flag,   Editor,    "Shows the property in the details panel and allows editing, which every property does unless it is ReadOnly or Hidden.") \
    X(ReadOnly,             Flag,   Editor,    "Shows the property in the details panel with editing disabled. Do not combine with Editable.") \
    X(Hidden,               Flag,   Reflector, "Keeps the property out of the details panel while it is still serialized. Do not combine with Editable or ReadOnly.") \
    X(Category,             Value,  Editor,    "Groups the property under a named heading. Nested headings separate with a pipe.") \
    X(DisplayName,          Value,  Editor,    "Overrides the label shown for the property.") \
    X(TitleProperty,        Value,  Editor,    "Uses a struct member as the label for elements of an array property.") \
    X(ToolTip,              Value,  Editor,    "Hover text for the property. Filled from the declaration's doc comment when not written by hand.") \
    X(ClampMin,             Number,  Editor,    "Lower bound applied to a numeric property by the editor widget.") \
    X(ClampMax,             Number,  Editor,    "Upper bound applied to a numeric property by the editor widget.") \
    X(Delta,                Number,  Editor,    "Per-pixel drag step for a numeric property.") \
    X(Units,                Value,  Editor,    "Unit suffix appended to a numeric property's displayed value.") \
    X(Color,                Flag,   Editor,    "Draws the numeric vector as a color swatch and picker.") \
    X(NoDrag,               Flag,   Editor,    "Disables click-drag editing on a numeric property.") \
    X(Segmented,            Flag,   Editor,    "Draws an enum property as a segmented control, one segment per value, instead of a dropdown. Enums of more than six values and bitmask enums keep the dropdown.") \
    X(Multiline,            Flag,   Editor,    "Draws a string property as a multi-line text box.") \
    X(FilePath,             Flag,   Editor,    "Draws a string property with a file browse button.") \
    X(RawJson,              Flag,   Editor,    "Marks a string property in an agent tool's parameters as carrying any JSON value, which the tool server encodes as text before the struct is read.") \
    X(Picker,               Value,  Editor,    "Draws a name or string property as the named picker, resolved from the editor picker registry. Built in kinds are Bone, Socket, Curve, Parameter, ObjectParameter and InputAction.") \
    X(Customization,        Value,  Editor,    "Names the CPropertyCustomization class, C++ or C#, that draws the property in the details panel. Its Value property must have the property's type.") \
    X(AssetType,            Value,  Editor,    "Restricts an asset reference picker to the named asset class.") \
    X(RowType,              Value,  Editor,    "Restricts a data table row handle picker to the named row struct.")     X(Group,                Value,  Editor,    "Restricts an SAssetId picker to the named asset group.") \
    X(NoReorder,            Flag,   Editor,    "Removes the drag handles from an array property.") \
    X(NoResize,             Flag,   Editor,    "Removes the add and remove buttons from an array property.") \
    X(DefaultCollapsed,     Flag,   Editor,    "Draws a struct or instanced struct property collapsed on first open.") \
    X(EditCondition,        Value,  Editor,    "Disables the property while the expression is false. Terms are Prop or Prop compared with ==, !=, <, <=, > or >= to a value, combined with !, &&, || and parentheses.") \
    X(EditConditionHides,   Flag,   Editor,    "Hides the property instead of disabling it while its EditCondition is false.") \
    X(EditConditionReason,  Value,  Editor,    "Tooltip shown on the property while its EditCondition disables it, saying how to enable it.") \
    X(Required,             Flag,   Editor,    "Warns in the editor while the property is empty, such as an asset slot holding nothing.") \
    X(EditValidate,         Value,  Editor,    "Names a FUNCTION on the owning type that takes one value of the property's type and returns why it is not allowed, or an empty FString when it is.") \
    X(RequiresRecook,       Flag,   Editor,    "Editing the property triggers a recook of the owning asset.") \
    X(Pin,                  Value,  Editor,    "Makes the member a pin on its node graph node, Pin = Input or Pin = Output, typed from the member's type by the graph's schema.") \
    X(ScriptReadOnly,       Flag,   Script,    "The generated C# wrapper emits a getter only, whatever the editor flags say.") \
    X(ScriptWritable,       Flag,   Script,    "The generated C# wrapper emits a setter, whatever the editor flags say.") \
    X(ScriptHidden,         Flag,   Script,    "Emits no C# wrapper member and no native accessor for the property.") \
    X(NotScriptable,        Flag,   Script,    "Alias of ScriptHidden.") \
    X(SkipHotReload,        Flag,   Script,    "Excludes the property from script hot-reload state migration.")

#define LUMINA_FUNCTION_SPECIFIERS(X) \
    X(ToolTip,                  Value, Editor, "Hover text for the function. Filled from the declaration's doc comment when not written by hand.") \
    X(Button,                   Either, Editor, "Draws a parameterless function as a button in the object's inspector, labeled with the value when one is given.") \
    X(ReadOnly,                 Flag,  Editor, "An agent tool on a CAgentToolset that changes nothing, so an MCP client may run it alongside others and retry it.") \
    X(AnyThread,                Flag,  Editor, "An agent tool on a CAgentToolset that reaches nothing the game thread owns, or waits on frames itself, so it runs where the request arrived.") \
    X(Rpc,                      Value, Reflector, "Broadcast, Host or Owner, the C++ spelling of C# [Rpc.*]. The function must be virtual, and calling it routes the call.") \
    X(NetFlags,                 Value, Reflector, "Unreliable and AnyCaller, joined with |, the C++ spelling of C# NetFlags.") \
    X(Bind,                     Flag,  Reflector, "A command a UI document runs from data-event-*, or a computed {{ value }} when it takes nothing and returns one.") \
    X(SuppressGCTransition,     Flag,  Script, "Skips the GC transition on the generated C# call. Only valid on a short leaf function that never calls back into managed code.") \
    X(NoSuppressGCTransition,   Flag,  Script, "Opts one function back out of a type-wide REFLECT(ScriptFastCalls).") \
    X(ScriptHidden,             Flag,  Script, "Emits no C# method for the function, the way PROPERTY(ScriptHidden) leaves a property out.") \
    X(ScriptInternal,           Flag,  Script, "Binds the generated C# method as internal, for plumbing only a typed C# helper calls.") \
    X(ScriptProperty,          Either, Script, "Binds a getter that takes nothing as a C# read-only property, named by the value or by the function name without Get, and keeps the method internal.") \
    X(NotNull,                  Flag,  Script, "The function never returns null, so C# types its object return without ?.") \
    X(Awaitable,                Flag,  Script, "Its one SScriptCallback fires exactly once, so C# also gets a version without it that returns a Task to await.") \
    X(CallbackArg,              Value, Script, "What the C# delegate overload of an SScriptCallback parameter receives, such as float, int, FEntity or FVector3. Without it the delegate takes nothing.")

    // Injected by the scripting layer at runtime, never authored in a macro, so validation skips them.
#define LUMINA_RUNTIME_INJECTED_METADATA(X) \
    X(Aliases,            Value, Runtime, "Prior C# type names for a script type, written by the host so renamed scripts still resolve.") \
    X(ScriptTypeName,     Value, Runtime, "The C# type name behind a script struct, which it keeps when a reshape renames it aside.") \
    X(UpdatePhase,        Value, Runtime, "PrePhysics or PostPhysics, from a C# [Reflect(UpdatePhase)], the side of the physics step a minted script class ticks on.")

    const char* SpecifierTargetToString(ESpecifierTarget Target);

    // Claims every built-in row read by Consumer, for each macro.
    void ClaimBuiltinSpecifiers(FSpecifierRegistry& Registry, ESpecifierConsumer Consumer);

    // Errors LRT1009 for each specifier no generator claimed, naming the nearest claimed one, and LRT1011 for one written in the wrong form.
    void ValidateSpecifiers(const FSpecifierRegistry& Registry, const CXCursor& Cursor, ESpecifierTarget Target, const std::vector<FMetadataPair>& Metadata);

    // The EPropertyFlags bit a PROPERTY specifier sets, None for one that sets nothing.
    EPropertyFlags PropertyFlagForSpecifier(std::string_view Key);

    // Accepts what an author writes for a number in C++, so a trailing f is allowed.
    bool ParseSpecifierNumber(std::string_view Text, double& OutValue);
}
