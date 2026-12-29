#include "MCPStateTreeTools.h"

#include "Agent/AgentEntityToken.h"
#include "Agent/AgentToolMarshal.h"
#include "Agent/AgentToolRegistry.h"
#include "Assets/Factories/Factory.h"
#include "Containers/Algorithm.h"
#include "MCPServer.h"
#include "MCPToolTypes.h"
#include "Session/SessionOps.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/StateTreeComponent.h"

namespace Lumina::MCP
{
    namespace MCPStateTreeToolsInternal
    {
        SStateTreeState* FindState(CStateTree* Tree, FName Name, FString& OutError)
        {
            const int32 Index = Algo::IndexOf(Tree->States, Name, &SStateTreeState::Name);
            if (Index == Constants::kIndexNone)
            {
                OutError = Lumina::Format("The tree has no state named '{}'.", Name);
                return nullptr;
            }
            return &Tree->States[Index];
        }

        SStateTreeNodeBase* FindNode(CStateTree* Tree, FName Name)
        {
            SStateTreeNodeBase* Found = nullptr;
            const auto Search = [&](auto& Slots)
            {
                for (FInstancedStruct& Slot : Slots)
                {
                    SStateTreeNodeBase* Node = Slot.GetMutablePtr<SStateTreeNodeBase>();
                    if (Found == nullptr && Node != nullptr && Node->Name == Name)
                    {
                        Found = Node;
                    }
                }
            };

            Search(Tree->Evaluators);
            for (SStateTreeState& State : Tree->States)
            {
                Search(State.EnterConditions);
                Search(State.Tasks);
                for (SStateTreeTransition& Transition : State.Transitions)
                {
                    Search(Transition.Conditions);
                }
            }
            return Found;
        }

        template<typename TBase>
        int32 AppendNode(TVector<TInstancedStruct<TBase>>& Slots, const FInstancedStruct& Node)
        {
            Slots.Emplace(Node);
            return Slots.Num() - 1;
        }

        // One undo step when an editor has the tree open, then the recompile every authored edit gets.
        void EditStateTree(CStateTree* Tree, FName Label, const TFunction<void()>& Mutate)
        {
            const TFunction<void()> Apply = [&]()
            {
                Mutate();
                Tree->Compile();
            };

            if (!SessionOps::RunObjectTransacted(Tree, Label, Apply))
            {
                Apply();
            }
            MarkAssetDirty(Tree);
        }

        void ReportStateTree(CStateTree* Tree, SStateTreeReport& Out)
        {
            Out.Name = FString(*Tree->GetName().ToString());

            FJsonValue Authored;
            if (Agent::WriteStruct(Tree->GetClass(), Tree, Authored).IsValid())
            {
                Out.Tree = Authored.ToString();
            }

            Out.bCompiled = Tree->GetRuntime()->IsValid();
            Out.Errors    = Tree->GetCompileErrors();
        }
    }

}

namespace Lumina
{
    FString CStateTreeToolset::Create(const SCreateStateTreeParams& In, SAssetInfo& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPStateTreeToolsInternal;
        FFixedString Path;
        FString Error;
        if (!MakeNewAssetPath(In.Folder, In.Name, Path, Error))
        {
            return Error;
        }

        const TStrongObjectPtr<CObject> Tree = CFactory::CreateAsset(nullptr, CStateTree::StaticClass(), FStringView(*Path, Path.Len()), Error);
        if (!Tree)
        {
            return Lumina::Format("State tree at {}: {}.", Path, Error);
        }

        KeepAssetLoaded(Tree.Get());

        Out.Name       = FString(*Tree->GetName().ToString());
        Out.Path       = FString(*Path);
        Out.AssetClass = FString(*CStateTree::StaticClass()->GetName().ToString());
        Out.Guid       = FString(*Tree->GetGUID().ToString());
        return {};
    }

