#pragma once

#include "Agent/AgentToolset.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "MCPToolTypes.h"

#include "MCPMaterialTools.generated.h"

namespace Lumina
{
    REFLECT()
    struct MCPEDITOR_API SMaterialNodeTypeInfo
    {
        GENERATED_BODY()

        // Pass this to material.node as NodeType.
        PROPERTY()
        FString Name;

        PROPERTY()
        FString DisplayName;

        PROPERTY()
        FString Category;

        PROPERTY()
        FString Description;

        // JSON Schema of the fields material.set_node_property can set.
        PROPERTY()
        FString ParameterSchema;
    };

    REFLECT()
    struct MCPEDITOR_API SListMaterialNodeTypesParams
    {
        GENERATED_BODY()

        // Substring of the type name or category. Empty lists every type.
        PROPERTY()
        FString Contains;

        // Include each type's ParameterSchema, which is large.
        PROPERTY()
        bool bIncludeSchema = false;
    };

    REFLECT()
    struct MCPEDITOR_API SListMaterialNodeTypesResult
    {
        GENERATED_BODY()

        PROPERTY()
        TVector<SMaterialNodeTypeInfo> Types;
    };

    REFLECT()
    struct MCPEDITOR_API SMaterialRefParams
    {
        GENERATED_BODY()

        // GUID or content path of the material or material function.
        PROPERTY()
        FString Material;
    };

    REFLECT()
    struct MCPEDITOR_API SDescribeMaterialResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString Name;

        PROPERTY()
        TVector<SGraphNodeInfo> Nodes;

