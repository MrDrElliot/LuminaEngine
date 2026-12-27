#include "MCPMaterialTools.h"

#include "Agent/AgentObjectEdit.h"
#include "Agent/AgentToolMarshal.h"
#include "Agent/AgentToolRegistry.h"
#include "Agent/AgentToolSchema.h"
#include "MCPGraphTools.h"
#include "MCPServer.h"
#include "MCPTextMatch.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/Material/MaterialInstance.h"
#include "Assets/AssetTypes/Textures/Texture.h"
#include "Assets/AssetTypes/MaterialFunction/MaterialFunction.h"
#include "Assets/Factories/Factory.h"
#include "Core/Object/Cast.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "Material/MaterialOps.h"
#include "UI/Tools/NodeGraph/NodeGraphOps.h"
#include "UI/Tools/NodeGraph/EdNodeGraphPin.h"
#include "UI/Tools/NodeGraph/Material/MaterialFunctionGraph.h"
#include "UI/Tools/NodeGraph/Material/MaterialGraphCompile.h"
#include "UI/Tools/NodeGraph/Material/MaterialNodeGraph.h"

namespace Lumina::MCP
{
    namespace MCPMaterialToolsInternal
    {
        struct FMaterialTarget
        {
            CObject*            Asset    = nullptr;
            CMaterial*          Material = nullptr;
            CMaterialNodeGraph* Graph    = nullptr;
        };

        bool ResolveMaterial(const FString& Guid, FMaterialTarget& Out, FString& OutError)
        {
            if (!ResolveEditableAsset(FStringView(Guid), Out.Asset, OutError))
            {
                return false;
            }

            Out.Material = Cast<CMaterial>(Out.Asset);
            CMaterialFunction* Function = Cast<CMaterialFunction>(Out.Asset);
            if (Out.Material == nullptr && Function == nullptr)
            {
                OutError = Lumina::Format("'{}' is a {}, not a material or material function.", Guid, Out.Asset->GetClass()->GetName());
                return false;
            }

            Out.Graph = Out.Material != nullptr
                ? MaterialOps::FindOrCreateGraph(Out.Material)
                : MaterialOps::FindOrCreateFunctionGraph(Function);
            if (Out.Graph == nullptr)
            {
                OutError = "That material has no graph and one could not be created.";
                return false;
            }

            return true;
        }

        FString AddMaterialNode(const SMaterialNodeParams& In, const FMaterialTarget& Target, SMaterialNodeResult& Out)
        {
            CClass* NodeClass = MaterialOps::ResolveNodeType(FStringView(In.NodeType));
            if (NodeClass == nullptr)
            {
                return Lumina::Format(
                    "No material node type is named '{}'. Use material.list_node_types.", In.NodeType);
            }

            CEdGraphNode* Node = NodeGraphOps::AddNode(Target.Graph, NodeClass, In.X, In.Y);
            if (Node == nullptr)
            {
                return "The graph refused to create that node.";
            }

            Out.Id = Node->GetNodeID();
            CollectPins(Node, Out.Pins);

            MarkAssetDirty(Target.Asset);

            return {};
        }

        // Empties the graph down to its output node, in place, so everything that refers to the material still does.
        FString StartOver(const FMaterialTarget& Target, SCreateMaterialResult& Out)
        {
            TVector<CEdGraphNode*> Doomed;
            for (const TStrongObjectPtr<CEdGraphNode>& Node : Target.Graph->Nodes)
            {
                if (Node.IsValid() && Node->IsDeletable())
                {
                    Doomed.Add(Node.Get());
                }
            }

            FString Error;
            if (!Doomed.IsEmpty() && !Target.Graph->RemoveNodes(Doomed, &Error))
            {
                return Error;
            }
            MarkAssetDirty(Target.Asset);

            Out.Path      = FString(*Target.Asset->GetPackage()->GetPackagePath());
            Out.Guid      = FString(*Target.Asset->GetGUID().ToString());
            Out.bReplaced = true;
            if (CEdGraphNode* Output = MaterialOps::FindOutputNode(Target.Graph))
            {
                Out.OutputNode = Output->GetNodeID();
            }
            return {};
        }
    }
}

namespace Lumina
{
    FString CMaterialToolset::ListNodeTypes(const SListMaterialNodeTypesParams& In, SListMaterialNodeTypesResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPMaterialToolsInternal;
        for (CClass* Class : MaterialOps::GetPlaceableNodeTypes())
        {
            CEdGraphNode* CDO = Class->GetDefaultObject<CEdGraphNode>();
            if (CDO == nullptr)
            {
                continue;
            }

            SMaterialNodeTypeInfo Info;
            Info.Name        = FString(*Class->GetName().ToString());
            Info.DisplayName = FString(CDO->GetNodeDisplayName());
            Info.Category    = FString(*CDO->GetNodeCategory());
            Info.Description = FString(CDO->GetNodeTooltip());

            if (!ContainsText(FStringView(Info.Name), In.Contains)
                && !ContainsText(FStringView(Info.Category), In.Contains))
            {
                continue;
            }

            if (In.bIncludeSchema)
            {
                const Agent::FSchemaResult Schema = Agent::GenerateSchema(Class);
                if (Schema.IsValid())
                {
                    Info.ParameterSchema = Schema.Schema.ToString();
                }
            }

            Out.Types.Add(Move(Info));
        }

        return {};
    }

