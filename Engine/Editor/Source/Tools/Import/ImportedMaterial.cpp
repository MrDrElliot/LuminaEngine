#include "EditorPCH.h"
#include "ImportedMaterial.h"

#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/Material/MaterialInstance.h"
#include "Assets/AssetTypes/Mesh/Mesh.h"
#include "Assets/AssetTypes/Textures/Texture.h"
#include "Containers/Algorithm.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Log/Log.h"
#include "Mesh/ImportedAssets.h"
#include "TaskSystem/ThreadedCallback.h"

namespace Lumina::Import::Materials
{
    namespace
    {
        constexpr float kValueTolerance = 1e-5f;

        // Zero is what an inherited parameter counts as, so no value may hash to it.
        constexpr uint64 kNoValue = 0;

        uint64 HashValue(const SMaterialParameterOverride& Value)
        {
            const FGuid Texture = Value.Texture.IsValid() ? Value.Texture->GetGUID() : FGuid();
            uint64 Hash = Hash::GetHash64(&Value.Scalar, sizeof(Value.Scalar));
            Hash = Hash::GetHash64(&Value.Vector, sizeof(Value.Vector), Hash);
            Hash = Hash::GetHash64(Texture.Data(), FGuid::GUID_SIZE, Hash);
            return Hash != kNoValue ? Hash : 1;
        }

        uint64 FindImportedValue(const SMaterialImportRecord& Record, const FName& Name)
        {
            const SImportedMaterialParameter* Found = Record.Parameters.FindByPredicate([&](const SImportedMaterialParameter& Parameter)
            {
                return Parameter.ParameterName == Name;
            });
            return Found != nullptr ? Found->ValueHash : kNoValue;
        }

        // Covers a value added, changed or removed, since each one differs from what the import left.
        bool IsChangedByHand(const CMaterialInstance& Instance, const SMaterialImportRecord& Last, const FName& Name)
        {
            const SMaterialParameterOverride* Override = Instance.FindOverride(Name);
            const uint64 Value = Override != nullptr && Override->bEnabled ? HashValue(*Override) : kNoValue;
            return Value != FindImportedValue(Last, Name);
        }

        bool IsNearlySame(const FVector4& A, const FVector4& B)
        {
            return Math::Abs(A.x - B.x) <= kValueTolerance && Math::Abs(A.y - B.y) <= kValueTolerance
                && Math::Abs(A.z - B.z) <= kValueTolerance && Math::Abs(A.w - B.w) <= kValueTolerance;
        }

        bool IsNearlySame(const FImportedParameter& Parameter, const SMaterialParameterOverride& Override)
        {
            switch (Parameter.Type)
            {
            case EMaterialParameterType::Scalar:  return Math::Abs(Override.Scalar - Parameter.Value.Scalar) <= kValueTolerance;
            case EMaterialParameterType::Vector:  return IsNearlySame(Override.Vector, Parameter.Value.Vector);
            case EMaterialParameterType::Texture: return Override.Texture == Parameter.Value.Texture;
            }
            return false;
        }

        void SetValue(CMaterialInstance& Instance, const FImportedParameter& Parameter)
        {
            const SMaterialParameterOverride& Value = Parameter.Value;
            switch (Parameter.Type)
            {
            case EMaterialParameterType::Scalar:  Instance.SetScalarValue(Value.ParameterName, Value.Scalar);         break;
            case EMaterialParameterType::Vector:  Instance.SetVectorValue(Value.ParameterName, Value.Vector);         break;
            case EMaterialParameterType::Texture: Instance.SetTextureValue(Value.ParameterName, Value.Texture.Get()); break;
            }
        }
    }

    FImportedMaterial::FImportedMaterial(FStringView SourceMaterial, FStringView MasterName, TVector<FImportedParameter>&& InParameters)
        : Parameters(Move(InParameters))
    {
        Record.SourceMaterial = FString(SourceMaterial);
        Record.Master         = FString(MasterName);
        for (const FImportedParameter& Parameter : Parameters)
        {
            Record.Parameters.Emplace(Parameter.Value.ParameterName, HashValue(Parameter.Value));
        }
    }