    FString CStateTreeToolset::AddState(const SAddStateTreeStateParams& In, SStateTreeAddResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPStateTreeToolsInternal;
        CStateTree* Tree = nullptr;
        FString Error;
        if (!ResolveEditableAsset(FStringView(In.StateTree), Tree, Error))
        {
            return Error;
        }

        if (In.State.Name.IsNone())
        {
            return "A state needs a Name.";
        }
        if (Algo::IndexOf(Tree->States, In.State.Name, &SStateTreeState::Name) != Constants::kIndexNone)
        {
            return Lumina::Format("The tree already has a state named '{}'.", In.State.Name);
        }
        if (!In.State.Parent.IsNone() && FindState(Tree, In.State.Parent, Error) == nullptr)
        {
            return Error;
        }

        EditStateTree(Tree, "Add State Tree State (agent)", [&]() { Tree->States.Add(In.State); });
        Out.Index = Tree->States.Num() - 1;

        return {};
    }

    FString CStateTreeToolset::AddNode(const SAddStateTreeNodeParams& In, SStateTreeAddResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPStateTreeToolsInternal;
        CStateTree* Tree = nullptr;
        FString Error;
        if (!ResolveEditableAsset(FStringView(In.StateTree), Tree, Error))
        {
            return Error;
        }

        const FName Name(In.Name);
        if (!Name.IsNone() && FindNode(Tree, Name) != nullptr)
        {
            return Lumina::Format("The tree already has a node named '{}'.", In.Name);
        }

        CStruct* Type = ResolveInstancedStructType(SStateTreeNodeBase::StaticStruct(), FName(In.Type));
        if (Type == nullptr)
        {
            return Lumina::Format("No task, condition or evaluator struct is called '{}'.", In.Type);
        }

        FInstancedStruct Node(Type);
        FJsonValue Properties;
        if (!In.Properties.IsEmpty())
        {
            if (!FJsonValue::Parse(In.Properties, Properties))
            {
                return "Value is not JSON. Strings need quotes, so a quoted name rather than a bare word.";
            }

            if (const Agent::FMarshalResult Read = Agent::ReadStruct(Properties, Type, Node.GetMutableMemory()); !Read.IsValid())
            {
                return Read.Error;
            }
        }
        Node.GetMutablePtr<SStateTreeNodeBase>()->Name = Name;

        TFunction<int32()> Append;
        if (Type->IsChildOf(SStateTreeEvaluatorBase::StaticStruct()))
        {
            Append = [&]() { return AppendNode(Tree->Evaluators, Node); };
        }
        else
        {
            SStateTreeState* State = FindState(Tree, FName(In.State), Error);
            if (State == nullptr)
            {
                return Error;
            }

            if (Type->IsChildOf(SStateTreeTaskBase::StaticStruct()))
            {
                Append = [&, State]() { return AppendNode(State->Tasks, Node); };
            }
            else if (!Type->IsChildOf(SStateTreeConditionBase::StaticStruct()))
            {
                return Lumina::Format("{} is not a task, condition or evaluator.", In.Type);
            }
            else if (In.Transition < 0)
            {
                Append = [&, State]() { return AppendNode(State->EnterConditions, Node); };
            }
            else if (In.Transition < State->Transitions.Num())
            {
                Append = [&, State]() { return AppendNode(State->Transitions[In.Transition].Conditions, Node); };
            }
            else
            {
                return Lumina::Format("State '{}' has {} transition(s), so it has no transition {}.",
                    In.State, State->Transitions.Num(), In.Transition);
            }
        }

        EditStateTree(Tree, "Add State Tree Node (agent)", [&]() { Out.Index = Append(); });

        return {};
    }