    FString CMaterialToolset::Describe(const SMaterialRefParams& In, SDescribeMaterialResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPMaterialToolsInternal;
        FMaterialTarget Target;
        FString Error;
        if (!ResolveMaterial(In.Material, Target, Error))
        {
            return Error;
        }

        Out.Name = FString(*Target.Asset->GetName().ToString());
        Out.bReadyForRender = Target.Material != nullptr && Target.Material->IsReadyForRender();

        for (const TStrongObjectPtr<CEdGraphNode>& Node : Target.Graph->Nodes)
        {
            if (!Node.IsValid())
            {
                continue;
            }

            DescribeNode(Node.Get(), Out.Nodes.EmplaceGetRef());
        }

        return {};
    }

    FString CMaterialToolset::Create(const SCreateMaterialParams& In, SCreateMaterialResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPMaterialToolsInternal;
        FFixedString Path;
        FString Error;
        if (In.bReplaceExisting)
        {
            FMaterialTarget Existing;
            if (ResolveMaterial(Lumina::Format("{}/{}", In.Folder, In.Name), Existing, Error) && Existing.Material != nullptr)
            {
                return StartOver(Existing, Out);
            }
        }
        if (!MakeNewAssetPath(In.Folder, In.Name, Path, Error))
        {
            return Error;
        }

        const TStrongObjectPtr<CMaterial> Material(CFactory::CreateNewOf<CMaterial>(FStringView(*Path, Path.Len())));
        if (!Material)
        {
            return Lumina::Format("Could not create a material at {}.", Path);
        }

        CMaterialNodeGraph* Graph = MaterialOps::FindOrCreateGraph(Material.Get());
        if (Graph == nullptr)
        {
            CFactory::DiscardNew(Material.Get());
            return "The material was created without a graph.";
        }

        if (!CPackage::SavePackage(Material->GetPackage(), Path))
        {
            CFactory::DiscardNew(Material.Get());
            return Lumina::Format("Could not save {}.", Path);
        }

        FAssetRegistry::Get().AssetCreated(Material.Get());

        Out.Path = FString(*Path);
        Out.Guid = FString(*Material->GetGUID().ToString());

        if (CEdGraphNode* Output = MaterialOps::FindOutputNode(Graph))
        {
            Out.OutputNode = Output->GetNodeID();
        }

        return {};
    }

    FString CMaterialToolset::Node(const SMaterialNodeParams& In, SMaterialNodeResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPMaterialToolsInternal;
        FMaterialTarget Target;
        FString Error;
        if (!ResolveMaterial(In.Material, Target, Error))
        {
            return Error;
        }

        if (In.Action == EMaterialNodeAction::Add)
        {
            return AddMaterialNode(In, Target, Out);
        }

        if (!RemoveGraphNode(Target.Graph, In.Node, Error))
        {
            return Error;
        }

        MarkAssetDirty(Target.Asset);

        return {};
    }

    FString CMaterialToolset::Link(const SMaterialLinkParams& In)
    {
        using namespace MCP;
        using namespace MCP::MCPMaterialToolsInternal;
        FMaterialTarget Target;
        FString Error;
        if (!ResolveMaterial(In.Material, Target, Error))
        {
            return Error;
        }

        if (In.Action == EMaterialLinkAction::Connect)
        {
            if (!ConnectGraphPins(Target.Graph, In.FromNode, In.FromPin, In.ToNode, In.ToPin, Error))
            {
                return Error;
            }

            MarkAssetDirty(Target.Asset);

            return {};
        }

        if (!DisconnectGraphPin(Target.Graph, In.Node, In.Pin, Error))
        {
            return Error;
        }

        MarkAssetDirty(Target.Asset);

        return {};
    }

    FString CMaterialToolset::SetNodeProperty(const SSetMaterialNodePropertyParams& In, SMaterialPropertyResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPMaterialToolsInternal;
        FMaterialTarget Target;
        FString Error;
        if (!ResolveMaterial(In.Material, Target, Error))
        {
            return Error;
        }

        CEdGraphNode* Node = NodeGraphOps::FindNode(Target.Graph, In.Node);
        if (Node == nullptr)
        {
            return Lumina::Format("No node {} is in this graph.", In.Node);
        }

        FJsonValue Value;
        if (!FJsonValue::Parse(In.Value, Value))
        {
            return "Value is not JSON. Strings need quotes, so a quoted name rather than a bare word.";
        }

        const Agent::FObjectEditResult Edit = Agent::SetObjectProperty(
            Node->GetClass(), Node, Node, FStringView(In.Path), Value, "Set Material Node Property (agent)");
        if (!Edit.IsValid())
        {
            return Edit.Error;
        }

        NodeGraphOps::NotifyNodeValuesChanged(Target.Graph);
        Out.Previous = Edit.Previous;
        Out.Current  = Edit.Current;

        MarkAssetDirty(Target.Asset);

        return {};
    }

