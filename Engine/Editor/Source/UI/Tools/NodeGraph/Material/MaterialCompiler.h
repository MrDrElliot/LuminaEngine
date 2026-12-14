#pragma once
#include "MaterialInput.h"
#include "UI/Tools/NodeGraph/EdGraphNode.h"
#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Containers/HashTable.h"
#include "Containers/Vector.h"
#include "Containers/String.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Renderer/CustomPrimitiveData.h"
#include "Renderer/MaterialTypes.h"
#include "MaterialSampleColorSpace.h"

namespace Lumina
{
    class CMaterialExpression_CustomPrimitiveData;
    class CMaterialParameterCollection;
    class CTexture;
    class CTextureAtlas;
    class CMaterialFunction;
    class FMaterialNodePin;
    class CMaterialGraphNode;
    class CMaterialInput;
    class CMaterialOutput;
    struct FMaterialFormula;
    struct FMaterialUniforms;
    struct SMaterialParameter;
    struct SKeyedCurve;
}


namespace Lumina
{
    // Which codegen chunk is being emitted into, distinct from the runtime EMaterialShaderStage in Material.h.
    enum class EMaterialCompileStage : uint8
    {
        Pixel,
        Vertex,
    };

    class EDITOR_API FMaterialCompiler
    {
    public:

        struct FScalarParam
        {
            uint16 Index;
            float Value;
        };

        struct FVectorParam
        {
            uint16 Index;
            FVector4 Value;
        };

        struct FTextureParam
        {
            uint16 Index;
            TStrongObjectPtr<CTexture> Texture;
        };

        struct FNodeOutputInfo
        {
            EMaterialInputType Type;
            EComponentMask Mask;
            FString NodeName;
        };

        // Whether a value's derivative is known analytically, since deferred quads can straddle triangles and implicit ddx/ddy are garbage there.
        enum class EDerivState : uint8
        {
            Zero,       // constant / parameter / uniform -- derivative is identically zero, emit nothing
            Valid,      // <Value>_DDX / <Value>_DDY exist and are exact
            Unknown,    // not derivable (noise, arbitrary funcs) -- consumers fall back to UV0's gradient
        };

        struct FInputValue
        {
            FString             Value;
            EMaterialInputType  Type;
            EComponentMask      Mask;
            int32               ComponentCount;
            // A literal default has no producing node, so its derivative is Zero rather than Unknown.
            EDerivState         Deriv = EDerivState::Zero;
            FString             DDX;
            FString             DDY;
        };

        // What a producing node published about its own derivative.
        struct FDerivInfo
        {
            EDerivState State = EDerivState::Unknown;
            FString     DDX;
            FString     DDY;
        };

        // Cost metrics computed on demand by GetStats from the generated chunks.
        struct FShaderStats
        {
            uint32 PixelInstructions     = 0;   // newline-terminated lines in the pixel chunks
            uint32 VertexInstructions    = 0;   // newline-terminated lines in the vertex chunks
            uint32 TextureSamples        = 0;   // count of ".Sample(" call sites
            uint32 MathOps               = 0;   // sin/cos/lerp/normalize/dot/...
            uint32 NoiseOps              = 0;   // value/gradient/perlin/voronoi/simple noise + hash*
            uint32 UVGradientFallbacks   = 0;
            uint32 ScalarParameters      = 0;
            uint32 VectorParameters      = 0;
            uint32 TextureParameters     = 0;
            uint32 BoundTextures         = 0;   // includes static (non-parameter) texture binds
            uint32 PixelCharacters       = 0;
            uint32 VertexCharacters      = 0;
            bool   bUsesVertexStage      = false;
            // Weighted sum for comparing materials, not a real GPU cycle count.
            uint32 EstimatedCost         = 0;
        };

    public:
        FMaterialCompiler();

        // Backwards-compatible single-stage path (pixel shader only).
        FString BuildTree(size_t& StartReplacement, size_t& EndReplacement, EMaterialType MaterialType = EMaterialType::PBR) const;

        // Substitutes the pixel and vertex tokens, with a vertex alias preamble so names like WorldPosition and UV0 resolve.
        void BuildShaders(FString& OutPixelShader, FString& OutVertexShader, EMaterialType MaterialType = EMaterialType::PBR) const;

        // Fills a depth or shadow vertex template with the base-pass vertex chunks for WPO materials.
        FString BuildVertexShaderFromTemplate(const FString& TemplateAbsolutePath, EMaterialType MaterialType = EMaterialType::PBR) const;

        // Fills both the vertex graph (WPO reconstruction) and the pixel graph of a deferred template.
        FString BuildDeferredShaderFromTemplate(const FString& TemplateAbsolutePath, EMaterialType MaterialType = EMaterialType::PBR) const;