    FString CStateTreeToolset::SetBinding(const SSetStateTreeBindingParams& In)
    {
        using namespace MCP;
        using namespace MCP::MCPStateTreeToolsInternal;
        CStateTree* Tree = nullptr;
        FString Error;
        if (!ResolveEditableAsset(FStringView(In.StateTree), Tree, Error))
        {
            return Error;
        }

        SStateTreeNodeBase* Node = In.Node.IsEmpty() ? nullptr : FindNode(Tree, FName(In.Node));
        if (Node == nullptr)
        {
            return Lumina::Format("The tree has no node named '{}'.", In.Node);
        }

        const FName Target = In.Binding.TargetField;
        if (Target.IsNone())
        {
            return "Binding.TargetField names the instance data field to fill.";
        }

        const int32 Existing = Algo::IndexOf(Node->Bindings, Target, &SStateTreeBinding::TargetField);
        const bool bRemove = In.Binding.SourceField.IsNone();
        if (bRemove && Existing == Constants::kIndexNone)
        {
            return Lumina::Format("Node '{}' has no binding to '{}' to remove.", In.Node, Target);
        }

        EditStateTree(Tree, "Set State Tree Binding (agent)", [&]()
        {
            if (bRemove)
            {
                Node->Bindings.RemoveAt(Existing);
            }
            else if (Existing == Constants::kIndexNone)
            {
                Node->Bindings.Add(In.Binding);
            }
            else
            {
                Node->Bindings[Existing] = In.Binding;
            }
        });

        return {};
    }

    FString CStateTreeToolset::AddTransition(const SAddStateTreeTransitionParams& In, SStateTreeAddResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPStateTreeToolsInternal;
        CStateTree* Tree = nullptr;
        FString Error;
        if (!ResolveEditableAsset(FStringView(In.StateTree), Tree, Error))
        {
            return Error;
        }

        SStateTreeState* State = FindState(Tree, FName(In.State), Error);
        if (State == nullptr)
        {
            return Error;
        }

        EditStateTree(Tree, "Add State Tree Transition (agent)", [&]() { State->Transitions.Add(In.Transition); });
        Out.Index = State->Transitions.Num() - 1;

        return {};
    }

    FString CStateTreeToolset::Compile(const SStateTreeRefParams& In, SStateTreeReport& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPStateTreeToolsInternal;
        CStateTree* Tree = nullptr;
        FString Error;
        if (!ResolveEditableAsset(FStringView(In.StateTree), Tree, Error))
        {
            return Error;
        }

        Tree->Compile();
        ReportStateTree(Tree, Out);

        return {};
    }

    FString CStateTreeToolset::Describe(const SStateTreeRefParams& In, SStateTreeReport& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPStateTreeToolsInternal;
        CStateTree* Tree = nullptr;
        FString Error;
        if (!Agent::ResolveAsset(FStringView(In.StateTree), Tree, Error))
        {
            return Error;
        }

        ReportStateTree(Tree, Out);

        return {};
    }

    FString CStateTreeToolset::InstanceState(const SStateTreeInstanceParams& In, SStateTreeInstanceResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPStateTreeToolsInternal;
        FString Error;
        ECS::FRegistry* Registry = SessionOps::GetSceneRegistry(Error);
        ECS::FEntity Entity = ECS::NullEntity;
        if (Registry == nullptr || !Agent::FEntityTokens::Resolve(*Registry, FStringView(In.Entity), Entity, Error))
        {
            return Error;
        }

        const SStateTreeComponent* Component = Registry->TryGet<ECS::Read<SStateTreeComponent>>(Entity);
        if (Component == nullptr)
        {
            return "That entity has no state tree component.";
        }

        const FStateTreeRunningInstance& Running = Component->Running;
        if (Running.Instance == nullptr || Running.Tree == nullptr)
        {
            return "That entity's state tree is not running. Start Play with editor.play first.";
        }

        // Only a superseded instance runs a runtime other than its tree's current one.
        if (Running.Instance->IsSuperseded())
        {
            return "The tree recompiled since this instance started, so it restarts on the next tick.";
        }

        const TSharedPtr<const FStateTreeRuntime> Runtime = Running.Tree->GetRuntime();
        for (const FStateTreeActiveState& Active : Running.Instance->GetActivePath())
        {
            Out.ActivePath.Emplace(*Runtime->States[Active.State].Name.ToString());
        }

        Out.StateTree = FString(*Running.Tree->GetGUID().ToString());
        Out.Status    = Running.Instance->GetStatus();
        Out.bWaiting  = Running.Instance->IsWaiting();

        return {};
    }
}
