#include "Core/Threading/Thread.h"
#include "EditorPCH.h"
#include "Importer.h"
#include "Assets/Factories/Factory.h"

#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "FileSystem/FileSystem.h"
#include "ImportPipeline.h"

namespace Lumina
{
    void FImportResult::Finish(const FImportRequest& Request)
    {
        if (Succeeded() && CreatedObjects.IsEmpty() && !Request.bReplaceExisting)
        {
            Error = "The importer produced no assets.";
        }

        // Reverse order, since a generated graph must die before the material it back-references.
        while (!CreatedObjects.IsEmpty())
        {
            CreatedObjects.Pop();
        }

        for (CPackage* Package : UnsavedPackages)
        {
            CFactory::DiscardNewPackage(Package);
        }
        UnsavedPackages.Reset();
    }


    bool CImporter::SupportsExtension(FStringView Ext) const
    {
        TVector<FStringView> Extensions;
        GetSupportedExtensions(Extensions);

        return Algo::AnyOf(Extensions, [&Ext](const FStringView& Supported)
        {
            return EqualsIgnoreCase(Supported, Ext);
        });
    }

    namespace
    {
        // A copy, since a step may rewrite the list it is read from.
        template<typename TFunc>
        void ForEachProcessor(const TVector<TInstancedStruct<SImportProcessor>>& Processors, TFunc&& Func)
        {
            const TVector<TInstancedStruct<SImportProcessor>> Steps = Processors;
            for (const TInstancedStruct<SImportProcessor>& Step : Steps)
            {
                if (const SImportProcessor* Processor = Step.Get())
                {
                    Func(*Processor);
                }
            }
        }
    }

    void CImporter::BeginBuild(const FImportRequest& Request)
    {
        Provenance.Confirmed    = ImportPipeline::SaveSettings(this);
        Provenance.SourceHash   = ImportPipeline::HashSourceFile(FStringView(*Request.SourcePath, Request.SourcePath.Len()));

        FImportContext Context{ *this, Request };
        ForEachProcessor(Processors, [&](const SImportProcessor& Processor) { Processor.PreImport(Context); });
    }

    void CImporter::Build(const FImportRequest& Request, FImportResult& OutResult, FScopedSlowTask* Progress)
    {
        BeginBuild(Request);
        BuildAssets(Request, OutResult, Progress);
    }

    bool CImporter::Reimport(CObject* Asset, const FImportRequest& Request, FScopedSlowTask* Progress)
    {
        BeginBuild(Request);
        if (!ReimportAsset(Asset, Request, Progress))
        {
            return false;
        }
        PrepareImportedAsset(Asset, Request);
        return true;
    }

    void CImporter::RunPostParseMesh(const FImportRequest& Request, Import::Mesh::FMeshImportData& Data)
    {
        FImportContext Context{ *this, Request };
        ForEachProcessor(Processors, [&](const SImportProcessor& Processor) { Processor.PostParseMesh(Context, Data); });
    }

    void CImporter::PrepareImportedAsset(CObject* Asset, const FImportRequest& Request)
    {
        if (Asset == nullptr)
        {
            return;
        }
        FImportContext Context{ *this, Request };
        ForEachProcessor(Processors, [&](const SImportProcessor& Processor) { Processor.PostImport(Context, Asset); });
        if (CAsset* Imported = Cast<CAsset>(Asset); Imported != nullptr && CanReimport(Asset->GetClass()))
        {
            Imported->SetImportRecord(MakeImportRecord(Request));
        }
    }

    SImportRecord CImporter::MakeImportRecord(const FImportRequest& Request)
    {
        const FJsonValue Current = ImportPipeline::SaveSettings(this);
        const FJsonValue& Confirmed = Provenance.Confirmed.IsNull() ? Current : Provenance.Confirmed;
        const FJsonValue& Base = Provenance.Base.IsNull() ? Confirmed : Provenance.Base;
        const FJsonValue Defaults = ImportPipeline::SaveSettings(GetClass()->GetDefaultObject<CImporter>());

        SImportRecord Record;
        Record.Importer    = GetClass()->GetName();
        Record.Preset      = Provenance.Preset;
        Record.Rules       = Provenance.Rules;
        Record.Overrides   = FJsonValue::MakeMergePatch(Base, Confirmed).ToString();
        Record.Settings    = FJsonValue::MakeMergePatch(Defaults, Current).ToString();
        Record.SourceHash  = Provenance.SourceHash;
        Record.Fingerprint = ImportPipeline::ComputeFingerprint(this, FJsonValue::MakeMergePatch(Defaults, Confirmed).ToString());
        return Record;
    }

    TVector<CImporter*> CImporter::GetImporters()
    {
        TVector<CImporter*> Importers;
        ForEachSubclassDefault<CImporter>([&Importers](CImporter& Importer) { Importers.Add(&Importer); });
        return Importers;
    }

    CImporter* CImporter::FindImporterForExtension(FStringView Ext)
    {
        CImporter* Best = nullptr;
        for (CImporter* Importer : GetImporters())
        {
            if (!Importer->SupportsExtension(Ext))
            {
                continue;
            }
            if (Best == nullptr || Importer->GetPriority() > Best->GetPriority())
            {
                Best = Importer;
            }
        }
        return Best;
    }

    CImporter* CImporter::FindReimporter(const CStruct* AssetClass)
    {
        if (AssetClass == nullptr)
        {
            return nullptr;
        }

        CImporter* Best = nullptr;
        for (CImporter* Importer : GetImporters())
        {
            if (!Importer->CanReimport(AssetClass))
            {
                continue;
            }
            if (Best == nullptr || Importer->GetPriority() > Best->GetPriority())
            {
                Best = Importer;
            }
        }
        return Best;
    }

    CImporter* CImporter::CreateImporterOfClass(CClass* ImporterClass)
    {
        if (ImporterClass == nullptr)
        {
            return nullptr;
        }

        TStrongObjectPtr<CImporter> Instance = NewObject<CImporter>(ImporterClass);
        if (Instance == nullptr)
        {
            return nullptr;
        }

        Instance->AddToRoot();
        return Instance.Get();
    }

    void CImporter::DestroyImporter(CImporter* Importer)
    {
        if (Importer == nullptr)
        {
            return;
        }

        Importer->ReleaseSourceData();
        // The root set holds the only strong reference, so unrooting is what destroys it.
        Importer->RemoveFromRoot();
    }
}