        // Fills only the pixel graph, as the masked VisBuffer shader does to evaluate Opacity.
        FString BuildPixelShaderFromTemplate(const FString& TemplateAbsolutePath) const;

        // The pixel graph exactly as the pixel templates substitute it.
        FString GetPixelGraphSource() const { return PixelChunks + PixelOutputChunks; }

        // True when the graph fed any chunks into the vertex stage.
        bool UsesVertexStage() const { return !VertexChunks.IsEmpty() || !VertexOutputChunks.IsEmpty(); }

        // Always assigns WorldPositionOffset and emits nothing else without WPO, so such materials share one stage.
        FString BuildVertexStageBody(EMaterialType MaterialType) const;

        // Clears the fetch dedupe map because the two stages emit into separate scopes.
        void SetStage(EMaterialCompileStage InStage) { CurrentStage = InStage; EmittedParamFetches.Reset(); }
        EMaterialCompileStage GetStage() const { return CurrentStage; }
        FString& GetActiveChunk() { return CurrentStage == EMaterialCompileStage::Vertex ? VertexChunks : PixelChunks; }
        const FString& GetActiveChunk() const { return CurrentStage == EMaterialCompileStage::Vertex ? VertexChunks : PixelChunks; }

        // Output-node-direct emission helpers (bypass the stage cursor).
        void AddPixelOutput(const FString& Raw) { PixelOutputChunks.Append(Raw); }
        void AddVertexOutput(const FString& Raw) { VertexOutputChunks.Append(Raw); }

        // Set by the output node when its World Position Offset pin is wired, which tells the renderer whether the mesh keeps its shape.
        void SetWorldPositionOffsetDriven(bool bDriven) { bWorldPositionOffsetDriven = bDriven; }
        bool IsWorldPositionOffsetDriven() const { return bWorldPositionOffsetDriven; }
        void SetExtendedSurfaceDriven(bool bDriven) { bExtendedSurfaceDriven = bDriven; }
        bool IsExtendedSurfaceDriven() const { return bExtendedSurfaceDriven; }

        // Errors at Node and returns false on the vertex stage. Call first in GenerateDefinition.
        bool RequirePixelStage(CMaterialGraphNode* Node, const FString& NodeKindName);

        // UI materials have no geometry, camera or depth. Returns true and errors on Node when unavailable, so the caller emits a default.
        bool RejectInUI(CMaterialGraphNode* Node, const char* NodeName);

        // True (and errors on Node) outside the Particle domain, whose templates alone declare these locals.
        bool RejectOutsideParticle(CMaterialGraphNode* Node, const char* NodeName);

        // Values the permutation under compile assigns to named switches; absent means the node default.
        void SetStaticSwitchOverrides(const THashMap<FName, bool>& InOverrides) { StaticSwitchOverrides = InOverrides; }

        // Pins the slots Params, Textures and Collections already hold, so every permutation reads one layout.
        void SeedManifest(const TVector<SMaterialParameter>& Params, const FMaterialUniforms& Uniforms,
                          const TVector<TStrongObjectPtr<CTexture>>& Textures,
                          const TVector<TStrongObjectPtr<CMaterialParameterCollection>>& Collections);

        // Claims one of the material's collection binding slots, or Constants::kIndexNone past the budget.
        int32 BindParameterCollection(CMaterialParameterCollection* Collection, CEdGraphNode* Node);

        // Emits a read of one collection parameter, or its neutral value when the name is unknown.
        void DefineCollectionScalar(const FString& NodeID, CMaterialParameterCollection* Collection,
                                    const FName& ParamID, CEdGraphNode* Node);
        void DefineCollectionVector(const FString& NodeID, CMaterialParameterCollection* Collection,
                                    const FName& ParamID, CEdGraphNode* Node);

        // The collections this graph bound, in the slot order their shader reads were compiled against.
        void GetBoundCollections(TVector<TStrongObjectPtr<CMaterialParameterCollection>>& Out) const;

        // An unnamed switch resolves without registering, so it stays fixed at the master and has no bit.
        bool ResolveStaticSwitch(const FName& ParamID, bool bDefaultValue, CEdGraphNode* Node);

        // Every named switch the walk reached, ordered by name with BitIndex already assigned.
        void GetStaticSwitches(TVector<SMaterialStaticSwitch>& OutSwitches) const;

        // Node is carried only so an over-budget refusal can focus its error on the asking node.
        void DefineFloatParameter(const FString& NodeID, const FName& ParamID, float Value, CEdGraphNode* Node = nullptr);
        void DefineFloat2Parameter(const FString& NodeID, const FName& ParamID, float Value[2], CEdGraphNode* Node = nullptr);
        void DefineFloat3Parameter(const FString& NodeID, const FName& ParamID, float Value[3], CEdGraphNode* Node = nullptr);
        void DefineFloat4Parameter(const FString& NodeID, const FName& ParamID, float Value[4], CEdGraphNode* Node = nullptr);

