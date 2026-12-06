# GraphExample

A whole node graph added to the editor by a plugin, small enough to read in one sitting. A `Formula`
asset is edited as a graph of number nodes and compiled into a short stack program that the runtime
module evaluates, so a packaged game carries the result and none of the graph.

Copy the two module folders into a plugin made from `Templates/Plugin` to start a graph of your own.

## The pieces

| Piece | File | What it does |
| --- | --- | --- |
| Asset | `GraphExampleRuntime/Formula.h` | `CFormula` holds the compiled steps and `Evaluate()` runs them. |
| Graph | `GraphExampleEditor/FormulaGraph.h` | `CFormulaGraph` owns the schema, seeds the Result node and compiles. |
| Schema | `FormulaGraph.cpp`, the constructor | Declares the pin types, which type converts to which, and which member type becomes which pin. |
| Nodes | `GraphExampleEditor/FormulaNodes.h` | `CFormulaNode` is the base and each subclass is one node, with its pins declared as members. |
| Compiler | `FFormulaEmitter` and `CFormulaGraph::Compile` | Walks back from Result and writes the steps. |
| Factory | `GraphExampleEditor/FormulaFactory.h` | Puts Formula in the New Asset menu. |
| Editor tool | `GraphExampleEditor/FormulaEditorTool.h` | Opens a Formula as a graph. |
| Registration | `GraphExampleEditorModule.cpp` | One call that maps the asset to its tool. |

## What the engine does for you

- **Nodes are found, not registered.** A node answers `GetSupportedGraphClass()` with its graph
  class, once, on the family base. Every reflected subclass then shows up in that graph's menu.
  `REFLECT(NotPlaceable)` keeps a base class or a node the graph makes itself out of the menu.
- **A node's pins are its members.** Tag a member `PROPERTY(Pin = Input)` or
  `PROPERTY(Pin = Output)` and the node gets a pin with the member's display name, the comment
  above it as its tooltip, and the pin type the schema maps the member's C++ type to with
  `MapValueType`. An unwired input shows an editor for a float, int, bool or enum member, and the
  compiler reads what was typed with `ReadFloatDefault` and its siblings. A node made only of
  tagged members has no `BuildNode` at all. The tag is editor metadata, and node classes live in
  an editor module, so none of it reaches a packaged game.
- **A wildcard pin follows its wires.** A member of type `SGraphWildcard` is a pin with no type of
  its own. It and the node's other wildcard pins take the type of whatever is wired to any of
  them, which is how the Select node here picks between numbers or between flags.
- **A node sizes itself.** The header is as tall as its title, plus the line `GetNodeSubtitle`
  returns when a node has one, and as tall as anything a `DrawNodeTitleBar` override lays out. Pin
  rows and inline editors follow the font, so a node never states a size of its own.
- **Pins can change.** A node whose pins depend on a property overrides `BuildNode`, calling
  `BuildMemberPins` and `CreateTypedPin` as it needs, and calls `RebuildPins` when the property
  changes. Wires stay on every pin that kept its name.
- **Pin types live in the schema.** `AddPinType` gives a type its name, color and shape, and
  `CreateTypedPin` makes a pin of it by hand. Two pins connect when their types match or the schema lists a
  conversion with `AddConversion`. Anything else is refused, and the reason shows beside the cursor
  while dragging and in the error a scripted connect returns. A pin made without a type connects
  to anything. Override `CanCreateConnection` only for a rule types cannot express.
- **Links are saved by the base graph.** A graph class that adds nothing still keeps its wires.
- **The editor tool is a base class.** `FNodeGraphAssetEditorTool` supplies the canvas, a details
  panel that follows the selected node, undo, save and a compile after every change. The tool here
  only says how to compile.
- **Problems sit on nodes.** `AddError` and `AddWarning` take any number of lines per node. Errors
  show above the node, and warnings join them while the node is hovered or selected.
- **Agents can drive it.** The MCP `graph` toolset works on any graph an open tab shows, this one
  included, with no code in the plugin.

## Renaming a pin later

A saved link names its pins by a hash of the node's display name and the pin's name, so renaming
either in code would drop the link. List the old name and the link survives the next load:

```cpp
void GetPinRenames(TVector<FGraphPinRename>& OutRenames) const override
{
    OutRenames.Add({ "Amount", "Value" });
}

void GetFormerDisplayNames(TVector<FStringView>& OutNames) const override
{
    OutNames.Add("Constant");
}
```

A link whose pin is gone for good is dropped with a warning in the log that names the graph and
what the link was wired to.

## Drawing inside a node

A node that overrides `DrawNodeBody` draws with ImGui from this DLL. ImGui is a static library, so
put `LUMINA_MODULE_IMGUI();` after `IMPLEMENT_MODULE` in the editor module, as
`NetworkingEditorModule.cpp` does, or the DLL draws into a context of its own and faults.

## Enabling

The plugin is off by default, so no shipped target carries it. Its own test suite enables it. Turn
it on for a build with `-EnablePlugin=GraphExample`, or in a project's `.lproject`.
