#pragma once

#include "Assets/Factories/Factory.h"
#include "Assets/AssetTypes/Animation/BoneSprings/BoneSpringProfile.h"
#include "BoneSpringProfileFactory.generated.h"

namespace Lumina
{
    REFLECT()
    class CBoneSpringProfileFactory : public CFactory
    {
        GENERATED_BODY()
    public:

        TStrongObjectPtr<CObject> CreateNew(const FName& Name, CPackage* Package) override;

        FString GetAssetName() const override { return "Bone Spring Profile"; }
        FStringView GetDefaultAssetCreationName() override { return "NewBoneSpringProfile"; }
        FString GetAssetDescription() const override { return "Bones that swing loosely on top of a character's animation as it moves, turns and gets hit."; }
        CClass* GetAssetClass() const override { return CBoneSpringProfile::StaticClass(); }
        FString GetCategory() const override { return "Animation"; }
    };
}
