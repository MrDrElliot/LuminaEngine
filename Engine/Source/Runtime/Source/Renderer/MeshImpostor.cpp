#include "RuntimePCH.h"
#include "MeshImpostor.h"
#include "BlockCompression.h"

namespace Lumina
{
    namespace MeshImpostorInternal
    {
        TVector<uint8> CompressAtlas(const FMeshImpostor& Source, const TVector<uint8>& Texels, uint32 MipCount)
        {
            TVector<uint8> Out;
            for (uint32 Mip = 0; Mip < MipCount; ++Mip)
            {
                const uint32 Side = Source.GetAtlasSize() >> Mip;
                const TVector<uint8> Blocks = BlockCompression::Encode(EFormat::BC7_UNORM, Texels.GetData() + Source.GetMipOffset(Mip), Side, Side, BlockCompression::EEffort::Fast);
                Out.Append(Blocks.GetData(), Blocks.Num());
            }
            return Out;
        }
    }

    void Impostor::Compress(FMeshImpostor& Impostor)
    {
        if (Impostor.bCompressed || !Impostor.IsValid() || Impostor.FrameSize < FMeshImpostor::kBlockSide)
        {
            return;
        }

        LUMINA_PROFILE_SCOPE();

        FMeshImpostor Compressed = Impostor;
        Compressed.bCompressed = true;
        const uint32 MipCount  = Compressed.GetMipCount();
        Compressed.BaseColor   = MeshImpostorInternal::CompressAtlas(Impostor, Impostor.BaseColor, MipCount);
        Compressed.NormalDepth = MeshImpostorInternal::CompressAtlas(Impostor, Impostor.NormalDepth, MipCount);
        if (Impostor.HasEmissive())
        {
            Compressed.Emissive = MeshImpostorInternal::CompressAtlas(Impostor, Impostor.Emissive, MipCount);
        }
        Impostor = Move(Compressed);
    }
}