        // Constant definitions
        void DefineConstantFloat(const FString& ID, float Value);
        void DefineConstantFloat2(const FString& ID, float Value[2]);
        void DefineConstantFloat3(const FString& ID, float Value[3]);
        void DefineConstantFloat4(const FString& ID, float Value[4]);

        // Data Type operations.
        void BreakFloat2(CMaterialInput* A);
        void BreakFloat3(CMaterialInput* A);
        void BreakFloat4(CMaterialInput* A);

        void MakeFloat2(CMaterialInput* R, CMaterialInput* G);
        void MakeFloat3(CMaterialInput* R, CMaterialInput* G, CMaterialInput* B);
        void MakeFloat4(CMaterialInput* R, CMaterialInput* G, CMaterialInput* B, CMaterialInput* A);

        void Append(CMaterialInput* A, CMaterialInput* B);
        void ComponentMask(CMaterialInput* A);

        // Texture operations
        void DefineTextureSample(const FString& ID);
        void TextureSample(const FString& ID, CTexture* Texture, CMaterialInput* Input, CEdGraphNode* Node = nullptr,
                           FStringView SamplerName = "SAMPLER_LINEAR_WRAP", EMaterialSampleColorSpace ColorSpace = EMaterialSampleColorSpace::FromTexture);
        void TextureSampleParameter(const FString& ID, const FName& ParamID, CTexture* Texture, CMaterialInput* Input,
                                    CEdGraphNode* Node = nullptr, FStringView SamplerName = "SAMPLER_LINEAR_WRAP",
                                    EMaterialSampleColorSpace ColorSpace = EMaterialSampleColorSpace::FromTexture);

        // Converts a sample already written to ID into the color space asked for, given how the texture was cooked.
        void ApplySampleColorSpace(const FString& ID, const CTexture* Texture, EMaterialSampleColorSpace ColorSpace);

        // Samples one sprite of an atlas, mapping UV 0 to 1 across that sprite's rectangle on the sheet.
        void AtlasSpriteSample(const FString& ID, CTextureAtlas* Atlas, const FName& SpriteName, CMaterialInput* Input,
                               CEdGraphNode* Node, FStringView SamplerName);

        // Warns when UVValue has no analytic derivative, so the deferred pass samples it with UV0's gradient.
        void WarnUVGradientFallback(const FInputValue& UVValue, CEdGraphNode* Node);
        
        int32 BindTexture(CTexture* Texture, CEdGraphNode* Node = nullptr);
        int32 BindTextureParameter(const FName& ParamID, CTexture* Texture, CEdGraphNode* Node = nullptr);

        // NumLayers clamps the Slice input at compile time, and 0 skips the clamp.
        void TextureSampleArray(CMaterialGraphNode* Node, int32 TextureIndex, uint32 NumLayers,
                                CMaterialInput* UV, CMaterialInput* Slice);

        // The curve is baked into shader constants, so an edit only takes effect on the next recompile.
        void CurveSample(const FString& ID, const SKeyedCurve& Curve, CMaterialInput* TimeInput);

        // Built-in inputs
        void VertexNormal(const FString& ID, CMaterialGraphNode* Node = nullptr);
        void VertexTangent(const FString& ID, CMaterialGraphNode* Node = nullptr);
        void VertexBitangent(const FString& ID, CMaterialGraphNode* Node = nullptr);
        void VertexColor(const FString& ID, CMaterialGraphNode* Node = nullptr);
        void TexCoords(const FString& ID, uint32 Index, CMaterialInput* Tiling, float UTiling, float VTiling,
                       CMaterialInput* Rotation = nullptr, float RotationDegrees = 0.0f);
        void Panner(CMaterialInput* UV, CMaterialInput* Time, CMaterialInput* Speed);
        void RotateUV(CMaterialInput* UV, CMaterialInput* Center, CMaterialInput* Rotation);
        void TilingAndOffset(CMaterialInput* UV, CMaterialInput* Tiling, CMaterialInput* Offset);
        void FlipBookUV(CMaterialInput* UV, CMaterialInput* NumCols, CMaterialInput* NumRows, CMaterialInput* Time, CMaterialInput* FPS);
        void PolarCoordinates(CMaterialInput* UV, CMaterialInput* Center);
        void TwirlUV(CMaterialInput* UV, CMaterialInput* Center, CMaterialInput* Strength);