    bool FImportedMaterial::Matches(const CMaterialInstance& Instance, const CMaterialInterface* Parent) const
    {
        const auto IsEnabled = [](const SMaterialParameterOverride& Override) { return Override.bEnabled; };
        if (Instance.Material.Get() != Parent || Algo::CountIf(Instance.Overrides, IsEnabled) != Parameters.Num())
        {
            return false;
        }
        return Algo::AllOf(Parameters, [&](const FImportedParameter& Parameter)
        {
            const SMaterialParameterOverride* Override = Instance.FindOverride(Parameter.Value.ParameterName);
            return Override != nullptr && Override->bEnabled && IsNearlySame(Parameter, *Override);
        });
    }

    void FImportedMaterial::ApplyTo(CMaterialInstance& Instance) const
    {
        SMaterialImportRecord Last = Instance.SourceRecord;
        if (!Last.IsSet())
        {
            Last.Parent = Instance.Material.Get();
        }
        Instance.SourceRecord = Record;
        Instance.SourceRecord.Parent = Master.IsValid() ? TSoftObjectPtr<CMaterialInterface>(Master.Get()) : Last.Parent;

        if (!Instance.Material.IsValid())
        {
            Instance.Material = Master.Get();
        }
        else if (Master.IsValid() && Last.Master != Record.Master && Last.Parent.GetGUID() == Instance.Material->GetGUID())
        {
            Instance.SetParentMaterial(Master.Get());
        }

        int32 NumOverruled = 0;
        for (const FImportedParameter& Parameter : Parameters)
        {
            const FName& Name = Parameter.Value.ParameterName;
            if (!IsChangedByHand(Instance, Last, Name))
            {
                SetValue(Instance, Parameter);
            }
            else if (Last.IsSet() && HashValue(Parameter.Value) != FindImportedValue(Last, Name))
            {
                ++NumOverruled;
            }
        }
        for (const SImportedMaterialParameter& Dropped : Last.Parameters)
        {
            if (FindImportedValue(Record, Dropped.ParameterName) == kNoValue && !IsChangedByHand(Instance, Last, Dropped.ParameterName))
            {
                Instance.RemoveOverride(Dropped.ParameterName);
            }
        }

        if (NumOverruled > 0)
        {
            LOG_INFO("[MaterialImport] '{}' keeps {} value(s) set by hand that its source file changed too.", Instance.GetName(), NumOverruled);
        }
    }

    void FImportedMaterial::UpdateLive(CMaterialInstance& Instance) const
    {
        MainThread::Enqueue([Imported = *this, Live = TStrongObjectPtr<CMaterialInstance>(&Instance)]
        {
            if (Live.IsValid())
            {
                Imported.ApplyTo(*Live);
                Mesh::SaveReplacedAsset(Live.Get());
            }
        });
    }

    void CopyInstance(const CMaterialInstance& Source, CMaterialInstance& Copy)
    {
        Copy.Material              = Source.Material;
        Copy.bOverrideShadingModel = Source.bOverrideShadingModel;
        Copy.ShadingModelOverride  = Source.ShadingModelOverride;
        Copy.Overrides             = Source.Overrides;
        Copy.StaticSwitchOverrides = Source.StaticSwitchOverrides;
        Copy.SourceRecord          = Source.SourceRecord;
    }

    bool IsUsedByOtherSource(const CMaterialInstance& Instance, FStringView SourcePath)
    {
        return Algo::AnyOf(FAssetRegistry::Get().GetReferencersOf(Instance.GetGUID()), [&](const FAssetDataPtr& Referencer)
        {
            const CClass* Class = FindObject<CClass>(Referencer->AssetClass);
            if (Class == nullptr || !Class->IsChildOf(CMesh::StaticClass()))
            {
                return false;
            }
            // One that never came from a file has nothing of its own to keep, so it follows this source.
            const TStrongObjectPtr<CMesh> User = LoadObject<CMesh>(Referencer->AssetGUID);
            return User.IsValid() && !User->SourcePath.IsEmpty() && User->SourcePath.View() != SourcePath;
        });
    }
}
