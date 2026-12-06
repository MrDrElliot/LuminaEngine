# $PLUGINNAME

$PLUGINDESCRIPTION

A Lumina plugin scaffolded from the editor. It ships two modules:

- **$RUNTIMEMODULE** (`Runtime`), gameplay code loaded in both the editor and
  packaged game. Add reflected components/systems, script bindings, etc. here.
- **$EDITORMODULE** (`Editor`), editor-only customizations, stripped from
  packaged builds. Register asset editor tools, property customizations, and
  menus here.

## Layout

```
$PLUGINNAME/
├── $PLUGINNAME.lplugin            Descriptor (modules, loading phases)
└── Source/
    ├── $RUNTIMEMODULE/            Sources plus $RUNTIMEMODULE.Build.cs
    └── $EDITORMODULE/             Sources plus $EDITORMODULE.Build.cs
```

Each module directory holds its own `.Build.cs` alongside its sources; that file
is the module's whole build configuration.

## Content, scripts and shaders

A plugin with a `Content/`, `Scripts/` or `Shaders/` folder beside its descriptor
is mounted at `/$PLUGINNAME`, laid out the way a project is under `/Game`:

- `/$PLUGINNAME/Content` holds assets. Set `"ContainsContent": true` in the
  descriptor, or the folder is ignored.
- `/$PLUGINNAME/Scripts` holds C# sources.
- `/$PLUGINNAME/Shaders` is on the shader include path.

The content browser and the code workspace list every plugin inside a `Plugins`
folder beside the project's own folders, and a package ships them. That folder
is only how the editor groups them, so paths stay `/$PLUGINNAME/...`. `Source/`, `Binaries/` and
`Intermediates/` are never browsed or packaged. A folder has to exist when the
project opens for the plugin to be mounted.

## C# scripts

A plugin carries scripts by having a `Scripts/` folder. The editor compiles it
into `$PLUGINNAME.dll`, which game scripts and dependent plugins can use.

`Scripts/Editor/` compiles into a second assembly, `$PLUGINNAME.Editor.dll`,
which only the editor loads and no package ships. It sees the plugin's runtime
scripts and may use Roslyn (`Microsoft.CodeAnalysis.CSharp`), the same copy the
engine compiles scripts with. `LuminaSharp.ScriptWorkspace` gives it the script
units, each unit's live `CSharpCompilation` including text not saved yet, a
`Reloaded` event, and `NotifySourceChanged` to reload after writing a generated
`.cs` file into a unit's `SourceDirectory`.

The editor module can put a view of its own beside a script in the code
workspace, with a Code, Split and view switch on the toolbar:

```cpp
#include "UI/Tools/EditorToolRegistry.h"

FEditorToolRegistry::Get().RegisterCodeDocumentView(".cs", [](FStringView VirtualPath) -> TUniquePtr<ICodeDocumentView>
{
    return IsMyGraphScript(VirtualPath) ? MakeUnique<FMyGraphView>(VirtualPath) : nullptr;
}, FName("$PLUGINNAME"));
```

Call `FEditorToolRegistry::Get().UnregisterAll(FName("$PLUGINNAME"))` in `ShutdownModule`.

C# bindings for the editor module's reflected types are generated into
`Scripts/Editor/Generated`, so they belong to the editor assembly too.

## Node graphs

An asset edited as a node graph needs a graph class, a node base, a schema naming its pin types, a
compiler, a factory and an editor tool. `Engine/Plugins/GraphExample` is all of that in about five
hundred lines, with a README that walks through each piece. Copy its two module folders here to
start from a working graph. The base classes do most of the work: nodes are found through
reflection, a node's pins are its members tagged `PROPERTY(Pin = Input)` or `PROPERTY(Pin = Output)`,
the base graph saves the wires, and `FNodeGraphAssetEditorTool` supplies the canvas, details panel,
undo and compile on change.

## Building

The plugin is discovered by the owning project when it generates its IDE files.
After creating it, run the project's `GenerateProject.bat` (or use the editor's
New Plugin flow, which does it for you), then rebuild. The new module DLLs load
on the next editor launch.

Export a type from a module with the module's `<MODULENAME>_API` macro, as the
generated module headers do. The build system defines it; there is no header to
edit and nothing to declare.

## Enabling / disabling

Toggle the plugin per-project in the editor's **Plugin Browser**, which writes
an entry into the project's `.lproject`.