    FString CMaterialToolset::Instance(const SCreateMaterialInstanceParams& In, SMaterialInstanceResult& Out)
    {
        using namespace MCP;
        FFixedString Path;
        FString Error;
        if (!MakeNewAssetPath(In.Folder, In.Name, Path, Error))
        {
            return Error;
        }

        CMaterialInterface* Parent = nullptr;
        if (!ResolveEditableAsset(FStringView(In.Parent), Parent, Error))
        {
            return Error;
        }

        const TStrongObjectPtr<CMaterialInstance> Instance(CFactory::CreateNewOf<CMaterialInstance>(FStringView(*Path, Path.Len())));
        if (!Instance)
        {
            return Lumina::Format("Could not create a material instance at {}.", Path);
        }

        if (!Instance->SetParentMaterial(Parent))
        {
            CFactory::DiscardNew(Instance.Get());
            return Lumina::Format("'{}' cannot be the parent of a new instance.", In.Parent);
        }

        // A new instance never loaded, so this is what fills its parameters as a reload would.
        Instance->PostLoad();

        if (!CPackage::SavePackage(Instance->GetPackage(), Path))
        {
            CFactory::DiscardNew(Instance.Get());
            return Lumina::Format("Could not save {}.", Path);
        }

        FAssetRegistry::Get().AssetCreated(Instance.Get());

        Out.Path = FString(*Path);
        Out.Guid = FString(*Instance->GetGUID().ToString());
        return {};
    }

    FString CMaterialToolset::SetParameter(const SSetMaterialParameterParams& In)
    {
        using namespace MCP;
        CMaterialInstance* Instance = nullptr;
        FString Error;
        if (!ResolveEditableAsset(FStringView(In.Instance), Instance, Error))
        {
            return Error;
        }

        FJsonValue Value;
        if (!FJsonValue::Parse(In.Value, Value))
        {
            return "Value is not JSON. A texture path needs quotes.";
        }

        const FName Name(In.Parameter);
        bool bSet = false;
        if (Value.IsNumber())
        {
            bSet = Instance->SetScalarValue(Name, Value.AsFloat());
        }
        else if (Value.IsArray())
        {
            FVector4 Vector(0.0f, 0.0f, 0.0f, 1.0f);
            const int32 Count = Math::Min(Value.Num(), 4);
            for (int32 i = 0; i < Count; ++i)
            {
                Vector[i] = Value[i].AsFloat();
            }
            bSet = Instance->SetVectorValue(Name, Vector);
        }
        else if (Value.IsString())
        {
            CTexture* Texture = nullptr;
            if (!ResolveEditableAsset(Value.AsString(), Texture, Error))
            {
                return Error;
            }
            bSet = Instance->SetTextureValue(Name, Texture);
        }
        else
        {
            return "Value has to be a number, an array of up to four numbers, or a quoted texture reference.";
        }

        if (!bSet)
        {
            return Lumina::Format("'{}' declares no parameter named '{}' of that kind.", In.Instance, In.Parameter);
        }

        MarkAssetDirty(Instance);
        return {};
    }

    FString CMaterialToolset::Compile(const SMaterialRefParams& In, SCompileMaterialResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPMaterialToolsInternal;
        FMaterialTarget Target;
        FString Error;
        if (!ResolveMaterial(In.Material, Target, Error))
        {
            return Error;
        }

        if (Target.Material == nullptr)
        {
            return "A material function compiles inline; compile a material that calls it.";
        }

        const FMaterialGraphCompileResult Result =
            CompileMaterialGraph(Target.Material, Target.Graph);

        Out.bSucceeded = Result.bSuccess;

        for (const EdNodeGraph::FError& Item : Result.Errors)
        {
            Out.Errors.Add(Lumina::Format("{} {}", Item.Name, Item.Description));
        }

        for (const EdNodeGraph::FError& Item : Result.Warnings)
        {
            Out.Warnings.Add(Lumina::Format("{} {}", Item.Name, Item.Description));
        }

        MarkAssetDirty(Target.Asset);

        if (!Result.bSuccess)
        {
            // A failed call carries no structured result, so every error has to ride in the text.
            FString Listed;
            for (const FString& Line : Out.Errors)
            {
                Listed += "\n- " + Line;
            }
            return Lumina::Format("Compile failed with {} error(s).{}",
                Out.Errors.Num(), Listed);
        }

        return {};
    }
}
