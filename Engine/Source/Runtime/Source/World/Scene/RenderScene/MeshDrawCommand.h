#pragma once

#include "Renderer/ShaderHandle.h"
#include "Shared/SharedConstants.h"
#include "Platform/GenericPlatform.h"
#include <Core/Math/Hash/Hash.h>
#include <Renderer/RHIFwd.h>

namespace Lumina
{
	class CMaterialInterface;
	
	struct FRenderMaterialShaders
	{
		FShaderH VertexShader = {};
		FShaderH PixelShader = {};
	};

	// Keyed by what forces a distinct pipeline, so materials that compile to the same shaders share one batch and one draw.
	struct FDrawBatchKey
	{
		FShaderH VisBufferMeshShader = {};
		FShaderH VisBufferMeshShaderMasked = {};
		FShaderH MaskedVisBufferPixelShader = {};
		FShaderH MeshShaderBase = {};
		FShaderH MeshShaderShadow = {};
		FShaderH MeshShaderShadowMasked = {};
		FShaderH ShadowMaskedPixelShader = {};
		FShaderH PixelShader = {};

		uint32 bTranslucent : 1;
		uint32 bMasked : 1;
		uint32 bAdditive : 1;
		uint32 bModulate : 1;
		uint32 bWriteDepth : 1;
		uint32 bTwoSided : 1;
		// Set unless the material is known to leave every vertex where the mesh put it.
		uint32 bWorldPositionOffset : 1;
		// Batched apart so a batch has one static vertex format and its pipelines compile the other out.
		uint32 bDerivedTangents : 1;

		bool operator == (const FDrawBatchKey& Key) const
		{
			return VisBufferMeshShader        == Key.VisBufferMeshShader
				&& VisBufferMeshShaderMasked  == Key.VisBufferMeshShaderMasked
				&& MaskedVisBufferPixelShader == Key.MaskedVisBufferPixelShader
				&& MeshShaderBase             == Key.MeshShaderBase
				&& MeshShaderShadow           == Key.MeshShaderShadow
				&& MeshShaderShadowMasked     == Key.MeshShaderShadowMasked
				&& ShadowMaskedPixelShader    == Key.ShadowMaskedPixelShader
				&& PixelShader                == Key.PixelShader
				&& bTranslucent == Key.bTranslucent
				&& bMasked      == Key.bMasked
				&& bAdditive    == Key.bAdditive
				&& bModulate    == Key.bModulate
				&& bWriteDepth  == Key.bWriteDepth
				&& bTwoSided    == Key.bTwoSided
				&& bWorldPositionOffset == Key.bWorldPositionOffset
				&& bDerivedTangents     == Key.bDerivedTangents;
		}
	};

	inline uint64 GetTypeHash(const FDrawBatchKey& K)
	{
		size_t Seed = 0;
		for (FShaderH Entry : { K.VisBufferMeshShader, K.VisBufferMeshShaderMasked,
										   K.MaskedVisBufferPixelShader, K.MeshShaderBase,
										   K.MeshShaderShadow, K.MeshShaderShadowMasked,
										   K.ShadowMaskedPixelShader, K.PixelShader })
		{
			Hash::HashCombine(Seed, Entry.Handle);
		}
		Hash::HashCombine(Seed, K.bTranslucent);
		Hash::HashCombine(Seed, K.bMasked);
		Hash::HashCombine(Seed, K.bAdditive);
		Hash::HashCombine(Seed, K.bModulate);
		Hash::HashCombine(Seed, K.bWriteDepth);
		Hash::HashCombine(Seed, K.bTwoSided);
		Hash::HashCombine(Seed, K.bWorldPositionOffset);
		Hash::HashCombine(Seed, K.bDerivedTangents);
		return Seed;
	}

	struct FMeshDrawCommand
	{
		FShaderH					PixelShader = {};
		FShaderH					VertexShader = {};
		FShaderH					MeshShaderShadow = {};          // shadow depth (position-only out)
		FShaderH					MeshShaderBase = {};            // translucent / additive (full interpolants)
		FShaderH					VisBufferMeshShader = {};       // VisBuffer geometry, opaque (position-only out)
		FShaderH					VisBufferMeshShaderMasked = {}; // VisBuffer geometry, masked (full interpolants)
		FShaderH					MaskedVisBufferPixelShader = {};// masked-only PS: opacity clip before VisID/depth
		FShaderH					MeshShaderShadowMasked = {};    // shadow geometry, masked (full interpolants)
		FShaderH					ShadowMaskedPixelShader = {};   // masked-only PS: opacity clip before shadow depth
		uint32                      		IndirectDrawOffset = 0;
		uint32                      		DrawCount = 0;
		uint32                      		bTranslucent : 1;
		uint32                      		bMasked : 1;
		uint32                      		bAdditive : 1;
		uint32                      		bModulate : 1;        // blends as DstColor * Src, so it skips the moments too
		uint32                      		bWriteDepth : 1;      // unordered blend lane only; the OIT lane reads depth and never writes
		uint32                      		bTwoSided : 1;        // two-sided material: VisBuffer disables back-face cull
		uint32                      		bAnySkinned : 1;      // batch has >=1 skinned binding (SPEC_VERTEX_FORMAT variant select)
		uint32                      		bAnyStatic  : 1;      // batch has >=1 static binding; both set => mixed => dynamic
		uint32                      		bWorldPositionOffset : 1;
		uint32                      		bDerivedTangents : 1; // its static bindings load the normal-derived tangent
	};

	// Which vertex loads the instances drawn by a pipeline need, OR'd across everything it draws.
	enum EVertexKinds : uint8
	{
		VertexKind_Static         = 1 << 0,
		VertexKind_Skinned        = 1 << 1,
		VertexKind_DerivedTangent = 1 << 2,
		VertexKind_All            = VertexKind_Static | VertexKind_Skinned | VertexKind_DerivedTangent,
	};

	FORCEINLINE uint8 GetVertexKinds(const FMeshDrawCommand& Batch)
	{
		const uint8 StaticKind = Batch.bDerivedTangents ? VertexKind_DerivedTangent : VertexKind_Static;
		return (uint8)((Batch.bAnyStatic ? StaticKind : 0u) | (Batch.bAnySkinned ? VertexKind_Skinned : 0u));
	}

	// One kind specializes to its own loads, and a mix or nothing proven takes VERTEX_FORMAT_ANY to avoid a wrong vertex stride.
	FORCEINLINE uint8 SelectVertexFormat(uint8 Kinds)
	{
		switch (Kinds)
		{
		case VertexKind_Static:         return VERTEX_FORMAT_STATIC;
		case VertexKind_Skinned:        return VERTEX_FORMAT_SKINNED;
		case VertexKind_DerivedTangent: return VERTEX_FORMAT_DERIVED_TANGENT;
		default:                        return VERTEX_FORMAT_ANY;
		}
	}

	FORCEINLINE uint8 SelectVertexFormat(const FMeshDrawCommand& Batch)
	{
		return SelectVertexFormat(GetVertexKinds(Batch));
	}
}