        // False for a material function, or while shaders are compiling or after they failed.
        PROPERTY()
        bool bReadyForRender = false;
    };

    REFLECT()
    struct MCPEDITOR_API SCreateMaterialParams
    {
        GENERATED_BODY()

        // Folder to create it in, such as /Game/Content/Materials.
        PROPERTY()
        FString Folder;

        PROPERTY()
        FString Name;

        // Start a material that is already there over with an empty graph. It stays the same asset, so its instances and whatever uses it keep working, and settings made on it stay.
        PROPERTY()
        bool bReplaceExisting = false;
    };

    REFLECT()
    struct MCPEDITOR_API SCreateMaterialResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString Guid;

        PROPERTY()
        FString Path;

        // Id of the output node the graph is seeded with.
        PROPERTY()
        int64 OutputNode = 0;

        // Whether a material that was already there was emptied rather than a new one made.
        PROPERTY()
        bool bReplaced = false;
    };

    REFLECT()
    enum class EMaterialNodeAction : uint8
    {
        Add,
        Remove,
    };

    REFLECT()
    struct MCPEDITOR_API SMaterialNodeParams
    {
        GENERATED_BODY()

        PROPERTY()
        EMaterialNodeAction Action = EMaterialNodeAction::Add;

        PROPERTY()
        FString Material;

        // Add only. Node type name, from material.list_node_types.
        PROPERTY()
        FString NodeType;

        // Add only.
        PROPERTY()
        float X = 0.0f;

        // Add only.
        PROPERTY()
        float Y = 0.0f;

        // Remove only.
        PROPERTY()
        int64 Node = 0;
    };

    REFLECT()
    struct MCPEDITOR_API SMaterialNodeResult
    {
        GENERATED_BODY()

        // Add only. Id of the new node.
        PROPERTY()
        int64 Id = 0;

        PROPERTY()
        TVector<SGraphPinInfo> Pins;
    };

    REFLECT()
    enum class EMaterialLinkAction : uint8
    {
        Connect,
        Disconnect,
    };

    REFLECT()
    struct MCPEDITOR_API SMaterialLinkParams
    {
        GENERATED_BODY()

        PROPERTY()
        EMaterialLinkAction Action = EMaterialLinkAction::Connect;

        PROPERTY()
        FString Material;

        // Connect only. Node the value comes from.
        PROPERTY()
        int64 FromNode = 0;

        // Connect only. Output pin name on FromNode, as material.describe reports it.
        PROPERTY()
        FString FromPin;

        // Connect only.
        PROPERTY()
        int64 ToNode = 0;

        // Connect only. Input pin on ToNode; any existing link on it is replaced.
        PROPERTY()
        FString ToPin;

        // Disconnect only.
        PROPERTY()
        int64 Node = 0;

        // Disconnect only. Pin whose links are cleared, in either direction.
        PROPERTY()
        FString Pin;
    };

    REFLECT()
    struct MCPEDITOR_API SSetMaterialNodePropertyParams
    {
        GENERATED_BODY()

        PROPERTY()
        FString Material;

        PROPERTY()
        int64 Node = 0;

        // Field path on the node, such as Value, Value.X or ParameterName.
        PROPERTY()
        FString Path;

        // New value as JSON: a number, a quoted string or an object.
        PROPERTY(RawJson)
        FString Value;
    };

    REFLECT()
    struct MCPEDITOR_API SMaterialPropertyResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString Previous;

        PROPERTY()
        FString Current;
    };

    REFLECT()
    struct MCPEDITOR_API SCompileMaterialResult
    {
        GENERATED_BODY()

        PROPERTY()
        bool bSucceeded = false;

        PROPERTY()
        TVector<FString> Errors;

        PROPERTY()
        TVector<FString> Warnings;
    };

    REFLECT()
    struct MCPEDITOR_API SCreateMaterialInstanceParams
    {
        GENERATED_BODY()

        // Folder to create it in, such as /Game/Content/Materials.
        PROPERTY()
        FString Folder;

        PROPERTY()
        FString Name;

        // GUID or content path of the parent, a material or another instance.
        PROPERTY()
        FString Parent;
    };

    REFLECT()
    struct MCPEDITOR_API SMaterialInstanceResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString Guid;

        PROPERTY()
        FString Path;
    };

    REFLECT()
    struct MCPEDITOR_API SSetMaterialParameterParams
    {
        GENERATED_BODY()

        // GUID or content path of a material instance.
        PROPERTY()
        FString Instance;

        // Parameter name the root material declares.
        PROPERTY()
        FString Parameter;

        // A number for a scalar, [x,y,z,w] for a vector, or a quoted texture GUID or content path.
        PROPERTY(RawJson)
        FString Value;
    };

    // Material graphs, their nodes and links, and compiles.
    REFLECT(NoCSharp)
    class MCPEDITOR_API CMaterialToolset : public CAgentToolset
    {
        GENERATED_BODY()

    public:

        // List every node type that can be placed in a material graph.
        FUNCTION(ReadOnly)
        static FString ListNodeTypes(const SListMaterialNodeTypesParams& Params, SListMaterialNodeTypesResult& Result);

        // Report a material's graph, meaning every node, its pins and what they connect to.
        FUNCTION(ReadOnly)
        static FString Describe(const SMaterialRefParams& Params, SDescribeMaterialResult& Result);

        // Create a material asset with an empty graph, ready for nodes.
        FUNCTION()
        static FString Create(const SCreateMaterialParams& Params, SCreateMaterialResult& Result);

        // Add or remove a material graph node. Add returns the node's id and pins; X grows right and Y down, so place a node left of the node it feeds. Remove clears its links. Undoable while the graph is open.
        FUNCTION()
        static FString Node(const SMaterialNodeParams& Params, SMaterialNodeResult& Result);

        // Connect wires FromNode.FromPin (an output) into ToNode.ToPin (an input). Disconnect clears every link on Node.Pin.
        FUNCTION()
        static FString Link(const SMaterialLinkParams& Params);

        // Set one field on one node, such as a constant's value or a parameter name.
        FUNCTION()
        static FString SetNodeProperty(const SSetMaterialNodePropertyParams& Params, SMaterialPropertyResult& Result);

        // Compile a material's graph into its shaders and report what the graph got wrong.
        FUNCTION()
        static FString Compile(const SMaterialRefParams& Params, SCompileMaterialResult& Result);

        // Create a material instance of Parent and save it. Its values are the parent's until material.set_parameter overrides one.
        FUNCTION()
        static FString Instance(const SCreateMaterialInstanceParams& Params, SMaterialInstanceResult& Result);

        // Override one parameter on a material instance, as its editor does. The instance stays unsaved until assets.save.
        FUNCTION()
        static FString SetParameter(const SSetMaterialParameterParams& Params);
    };
}