        // Emits the height-field march and binds the displaced UV and the sun self-shadow term by ResolvedVar.
        struct FParallaxInputs
        {
            CMaterialInput* UV           = nullptr;
            CMaterialInput* HeightScale  = nullptr;
            CMaterialInput* MinSamples   = nullptr;
            CMaterialInput* MaxSamples   = nullptr;
            CMaterialInput* LODThreshold = nullptr;
            CMaterialInput* ShadowSamples = nullptr;
            CMaterialInput* ShadowSoftness = nullptr;
        };
        void ParallaxOcclusionMapping(CMaterialGraphNode* Node, int32 HeightTextureIndex, const FParallaxInputs& Inputs,
                                      CMaterialOutput* UVOut, CMaterialOutput* ShadowOut, CMaterialOutput* HeightOut);

        // Declares a float4 named ID like TextureSample, and a negative TextureIndex with no wired handle declares only the neutral value.
        struct FTriplanarInputs
        {
            CMaterialInput* TextureHandle = nullptr;
            CMaterialInput* Position  = nullptr;
            CMaterialInput* Normal    = nullptr;
            CMaterialInput* Tiling    = nullptr;
            CMaterialInput* Sharpness = nullptr;
        };
        void TriplanarSample(const FString& ID, CMaterialGraphNode* Node, int32 TextureIndex,
                             const FTriplanarInputs& Inputs, FStringView SamplerName, bool bNormalMap);

        // A runtime virtual texture at a world position, the pixel's own unless Position is wired or bObjectOrigin asks for the instance's pivot.
        void VirtualTextureSample(CMaterialGraphNode* Node, CTexture* Texture, CMaterialInput* Position, bool bObjectOrigin,
                                  CMaterialOutput* RGBAOut, CMaterialOutput* RGBOut, CMaterialOutput* AlphaOut, CMaterialOutput* ValidOut);

        // Mesh distance field.
        void MeshDistanceField(CMaterialGraphNode* Node, CMaterialInput* Position,
                               CMaterialOutput* DistanceOut, CMaterialOutput* GradientOut, CMaterialOutput* ValidOut);

        struct FDistanceFieldOcclusionInputs
        {
            CMaterialInput* Normal    = nullptr;
            CMaterialInput* Radius    = nullptr;
            CMaterialInput* ConeAngle = nullptr;
            CMaterialInput* Intensity = nullptr;
        };
        void MeshDistanceFieldOcclusion(CMaterialGraphNode* Node, const FDistanceFieldOcclusionInputs& Inputs,
                                        int32 StepCount, CMaterialOutput* OcclusionOut);

        void MeshDistanceFieldThickness(CMaterialGraphNode* Node, CMaterialInput* Normal, CMaterialInput* MaxDistance,
                                        int32 StepCount, CMaterialOutput* ThicknessOut, CMaterialOutput* NormalizedOut);

        // Vertex-stage only. Octaves is baked into the call so the fBm loop unrolls.
        struct FWindInputs
        {
            CMaterialInput* Position   = nullptr;
            CMaterialInput* Direction  = nullptr;
            CMaterialInput* Strength   = nullptr;
            CMaterialInput* Speed      = nullptr;
            CMaterialInput* Frequency  = nullptr;
            CMaterialInput* Lacunarity = nullptr;
            CMaterialInput* Gain       = nullptr;
            CMaterialInput* Mask       = nullptr;
            CMaterialInput* Phase      = nullptr;
            CMaterialInput* Gustiness  = nullptr;
            CMaterialInput* FadeStart  = nullptr;
            CMaterialInput* FadeEnd    = nullptr;
        };
        // GlobalWindReference above zero follows the weather's wind, bending by Strength at that many meters per second.
        void WindAnimation(CMaterialGraphNode* Node, const FWindInputs& Inputs, int32 Octaves, bool bLODGate, float GlobalWindReference,
                           CMaterialOutput* OffsetOut, CMaterialOutput* WeightOut, CMaterialOutput* NoiseOut);
        void GlobalWind(CMaterialGraphNode* Node, CMaterialInput* Position, CMaterialOutput* DirectionOut, CMaterialOutput* SpeedOut,
                        CMaterialOutput* GustOut, CMaterialOutput* ShelterOut, CMaterialOutput* VelocityOut);
        void MetallicFlakes(CMaterialGraphNode* Node, CMaterialInput* Position, CMaterialInput* Size, CMaterialInput* Tilt,
                            CMaterialOutput* NormalOut, CMaterialOutput* GlintOut, CMaterialOutput* VisibilityOut);

        // Every stage declares both names, so the vertex lane returns the same value for either flag.
        void WorldPos(const FString& ID, bool bCameraRelative, bool bExcludeOffsets, CMaterialGraphNode* Node = nullptr);
        void CameraPos(const FString& ID, CMaterialGraphNode* Node = nullptr);
        void ObjectScale(const FString& ID, CMaterialGraphNode* Node = nullptr);
        void ObjectPosition(const FString& ID, CMaterialGraphNode* Node = nullptr);

