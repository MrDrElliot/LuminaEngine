#include "Core/Threading/Thread.h"
#include "EditorPCH.h"
#include "Importer.h"
#include "Assets/Factories/Factory.h"

#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "FileSystem/FileSystem.h"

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

    namespace
    {
        CImporterRegistry* GImporterRegistry = nullptr;
    }

    void CImporter::PostCreateCDO()
    {
        CImporterRegistry::Get().RegisterImporter(this);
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

    CImporterRegistry& CImporterRegistry::Get()
    {
        static FOnceFlag Flag;
        CallOnce(Flag, []()
        {
            GImporterRegistry = NewRootedObject<CImporterRegistry>();
        });

        return *GImporterRegistry;
    }

    void CImporterRegistry::RegisterImporter(CImporter* Importer)
    {
        // The base CDO claims nothing, so keeping it out lets every lookup skip a concreteness test.
        if (Importer == nullptr || Importer->GetClass() == CImporter::StaticClass())
        {
            return;
        }
        Importers.Add(Importer);
    }

    CImporter* CImporterRegistry::FindImporterForExtension(FStringView Ext) const
    {
        CImporter* Best = nullptr;
        for (CImporter* Importer : Importers)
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

    CImporter* CImporterRegistry::FindReimporter(const CStruct* AssetClass) const
    {
        if (AssetClass == nullptr)
        {
            return nullptr;
        }

        CImporter* Best = nullptr;
        for (CImporter* Importer : Importers)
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

    CImporter* CImporterRegistry::CreateImporterFor(FStringView SourcePath) const
    {
        CImporter* CDO = FindImporterForExtension(VFS::Extension(SourcePath));
        return CDO != nullptr ? CreateImporterOfClass(CDO->GetClass()) : nullptr;
    }

    CImporter* CImporterRegistry::CreateImporterOfClass(CClass* ImporterClass)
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

        // Seeded from the CDO so settings the user chose last time carry into the next import.
        if (CImporter* CDO = ImporterClass->GetDefaultObject<CImporter>())
        {
            CDO->CopyPropertiesTo(Instance.Get());
        }

        Instance->AddToRoot();
        return Instance.Get();
    }

    void CImporterRegistry::DestroyImporter(CImporter* Importer)
    {
        if (Importer == nullptr)
        {
            return;
        }

        Importer->ReleaseSourceData();
        // The root set holds the only strong reference, so unrooting is what destroys it.
        Importer->RemoveFromRoot();
    }

    bool CImporterRegistry::IsExtensionSupported(FStringView Ext) const
    {
        return FindImporterForExtension(Ext) != nullptr;
    }

    FFixedString CImporterRegistry::BuildFileDialogFilter() const
    {
        TVector<FStringView> Extensions;
        for (CImporter* Importer : Importers)
        {
            Importer->GetSupportedExtensions(Extensions);
        }

        if (Extensions.IsEmpty())
        {
            return FFixedString("All Files (*.*)\0*.*\0\0", 21);
        }

        FFixedString Patterns;
        for (const FStringView& Ext : Extensions)
        {
            if (!Patterns.IsEmpty())
            {
                Patterns.Append(";");
            }
            Patterns.Append("*").Append(Ext.GetData(), Ext.Len());
        }

        // Win32 filters are a double-null-terminated run of null-separated pairs.
        FFixedString Filter;
        Filter.Append("Supported Files (").Append(Patterns).Append(")");
        Filter.AppendChar('\0');
        Filter.Append(Patterns);
        Filter.AppendChar('\0');
        Filter.Append("All Files (*.*)");
        Filter.AppendChar('\0');
        Filter.Append("*.*");
        Filter.AppendChar('\0');
        Filter.AppendChar('\0');

        return Filter;
    }
}
