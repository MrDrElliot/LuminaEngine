#include "AnimGraphNode_SubGraph.h"
#include "Animation/AnimGraphOps.h"
#include "Containers/Algorithm.h"
#include "Core/Object/Cast.h"
#include "UI/Tools/NodeGraph/Animation/AnimationGraphCompiler.h"
#include "UI/Tools/NodeGraph/Animation/AnimationGraphNodeGraph.h"

namespace Lumina
{
    void CAnimGraphNode_InputPose::BuildNode()
    {
        PosePin = CreateAnimPin("Pose", ENodePinDirection::Output, EAnimPinType::Pose);
    }

    void CAnimGraphNode_InputPose::GenerateBytecode(FAnimationGraphCompiler& Compiler)
    {
        uint16 Register = 0;
        if (!Compiler.TryGetSubGraphInput(InputName, Register))
        {
            Register = Compiler.EmitRefPose();
        }
        Compiler.SetPinRegister(PosePin, Register);
    }

    void CAnimGraphNode_InputValue::BuildNode()
    {
        ValuePin = CreateAnimPin("Value", ENodePinDirection::Output, EAnimPinType::Value);
    }

    void CAnimGraphNode_InputValue::GenerateBytecode(FAnimationGraphCompiler& Compiler)
    {
        uint16 Register = 0;
        if (!Compiler.TryGetSubGraphInput(InputName, Register))
        {
            Register = Compiler.EmitLoadConst(DefaultValue);
        }
        Compiler.SetPinRegister(ValuePin, Register);
    }

    FString CAnimGraphNode_SubGraph::GetNodeTitleText() const
    {
        return Graph.IsValid() ? Graph->GetName().ToString() : FString(GetNodeDisplayName());
    }

    void CAnimGraphNode_SubGraph::BuildNode()
    {
        PoseOutPin = CreateAnimPin("Result", ENodePinDirection::Output, EAnimPinType::Pose);
        for (const SAnimSubGraphPin& Pin : Pins)
        {
            CAnimGraphPin* Input = CreateAnimPin(Pin.Name.ToString(), ENodePinDirection::Input,
                Pin.bPose ? EAnimPinType::Pose : EAnimPinType::Value, Pin.Default);
            if (!Pin.bPose)
            {
                BindFloatPinEditor(Input);
            }
        }
    }

    bool CAnimGraphNode_SubGraph::SyncPins()
    {
        TVector<SAnimSubGraphPin> Fresh;
        if (CAnimationGraphNodeGraph* Child = AnimGraphOps::FindOrCreateGraph(Graph.Get()))
        {
            Child->CollectSubGraphInputs(Fresh);
        }

        const bool bSame = Fresh.Num() == Pins.Num() && Algo::AllOf(Fresh, [&](const SAnimSubGraphPin& Pin)
        {
            const SAnimSubGraphPin& Old = Pins[(int32)(&Pin - Fresh.GetData())];
            return Old.Name == Pin.Name && Old.bPose == Pin.bPose && Old.Default == Pin.Default;
        });
        if (bSame)
        {
            return false;
        }

        Pins = Move(Fresh);
        RebuildPins();
        return true;
    }

    void CAnimGraphNode_SubGraph::GenerateBytecode(FAnimationGraphCompiler& Compiler)
    {
        THashMap<FName, uint16> Inputs;
        const auto& InputPins = GetInputPins();
        for (int32 i = 0; i < Pins.Num() && i < InputPins.Num(); ++i)
        {
            Inputs[Pins[i].Name] = Pins[i].bPose ? ResolvePoseInput(InputPins[i].Get(), Compiler)
                                                 : ResolveValueInput(InputPins[i].Get(), Compiler);
        }

        CAnimationGraphNodeGraph* Child = AnimGraphOps::FindOrCreateGraph(Graph.Get());
        uint16 PoseReg = 0;
        if (Child == nullptr || !Compiler.PushSubGraph(Graph.Get(), Move(Inputs)))
        {
            EdNodeGraph::FError NodeError;
            NodeError.Name        = Child == nullptr ? "No Sub Graph" : "Recursive Sub Graph";
            NodeError.Description = Child == nullptr ? FString("Sub Graph node has no animation graph assigned.")
                                                     : FString("'") + Graph->GetName().ToString() + "' ends up running itself.";
            NodeError.Node        = this;
            Compiler.AddError(NodeError);
            PoseReg = Compiler.EmitRefPose();
        }
        else
        {
            if (!Child->CompileNodes(Compiler, PoseReg))
            {
                PoseReg = Compiler.EmitRefPose();
            }
            Compiler.PopSubGraph();
        }

        Compiler.SetPinRegister(PoseOutPin, PoseReg);
    }
}