        // Binds four outputs by ResolvedVar; a lane with no mesh instance gets a unit box at the origin.
        void LocalBounds(CMaterialGraphNode* Node, CMaterialOutput* HalfExtentsOut, CMaterialOutput* FullExtentsOut,
                         CMaterialOutput* MinOut, CMaterialOutput* MaxOut);

        // Local needs the instance transform, so outside a Surface (PBR) material the position passes through.
        void TransformPosition(const FString& ID, CMaterialGraphNode* Node, CMaterialInput* Position,
                               EMaterialCoordinateSpace SourceSpace, EMaterialCoordinateSpace DestinationSpace);
        void EntityID(const FString& ID);
        void Time(const FString& ID);
        void ScreenPosition(const FString& ID, bool bRaw);
        void ViewDirection(const FString& ID, CMaterialGraphNode* Node = nullptr);
        void ReflectionVector(const FString& ID, CMaterialGraphNode* Node = nullptr);
        void FragmentDepth(const FString& ID, bool bLinear, CMaterialGraphNode* Node = nullptr);
        void ViewportSize(const FString& ID);
        void AspectRatio(const FString& ID);
        void SceneColor(const FString& ID, CMaterialInput* UV);
        void SceneDepth(const FString& ID, CMaterialInput* UV, bool bLinear);
        void SceneHDRColor(const FString& ID, CMaterialInput* UV);
        void CustomDepth(const FString& ID, CMaterialInput* UV, bool bLinear);
        void CustomStencil(const FString& ID, CMaterialInput* UV);
        void NumericConstant(const FString& ID, float Value);
        void CustomPrimitiveData(CMaterialExpression_CustomPrimitiveData* Node, ECustomPrimitiveDataType Type);

        // Math operations - binary
        void Multiply(CMaterialInput* A, CMaterialInput* B);
        void Divide(CMaterialInput* A, CMaterialInput* B);
        void Add(CMaterialInput* A, CMaterialInput* B);
        void Subtract(CMaterialInput* A, CMaterialInput* B);
        void Power(CMaterialInput* A, CMaterialInput* B);
        void Mod(CMaterialInput* A, CMaterialInput* B);
        void Min(CMaterialInput* A, CMaterialInput* B);
        void Max(CMaterialInput* A, CMaterialInput* B);
        void Step(CMaterialInput* A, CMaterialInput* B);
        void Atan2Op(CMaterialInput* Y, CMaterialInput* X);

        // Math operations - unary
        void Sin(CMaterialInput* A);
        void Cos(CMaterialInput* A);
        void Tan(CMaterialInput* A);
        void Asin(CMaterialInput* A);
        void Acos(CMaterialInput* A);
        void Atan(CMaterialInput* A);
        void Sinh(CMaterialInput* A);
        void Cosh(CMaterialInput* A);
        void Tanh(CMaterialInput* A);
        void Sqrt(CMaterialInput* A);
        void Rsqrt(CMaterialInput* A);
        void Log(CMaterialInput* A);
        void Log2(CMaterialInput* A);
        void Log10(CMaterialInput* A);
        void Exp(CMaterialInput* A);
        void Exp2(CMaterialInput* A);
        void Sign(CMaterialInput* A);
        void OneMinus(CMaterialInput* A);
        void Reciprocal(CMaterialInput* A);
        void Round(CMaterialInput* A);
        void Truncate(CMaterialInput* A);
        void Negate(CMaterialInput* A);
        void Square(CMaterialInput* A);
        void DegreesToRadians(CMaterialInput* A);
        void RadiansToDegrees(CMaterialInput* A);
        void Fract(CMaterialInput* A);
        void Floor(CMaterialInput* A);
        void Ceil(CMaterialInput* A);
        void Abs(CMaterialInput* A);
        void Saturate(CMaterialInput* A);

        // Math operations - ternary
        void Lerp(CMaterialInput* A, CMaterialInput* B, CMaterialInput* C);
        void Clamp(CMaterialInput* A, CMaterialInput* B, CMaterialInput* C);
        void SmoothStep(CMaterialInput* A, CMaterialInput* B, CMaterialInput* C);
        void Remap(CMaterialInput* X, CMaterialInput* InMin, CMaterialInput* InMax, CMaterialInput* OutMin, CMaterialInput* OutMax);

        // Vector operations
        void Normalize(CMaterialInput* A);
        void Distance(CMaterialInput* A, CMaterialInput* B);
        void Length(CMaterialInput* A);
        void Dot(CMaterialInput* A, CMaterialInput* B);
        void Cross(CMaterialInput* A, CMaterialInput* B);
        void Reflect(CMaterialInput* I, CMaterialInput* N);
        void Refract(CMaterialInput* I, CMaterialInput* N, CMaterialInput* Eta);
        void RotateAboutAxis(CMaterialInput* Position, CMaterialInput* Axis, CMaterialInput* Angle, CMaterialInput* Pivot);

