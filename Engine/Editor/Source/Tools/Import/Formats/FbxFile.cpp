#include "EditorPCH.h"
#include "FbxReader.h"

#include <atomic>

#include "Containers/Algorithm.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "TaskSystem/Fork/ForkRuntime.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina::Import
{
    bool FFbxFile::Load(FStringView Path, FString& OutReason)
    {
        TVector<uint8> Bytes;
        if (!Filesystem::ReadFile(Bytes, Path))
        {
            OutReason = "the file could not be read.";
            return false;
        }
        return Document.Parse(Move(Bytes), OutReason) && FFbxReader(*this, Document, Path, OutReason).Read();
    }

    // The largest go first, so no thread is left with a big one at the end.
    bool FArrayReads::Run()
    {
        constexpr int64 kWorthSharing = 64 * 1024;
        Algo::Sort(Reads, [](const FRead& A, const FRead& B) { return A.Cost > B.Cost; });
        int64 Cost = 0;
        for (const FRead& Read : Reads)
        {
            Cost += Read.Cost;
        }

        std::atomic<int32> Next    = 0;
        std::atomic<bool>  bIntact = true;
        const auto Work = [&](uint32)
        {
            for (int32 i = Next++; i < Reads.Num(); i = Next++)
            {
                if (!Reads[i].Decode(Document, Reads[i].Node, Reads[i].Out))
                {
                    bIntact = false;
                }
            }
        };
        if (Cost < kWorthSharing)
        {
            Work(0);
        }
        else
        {
            Jobs::ParallelFor(Math::Min(static_cast<uint32>(Reads.Num()), Jobs::GetNumWorkers() + 1), Work, 1);
        }
        return bIntact;
    }

    FFbxReader::FFbxReader(FFbxFile& InFile, const FFbxDocument& InDocument, FStringView InPath, FString& InReason)
        : File(InFile)
        , Document(InDocument)
        , Path(InPath)
        , Reason(InReason)
        , Objects(InDocument)
        , Reads(InDocument)
    {
    }

    bool FFbxReader::Fail(FStringView Why)
    {
        Reason = Why;
        return false;
    }

    bool FFbxReader::Read()
    {
        if (!Objects.Read(Reason))
        {
            return false;
        }
        ReadExporter();
        ReadSettings();
        NumberItems();
        for (int32 Object = 0; Object < Objects.Num(); ++Object)
        {
            switch (Objects[Object].Kind)
            {
            case EKind::Light:   ReadLight(Object); break;
            case EKind::Camera:  ReadCamera(Object); break;
            case EKind::Mesh:    CollectMesh(Object); break;
            case EKind::Cluster: CollectCluster(Object); break;
            case EKind::Shape:   CollectShape(Object); break;
            case EKind::BlendChannel: Reads.Add(Document.Find(Objects[Object].Source, "FullWeights"), File.BlendChannels[ItemOf(Object)].FullWeights); break;
            default: break;
            }
        }
        if (!Reads.Run())
        {
            return Fail("part of its data is damaged.");
        }
        if (!ReadCurves())
        {
            return false;
        }
        ReadAnimatedValues();
        if (!ReadNodes() || !ReadMeshes() || !ReadSkins() || !ReadBlendShapes())
        {
            return false;
        }
        ReadTextures();
        ReadMaterials();
        ReadClips();
        return true;
    }

    // Gives every list its final size, as the arrays in them are filled from several threads.
    void FFbxReader::NumberItems()
    {
        int32 Counts[static_cast<int32>(EKind::Curve) + 1] = {};
        Items.SetNumUninitialized(Objects.Num());
        for (int32 Object = 0; Object < Objects.Num(); ++Object)
        {
            Items[Object] = Counts[static_cast<int32>(Objects[Object].Kind)]++;
        }

        const auto CountOf = [&](EKind Kind) { return Counts[static_cast<int32>(Kind)]; };
        NodeSources.SetNum(CountOf(EKind::Node));
        File.Lights.SetNum(CountOf(EKind::Light));
        File.Cameras.SetNum(CountOf(EKind::Camera));
        File.Meshes.SetNum(CountOf(EKind::Mesh));
        MeshArrays.SetNum(CountOf(EKind::Mesh));
        File.Skins.SetNum(CountOf(EKind::Skin));
        File.Clusters.SetNum(CountOf(EKind::Cluster));
        ClusterArrays.SetNum(CountOf(EKind::Cluster));
        File.Shapes.SetNum(CountOf(EKind::Shape));
        File.BlendChannels.SetNum(CountOf(EKind::BlendChannel));
        File.Textures.SetNum(CountOf(EKind::Texture));
        File.Materials.SetNum(CountOf(EKind::Material));
        AnimatedValues.SetNum(CountOf(EKind::AnimatedValue));
        Curves.SetNum(CountOf(EKind::Curve));
    }
}
