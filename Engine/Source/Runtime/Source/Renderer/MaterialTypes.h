#pragma once
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Math/Math.h"
#include "Shared/SharedConstants.h"
#include "Renderer/GPUSpan.h"
#include "MaterialTypes.generated.h"

namespace Lumina
{
    class CGrassType;

    // Must match EMaterialFlags in Common.slang.
    enum class EMaterialGPUFlags : uint32
    {
        None        = 0,
        Masked      = 1 << 0,
        Translucent = 1 << 1,
        Additive    = 1 << 2,

        // Bits 3 to 5 hold an EMaterialShadingModel value rather than one flag per model, and Unlit is model 1.
        Unlit       = 1 << 3,

        // Stored inverted so a material saved before the flag existed still reads as receiving decals.
        NoDecals    = 1 << 6,

        // The graph drives an extended lobe, so the deferred path writes and reads the GBuffer extension for it.
        Extended    = 1 << 7,

        // A two-sided surface keeps the normal its mesh carries when seen from behind, for crowns shaded by painted normals.
        AuthoredNormals = 1 << 8,

        // Stored inverted like NoDecals, for surfaces that show their own rain or snow.
        NoWeather   = 1 << 9,
    };

    ENUM_CLASS_FLAGS(EMaterialGPUFlags);

    // Mirrored by MATERIAL_SHADING_MODEL_SHIFT/MASK in Common.slang.
    constexpr uint32 kMaterialShadingModelShift = 3;
    constexpr uint32 kMaterialShadingModelMask  = 7;

    struct FMaterialUniforms
    {
        FVector4    Vectors[MAX_VECTORS];
        float       Scalars[MAX_SCALARS];
        uint32      Textures[MAX_TEXTURES];
        uint32      Flags;
        float       OpacityClipValue;

        // Collection table slot per binding, resolved in PostLoad; 0 is the reserved zero collection.
        uint32      CollectionIndices[MAX_MATERIAL_COLLECTIONS];
    };

    // The GPU form of a slot, whose parameters sit packed at DataWord in the material data pool.
    struct FMaterialHeaderGPU
    {
        uint32      Flags;
        float       OpacityClipValue;
        uint32      DataWord;
        uint32      Layout;
    };

    static_assert(sizeof(FMaterialHeaderGPU) == 16, "FMaterialHeaderGPU must match FMaterialHeader in Common.slang");
    static_assert(MAX_VECTORS <= MATERIAL_COUNT_MASK && MAX_SCALARS <= MATERIAL_COUNT_MASK && MAX_TEXTURES <= MATERIAL_COUNT_MASK);
    static_assert(MAX_PARAMETER_COLLECTIONS <= MATERIAL_COLLECTION_MASK + 1u);

    // Mirrors FMaterialTable in Common.slang.
    struct FMaterialTableGPU
    {
        RHI::TGPUSpan<FMaterialHeaderGPU>   Headers;
        RHI::TGPUSpan<uint32>               Data;
    };

    // One collection's GPU block, shared by every material that binds it.
    struct FMaterialCollectionUniforms
    {
        FVector4    Vectors[MAX_COLLECTION_VECTORS];
        float       Scalars[MAX_COLLECTION_SCALARS];
    };

    static_assert(sizeof(FMaterialCollectionUniforms) % 16 == 0, "FMaterialCollectionUniforms stride must stay 16-byte aligned");

    constexpr uint32 CollectionScalarFieldOffset(uint32 Index)
    {
        return (uint32)(offsetof(FMaterialCollectionUniforms, Scalars) + Index * sizeof(float));
    }

    constexpr uint32 CollectionVectorFieldOffset(uint32 Index)
    {
        return (uint32)(offsetof(FMaterialCollectionUniforms, Vectors) + Index * sizeof(FVector4));
    }

    // GetMaterialVec4 reaches Vectors with loadAligned<16>, which needs the element stride 16-aligned.
    static_assert(sizeof(FMaterialUniforms) % 16 == 0, "FMaterialUniforms stride must stay 16-byte aligned for loadAligned<16>");
    static_assert(offsetof(FMaterialUniforms, Vectors) % 16 == 0, "FMaterialUniforms::Vectors must stay 16-byte aligned");
    
    // Byte offsets of one parameter's field in the block for targeted uploads; the block is POD so offsetof is exact.
    constexpr uint32 ScalarFieldOffset(uint32 Index)
    {
        return (uint32)(offsetof(FMaterialUniforms, Scalars) + Index * sizeof(float));
    }

    constexpr uint32 VectorFieldOffset(uint32 Index)
    {
        return (uint32)(offsetof(FMaterialUniforms, Vectors) + Index * sizeof(FVector4));
    }

    constexpr uint32 TextureFieldOffset(uint32 Index)
    {
        return (uint32)(offsetof(FMaterialUniforms, Textures) + Index * sizeof(uint32));
    }

    // One bit per switch in a uint64 permutation key, so this is the cap the compiler enforces.
    constexpr uint32 kMaxStaticSwitches = 64;

    // One grass species a terrain material scatters, published by the GrassOutput node so the runtime needs no editor.
    REFLECT()
    struct RUNTIME_API SGrassOutput
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        TStrongObjectPtr<CGrassType> GrassType;

        // Index into STerrainComponent::Layers whose painted weight gates this species.
        PROPERTY(Hidden)
        uint32 LayerIndex = 0;

        // Multiplies the type's own density, so one type can be reused at different coverage per layer.
        PROPERTY(Hidden)
        float DensityScale = 1.0f;
    };

    // A compile-time branch an instance may flip, at the cost of compiling that instance its own shader.
    REFLECT()
    struct RUNTIME_API SMaterialStaticSwitch
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        FName ParameterName;

        PROPERTY(Hidden)
        bool bDefaultValue = true;

        // Assigned by name order, so a graph edit that reorders nodes does not renumber the key.
        PROPERTY(Hidden)
        uint8 BitIndex = 0;
    };

    REFLECT()
    enum class EMaterialParameterType : uint8
    {
        Scalar,
        Vector,
        Texture,
    };

    REFLECT()
    struct RUNTIME_API SMaterialParameter
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        FName ParameterName;

        PROPERTY(Hidden)
        EMaterialParameterType Type;

        PROPERTY(Hidden)
        uint16 Index;

        // Replayed into MaterialUniforms in PostLoad (uniform block isn't serialized).
        PROPERTY(Hidden)
        float ScalarDefault = 0.0f;

        PROPERTY(Hidden)
        FVector4 VectorDefault = FVector4(0.0f);
    };
}