        // Color operations
        void Desaturate(CMaterialInput* Color, CMaterialInput* Amount);
        void Luminance(CMaterialInput* Color);
        void RGBToHSV(CMaterialInput* RGB);
        void HSVToRGB(CMaterialInput* HSV);
        void Posterize(CMaterialInput* Color, CMaterialInput* Steps);
        void GammaCorrection(CMaterialInput* Color, CMaterialInput* Gamma);
        void Contrast(CMaterialInput* Color, CMaterialInput* Amount);
        void Brightness(CMaterialInput* Color, CMaterialInput* Amount);
        void Tint(CMaterialInput* Color, CMaterialInput* TintColor, CMaterialInput* Amount);
        void LinearToSRGB(CMaterialInput* Color);
        void SRGBToLinear(CMaterialInput* Color);

        // Noise / procedural
        void Hash11(CMaterialInput* X);
        void Hash21(CMaterialInput* UV);
        void Hash22(CMaterialInput* UV);
        void Hash33(CMaterialInput* P);
        void ValueNoise(CMaterialInput* UV);
        void GradientNoise(CMaterialInput* UV);
        void PerlinNoise(CMaterialInput* UV);
        void VoronoiNoise(CMaterialInput* UV);
        void SimpleNoise(CMaterialInput* UV);
        void Checkerboard(CMaterialInput* UV);

        // Conditional / comparison
        void If(CMaterialInput* X, CMaterialInput* Y, CMaterialInput* GreaterThan, CMaterialInput* EqualTo, CMaterialInput* LessThan, float Threshold);
        void Compare(const FString& Op, CMaterialInput* A, CMaterialInput* B);

        // Values holds each input's unwired value by pin index.
        void EmitFormula(CMaterialGraphNode* Node, const FMaterialFormula& Formula, const TVector<float>& Values);

        // Advanced shading helpers
        void Fresnel(CMaterialInput* Exponent, CMaterialInput* BaseReflect, CMaterialInput* Normal);
        void DepthFade(CMaterialInput* FadeDistance);
        void NormalFromHeight(CMaterialInput* Height, CMaterialInput* Strength);
        void DeriveNormalZ(CMaterialInput* InputXY);
        void BlendNormals(CMaterialInput* A, CMaterialInput* B);

        // Particle-only inputs (emit an error outside the Particle domain so the graph reports it).
        void ParticleColor(const FString& ID, CMaterialGraphNode* Node);
        void ParticlePosition(const FString& ID, CMaterialGraphNode* Node);
        void ParticleVelocity(const FString& ID, CMaterialGraphNode* Node);
        void ParticleDirection(const FString& ID, CMaterialGraphNode* Node);
        void ParticleSpeed(const FString& ID, CMaterialGraphNode* Node);
        void ParticleSize(const FString& ID, CMaterialGraphNode* Node);
        void ParticleRelativeTime(const FString& ID, CMaterialGraphNode* Node);
        void ParticleRandom(const FString& ID, CMaterialGraphNode* Node);

        // Terrain-only helpers (emit an error on non-terrain materials so the graph reports it).
        void TerrainLayerWeight(const FString& ID, uint32 LayerIndex, CMaterialGraphNode* Node);
        void TerrainLayerWeights(const FString& ID, CMaterialGraphNode* Node);
        void TerrainLayerBlend(CMaterialInput* const (&Layers)[8]);

        void SetMaterialType(EMaterialType InType) { CurrentMaterialType = InType; }
        EMaterialType GetMaterialType() const { return CurrentMaterialType; }

        // Masked materials run the pixel graph a second time in the VisBuffer pre-pass, so expensive nodes cost twice.
        void SetMasked(bool bInMasked) { bMasked = bInMasked; }
        bool IsMasked() const { return bMasked; }

        void NewLine();
        void AddRaw(const FString& Raw);

        void GetBoundTextures(TVector<TStrongObjectPtr<CTexture>>& Images);

        /** Export the dynamic parameter manifest discovered during compile and seed default values into the uniform block. */
        void GetParameters(TVector<SMaterialParameter>& OutParams, FMaterialUniforms& OutUniforms) const;

        // Call after CompileGraph so the chunks are populated.
        FShaderStats GetStats() const;

        // Compiles only what feeds Pin, shown as unlit emissive, in place of the material itself.
        void SetPreviewOutput(CMaterialOutput* Pin) { PreviewOutput = Pin; }
        CMaterialOutput* GetPreviewOutput() const { return PreviewOutput; }

        // The same weighting GetStats uses, for any slice of generated code such as one node's share.
        static uint32 EstimateCost(const FString& PixelCode, const FString& VertexCode);

