#pragma once

#include "Core/Object/Cast.h"
#include "MaterialNodeExpression.h"
#include "UI/Tools/NodeGraph/Material/MaterialInput.h"
#include "UI/Tools/NodeGraph/Material/MaterialOutput.h"

namespace Lumina
{
    /**
     * Adds a named input pin to an expression node.
     *
     * Inline in a header rather than copied into each MaterialNode_*.cpp: identical file-scope
     * copies compile fine one translation unit at a time, but collide the moment those files share
     * one, which is what a unity build makes them do.
     */
    inline FMaterialInput* MakeIn(
        CEdGraphNode* Self, const FString& Name, EMaterialInputType Type = EMaterialInputType::Float, EComponentMask Mask = EComponentMask::RGBA)
    {
        FMaterialInput* Pin = Self->CreatePin<FMaterialInput>(Name, ENodePinDirection::Input);
        Pin->SetInputType(Type);
        Pin->SetComponentMask(Mask);
        return Pin;
    }

    // An input that edits the node's own value at Index while no wire drives it.
    inline FMaterialInput* MakeValueIn(CEdGraphNode* Self, const FString& Name, uint32 Index)
    {
        FMaterialInput* Pin = MakeIn(Self, Name);
        Pin->SetShouldDrawEditor(true);
        Pin->SetIndex(Index);
        return Pin;
    }

    /**
     * Adds a NAMED output pin to an expression node.
     *
     * For nodes publishing several outputs, which therefore skip Super::BuildNode (that creates the
     * single unnamed Output) and bind each pin individually through ResolvedVar.
     *
     * Lives here for the same reason MakeIn does: a file-scope copy per node .cpp is fine until a
     * unity build puts two of them in one translation unit and they collide.
     */
    inline FMaterialOutput* MakeOut(CEdGraphNode* Self, const FString& Name, EMaterialInputType Type, EComponentMask Mask = EComponentMask::None)
    {
        FMaterialOutput* Pin = Self->CreatePin<FMaterialOutput>(Name, ENodePinDirection::Output);
        Pin->SetInputType(Type);
        Pin->SetComponentMask(Mask);
        return Pin;
    }

    // One channel of a vector output, drawn in that channel's color.
    inline FMaterialOutput* MakeChannelOut(CEdGraphNode* Self, const FString& Name, EComponentMask Channel)
    {
        FMaterialOutput* Pin = MakeOut(Self, Name, EMaterialInputType::Float, Channel);
        switch (Channel)
        {
        case EComponentMask::R: Pin->SetPinColor(IM_COL32(255, 10, 10, 255)); break;
        case EComponentMask::G: Pin->SetPinColor(IM_COL32(10, 255, 10, 255)); break;
        case EComponentMask::B: Pin->SetPinColor(IM_COL32(10, 10, 255, 255)); break;
        default: break;
        }
        return Pin;
    }
}