        FORCEINLINE bool HasErrors() const { return !Errors.IsEmpty(); }
        FORCEINLINE void AddError(const EdNodeGraph::FError& Error) { Errors.Add(Error); }
        FORCEINLINE const TVector<EdNodeGraph::FError>& GetErrors() const { return Errors; }

        // True when an error already names Node, so a vaguer follow-up error can stand down.
        NODISCARD bool HasErrorForNode(const CEdGraphNode* Node) const;

        // Moves diagnostics raised since the given counts from nodes outside CallNode's graph onto CallNode.
        void RetargetDiagnosticsToCallNode(int32 FirstError, int32 FirstWarning, CEdGraphNode* CallNode, const FString& FunctionName);

        // Kept apart from Errors because HasErrors decides whether the compile succeeded.
        FORCEINLINE void AddWarning(const EdNodeGraph::FError& Warning) { Warnings.Add(Warning); }
        FORCEINLINE const TVector<EdNodeGraph::FError>& GetWarnings() const { return Warnings; }

        FInputValue GetTypedInputValue(CMaterialInput* Input, float DefaultValue = 0.0f);
        FInputValue GetTypedInputValue(CMaterialInput* Input, const FString& DefaultValueStr);

        bool RequirePostProcess(const FString& ID, CMaterialInput* UV, const char* NodeName, const char* Type, const char* Fallback);
        // The connected UV's xy, or the screen UV when nothing is connected.
        FString ScreenUV(CMaterialInput* UV);

        // An unconnected input falling back to a varying alias such as UV0 takes the gradient pair its pixel template declares, not a literal's zero.
        void ApplyFallbackAliasDeriv(FInputValue& Value) const;

        // Aliases the first variable already holding FetchExpr in this stage, since parameters are invariant and a repeat fetch is redundant load traffic.
        void EmitDedupedParamFetch(const FString& TypeStr, const FString& NodeID, const FString& FetchExpr);

        // Call after the value chunk. ComponentCount must match the value's width, and Valid is downgraded to Unknown in the vertex stage.
        void RegisterDeriv(const FString& ID, EDerivState State,
                           const FString& DdxExpr = FString(), const FString& DdyExpr = FString(),
                           int32 ComponentCount = 2);

        // The affine UV case (TexCoords, Panner), where Unknown propagates unchanged.
        void RegisterScaledDeriv(const FString& ID, const FInputValue& Source, const FString& ScaleExpr);

        // dA times Factor, an expression of the input; an empty Factor passes the gradient through.
        void RegisterChainDeriv(const FString& ID, const FInputValue& A, const FString& Factor);

        // Records ID_DDX and ID_DDY as companions the caller has already declared and filled.
        void RegisterExternalDeriv(const FString& ID, EDerivState State);

        // A value's companion with its mask, or a zero of TypeStr when it has none.
        static FString DerivOrZero(const FInputValue& V, bool bDdx, const FString& TypeStr);

        // One scalar companion per component of a MakeFloatN.
        void RegisterComposedDeriv(const FString& ID, std::initializer_list<const FInputValue*> Components);

        void RegisterBinaryFuncDeriv(const FString& ID, const FString& Func, const FInputValue& A, const FString& AExpr,
                                     const FInputValue& B, const FString& BExpr, EMaterialInputType ResultType);

        // Falls back to UV0's gradient unless Valid. Only legal in a lane with gradients, see LaneSamplesWithGradients.
        void GetUVGradients(const FInputValue& UV, FString& OutDdx, FString& OutDdy) const;

        // The vertex lane has no screen-space footprint and implicit-LOD Sample is illegal there, so it takes an explicit LOD 0.
        bool LaneSamplesWithGradients() const { return CurrentStage != EMaterialCompileStage::Vertex; }

        // Only UV-shaped values (2 components or fewer) carry a derivative, since wider ones cannot feed a texture coordinate.
        void RegisterBinaryDeriv(const FString& ID, const FString& Op,
                                 const FInputValue& A, const FString& AExpr,
                                 const FInputValue& B, const FString& BExpr,
                                 EMaterialInputType ResultType);

        // Reroutes emit no variable, so anything reading a connected pin's node must resolve through this. Nullptr means no connection.
        static CMaterialOutput* ResolveThroughReroutes(CMaterialOutput* OutputPin);

        static int32 GetComponentCount(EComponentMask Mask);
        static int32 GetComponentCount(EMaterialInputType Type);

        // Public so the material-function call node can declare its argument and result locals.
        static FString GetHLSLTypeName(EMaterialInputType Type);

        // The value's expression with its mask applied, truncated or zero-padded to Width components.
        static FString ValueAsWidth(const FInputValue& Value, int32 Width);

        // Per-call prefixes compose with the current one so repeated and nested inlined calls never collide.
        void PushInlinePrefix(const FString& Prefix) { InlinePrefixStack.Add(Prefix); }
        void PopInlinePrefix() { if (!InlinePrefixStack.IsEmpty()) { InlinePrefixStack.Pop(); } }
        const FString& GetCurrentInlinePrefix() const;

        // Returns false on a self-call. Pair a true result with EndInlineFunction.
        bool BeginInlineFunction(CMaterialFunction* Function);
        void EndInlineFunction(CMaterialFunction* Function);

    private:

        // False after declaring ID as the neutral value and reporting why the texture cannot be sampled.
        bool CheckSampledTexture(const FString& ID, CTexture* Texture, CEdGraphNode* Node);

        void SampleTexture2D(const FString& ID, CTexture* Texture, const FInputValue& UVValue, CEdGraphNode* Node, FStringView SamplerName,
                             EMaterialSampleColorSpace ColorSpace = EMaterialSampleColorSpace::FromTexture);

        EMaterialInputType DetermineResultType(EMaterialInputType A, EMaterialInputType B, bool IsComponentWise = true);

        NODISCARD EMaterialInputType EmitBinaryOp(const FString& Op, CMaterialInput* A, CMaterialInput* B, float DefaultA, float DefaultB, bool IsComponentWise = true);

        // Generic helpers used by most node operations to keep call sites tiny.
        EMaterialInputType EmitUnaryFunc(const FString& Func, CMaterialInput* A, float DefaultA);
        EMaterialInputType EmitBinaryFunc(const FString& Func, CMaterialInput* A, CMaterialInput* B, float DefaultA, float DefaultB);
        EMaterialInputType EmitTernaryFunc(const FString& Func, CMaterialInput* A, CMaterialInput* B, CMaterialInput* C, float DA, float DB, float DC);

        // Sets the owning node's output type so downstream nodes see the right width/swizzle.
        void SetOwningOutputType(CMaterialInput* AnyInputOnNode, EMaterialInputType Type);

        // The vertex and pixel lanes reach the instance differently.
        FString EmitInstanceModelMatrix(const FString& ID);

        // Binds the primitive's header to a local and returns its name; slot 0 is the readable null header.
        FString EmitInstanceMeshletHeader(const FString& ID);

        // False once Used reaches Capacity, having errored; the block is fixed-size, so nothing clamps.
        bool ClaimUniformSlot(uint32 Used, uint32 Capacity, FStringView SlotKind, const FName& Subject, CEdGraphNode* Node);

    private:

        // Per-stage graph body chunks, selected by CurrentStage.
        FString PixelChunks;
        FString VertexChunks;

        // Output-node assignments, kept separate so they always land at the end of the block.
        FString PixelOutputChunks;
        FString VertexOutputChunks;

        EMaterialCompileStage CurrentStage = EMaterialCompileStage::Pixel;
        CMaterialOutput* PreviewOutput = nullptr;
        bool bMasked = false;
        bool bWorldPositionOffsetDriven = false;
        bool bExtendedSurfaceDriven = false;

        TVector<TStrongObjectPtr<CTexture>> BoundImages;

        // Parallel-indexed with FMaterialUniforms::CollectionIndices, so position here is the shader slot.
        TVector<TStrongObjectPtr<CMaterialParameterCollection>> BoundCollections;
        TVector<EdNodeGraph::FError> Errors;
        TVector<EdNodeGraph::FError> Warnings;   // non-fatal; see AddWarning

        // Insertion-ordered; GetStaticSwitches sorts by name so the key survives a node reorder.
        TVector<SMaterialStaticSwitch> StaticSwitches;
        THashMap<FName, bool>          StaticSwitchOverrides;

        THashMap<FName, FScalarParam>  ScalarParameters;
        THashMap<FName, FVectorParam>  VectorParameters;
        THashMap<FName, FTextureParam> TextureParameters;

        // Keyed by the producing node's full name, and absent means Unknown so consumers fall back to UV0's gradient.
        THashMap<FString, FDerivInfo> DerivByVar;

        // Counted by GetUVGradients (const, hence mutable) and surfaced as FShaderStats::UVGradientFallbacks.
        mutable uint32 UVGradientFallbackCount = 0;

        // Fetches already emitted in the current stage, keyed by expression. Cleared in SetStage because the stages are separate scopes.
        THashMap<FString, FString> EmittedParamFetches;

        uint16 NumScalarParams = 0;
        uint16 NumVectorParams = 0;
        uint16 NumTextureParams = 0;

        EMaterialType CurrentMaterialType = EMaterialType::PBR;

        // Active material-function inlining state (see PushInlinePrefix / BeginInlineFunction).
        TVector<FString>            InlinePrefixStack;
        TVector<CMaterialFunction*> InlineFunctionStack;
    };
}
