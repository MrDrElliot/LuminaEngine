#include <cstring>
#include <iterator>
#include "MaterialCompiler.h"
#include "Assets/AssetTypes/Material/MaterialParameterCollection.h"

#include "Assets/AssetTypes/Curve/CurveAsset.h"
#include "Assets/AssetTypes/Textures/Texture.h"
#include "Assets/AssetTypes/Textures/TextureAtlas.h"
#include "Nodes/MaterialNodes.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/FileHelper.h"
#include "UI/Tools/NodeGraph/EdGraphNode.h"
#include "UI/Tools/NodeGraph/EdNode_Reroute.h"
#include "Log/Log.h"
#include "Containers/StringFormat.h"

namespace Lumina
{
	// The one translation unit seeing both definitions, so a reorder gets caught here.
	static_assert((uint8)EMaterialValueType::Float         == MaterialValueOrdinal::Float);
	static_assert((uint8)EMaterialValueType::Float2        == MaterialValueOrdinal::Float2);
	static_assert((uint8)EMaterialValueType::Float3        == MaterialValueOrdinal::Float3);
	static_assert((uint8)EMaterialValueType::Float4        == MaterialValueOrdinal::Float4);
	static_assert((uint8)EMaterialValueType::TextureHandle == MaterialValueOrdinal::TextureHandle);

	namespace
	{
		// A graph sees true world positions, and the engine's own helpers take render-space ones.
		constexpr const char* kAbsoluteWorldPosition = "RenderToWorld(WorldPosition)";

		FString RenderPositionArg(const CMaterialInput* Input, const FString& Wired)
		{
			return Input->HasConnection() ? "WorldToRender(" + Wired + ")" : FString("WorldPosition");
		}
	}

	FMaterialCompiler::FMaterialCompiler()
	{
		PixelChunks.Reserve(2000);
		VertexChunks.Reserve(512);
		PixelOutputChunks.Reserve(512);
		VertexOutputChunks.Reserve(128);
	}

	// Pixel-only references stub to neutral values, which WPO-sourced nodes never reach.
	static const char* GVertexStageAliasPreamble =
		"\t// Material graph variable aliases (vertex stage).\n"
		"\tfloat3 WorldPosition = WorldPos.xyz;\n"
		// The vertex lane runs before WPO exists, so the two positions are the same value here.
		"\tfloat3 WorldPositionExcludingOffsets = WorldPos.xyz;\n"
		"\tfloat3 WorldNormal   = NormalWS;\n"
		// The same name and float4 shape the pixel templates declare, so a node emits identical code.
		"\tfloat4 WorldTangent  = float4(TangentWS, TangentSignWS);\n"
		"\tfloat2 UV0           = VertexData.UV;\n"
		"\tfloat2 UV1           = VertexData.UV1;\n"
		"\tfloat4 VertexColor   = VertexData.Color;\n"
		"\tuint   MaterialIndex = Inst.MaterialIndex;\n"
		"\tuint   EntityID      = Inst.EntityID;\n"
		"\tfloat3 ViewPosition  = float3(0.0);\n";

	// The terrain templates place vertices from the heightmap without the mesh structs, and matching alias names keep node code reusable.
	static const char* GVertexStageAliasPreambleTerrain =
		"\t// Material graph variable aliases (vertex stage, terrain).\n"
		"\tfloat3 WorldPosition = WorldPos;\n"
		"\tfloat3 WorldPositionExcludingOffsets = WorldPos;\n"
		"\tfloat3 WorldNormal   = NormalWS;\n"
		// Terrain UV is the world XZ plane, so world +X is the U direction on flat ground.
		"\tfloat4 WorldTangent  = float4(1.0, 0.0, 0.0, 1.0);\n"
		"\tfloat2 UV0           = HeightUV;\n"
		"\tfloat2 UV1           = HeightUV;\n"
		"\tfloat4 VertexColor   = float4(1.0, 1.0, 1.0, 1.0);\n"
		"\tuint   MaterialIndex = TerrainParams.MaterialIndex;\n"
		"\tuint   EntityID      = TerrainParams.EntityID;\n"
		"\tfloat3 ViewPosition  = float3(0.0);\n";

	// The particle sprite template declares the alias names itself, having just placed the quad corner.
	static const char* VertexStageAliasPreamble(EMaterialType MaterialType)
	{
		switch (MaterialType)
		{
		case EMaterialType::Terrain:  return GVertexStageAliasPreambleTerrain;
		case EMaterialType::Particle: return "";
		default:                      return GVertexStageAliasPreamble;
		}
	}

	// Substitute a single token; logs and returns false if the token is missing.
	static bool SubstituteToken(FString& Source, const char* Token, const FString& Replacement)
	{
		const size_t TokenLen = strlen(Token);
		int32 Pos = Source.Find(Token);
		if (Pos == Constants::kIndexNone)
		{
			LOG_ERROR("Missing [{}] in base shader!", Token);
			return false;
		}

		// Every occurrence, because a template may evaluate the same graph twice at different times.
		while (Pos != Constants::kIndexNone)
		{
			Source.RemoveAt(Pos, IntCastChecked<int32>(TokenLen)).InsertAt(Pos, Replacement);
			Pos = Source.Find(Token, Pos + Replacement.Len());
		}
		return true;
	}

	FString FMaterialCompiler::BuildTree(size_t& StartReplacement, size_t& EndReplacement, EMaterialType MaterialType) const
	{
		const FString BasePath = Paths::GetEngineResourceDirectory() + "/Shaders/MaterialShader/";
		const FString FragmentPath = (MaterialType == EMaterialType::Terrain)
			? BasePath + "TerrainDeferredMaterial.slang"
			: BasePath + "BasePixelPass.slang";

		FString LoadedString;
		if (!FileHelper::LoadFileIntoString(LoadedString, FragmentPath))
		{
			LOG_ERROR("Failed to find {}!", FragmentPath);
			return LoadedString;
		}

		const char* Token = "$MATERIAL_INPUTS";
		int32 Pos = LoadedString.Find(Token);

		FString Combined = PixelChunks + PixelOutputChunks;

		if (Pos != Constants::kIndexNone)
		{
			StartReplacement = Pos;
			LoadedString.RemoveAt(Pos, IntCastChecked<int32>(strlen(Token))).InsertAt(Pos, Combined);
			EndReplacement = Pos + Combined.Len();
		}
		else
		{
			LOG_ERROR("Missing [$MATERIAL_INPUTS] in base shader!");
			return LoadedString;
		}

		return LoadedString;
	}

	// The pixel template each domain rasterizes through; the vertex stage is picked separately below.
	static const char* PixelTemplateName(EMaterialType MaterialType)
	{
		switch (MaterialType)
		{
		case EMaterialType::PostProcess: return "PostProcessPixelPass.slang";
		case EMaterialType::UI:          return "UIPixelPass.slang";
		case EMaterialType::Decal:       return "DecalPixelPass.slang";
		case EMaterialType::Terrain:     return "TerrainDeferredMaterial.slang";
		case EMaterialType::Particle:    return "ParticlePixelPass.slang";
		case EMaterialType::LightFunction: return "LightFunctionPixelPass.slang";
		default:                         return "BasePixelPass.slang";
		}
	}

	void FMaterialCompiler::BuildShaders(FString& OutPixelShader, FString& OutVertexShader, EMaterialType MaterialType) const
	{
		const FString BasePath = Paths::GetEngineResourceDirectory() + "/Shaders/MaterialShader/";
		const bool bIsTerrain     = (MaterialType == EMaterialType::Terrain);
		const bool bIsDecal       = (MaterialType == EMaterialType::Decal);
		const bool bIsParticle    = (MaterialType == EMaterialType::Particle);
		const FString PixelPath   = BasePath + PixelTemplateName(MaterialType);

		// The output node declares the pixel input struct, so only the body and assignments are appended.
		OutPixelShader.Reset();
		if (FileHelper::LoadFileIntoString(OutPixelShader, PixelPath))
		{
			SubstituteToken(OutPixelShader, "$MATERIAL_INPUTS", PixelChunks + PixelOutputChunks);
		}
		else
		{
			LOG_ERROR("Failed to find {}!", PixelPath);
		}

		// A fullscreen domain rasters a fixed quad, so there is no vertex graph to substitute.
		if (MaterialDomain::IsFullscreen(MaterialType))
		{
			OutVertexShader.Reset();
			const FString FullscreenQuadPath = Paths::GetEngineResourceDirectory() + "/Shaders/FullscreenQuad.slang";
			if (!FileHelper::LoadFileIntoString(OutVertexShader, FullscreenQuadPath))
			{
				LOG_ERROR("Failed to find {}!", FullscreenQuadPath);
			}
			return;
		}

		// A decal uses a fixed unit-cube vertex stage and projects onto scene depth, so it has no WPO.
		if (bIsDecal)
		{
			OutVertexShader.Reset();
			const FString DecalVertexPath = BasePath + "DecalVertexPass.slang";
			if (!FileHelper::LoadFileIntoString(OutVertexShader, DecalVertexPath))
			{
				LOG_ERROR("Failed to find {}!", DecalVertexPath);
			}
			return;
		}

		// A sprite's corners come from the emitter's particle buffer, and the graph may still displace them.
		if (bIsParticle)
		{
			OutVertexShader = BuildVertexShaderFromTemplate(BasePath + "ParticleVertexPass.slang", MaterialType);
			return;
		}

		// Terrain's geometry stage is its VisBuffer raster, compiled with the meshlet stages.
		if (bIsTerrain)
		{
			OutVertexShader = BuildVertexShaderFromTemplate(BasePath + "TerrainVisBuffer.slang", MaterialType);
		}
	}

	// The stub goes first, so an unconnected WPO pin never reaches an unwritten struct.
	FString FMaterialCompiler::BuildVertexStageBody(EMaterialType MaterialType) const
	{
		static const char* kWPOStub = "\tMaterial.WorldPositionOffset = float3(0.0, 0.0, 0.0);\n";

		if (!UsesVertexStage())
		{
			return FString(kWPOStub);
		}

		return FString(kWPOStub) + VertexStageAliasPreamble(MaterialType) + VertexChunks + VertexOutputChunks;
	}

	FString FMaterialCompiler::BuildVertexShaderFromTemplate(const FString& TemplateAbsolutePath, EMaterialType MaterialType) const
	{
		FString Loaded;
		if (!FileHelper::LoadFileIntoString(Loaded, TemplateAbsolutePath))
		{
			LOG_ERROR("Failed to find {}!", TemplateAbsolutePath);
			return Loaded;
		}

		SubstituteToken(Loaded, "$MATERIAL_VERTEX_INPUTS", BuildVertexStageBody(MaterialType));
		return Loaded;
	}

	FString FMaterialCompiler::BuildDeferredShaderFromTemplate(const FString& TemplateAbsolutePath, EMaterialType MaterialType) const
	{
		FString Loaded;
		if (!FileHelper::LoadFileIntoString(Loaded, TemplateAbsolutePath))
		{
			LOG_ERROR("Failed to find {}!", TemplateAbsolutePath);
			return Loaded;
		}

		// Vertex graph (WPO) for the geometry reconstruction loop.
		SubstituteToken(Loaded, "$MATERIAL_VERTEX_INPUTS", BuildVertexStageBody(MaterialType));

		// Pixel graph (shading). The output node declares FMaterialPixelInputs Material; we append body + assignments.
		SubstituteToken(Loaded, "$MATERIAL_INPUTS", PixelChunks + PixelOutputChunks);
		return Loaded;
	}

	FString FMaterialCompiler::BuildPixelShaderFromTemplate(const FString& TemplateAbsolutePath) const
	{
		FString Loaded;
		if (!FileHelper::LoadFileIntoString(Loaded, TemplateAbsolutePath))
		{
			LOG_ERROR("Failed to find {}!", TemplateAbsolutePath);
			return Loaded;
		}

		// Pixel template declares FMaterialPixelInputs Material above the token; append body + assignments only.
		SubstituteToken(Loaded, "$MATERIAL_INPUTS", PixelChunks + PixelOutputChunks);
		return Loaded;
	}

	static FString GetVectorType(EMaterialInputType Type)
	{
		switch (Type)
		{
			case EMaterialInputType::Float:		return "float";
			case EMaterialInputType::Float2:	return "float2";
			case EMaterialInputType::Float3:	return "float3";
			case EMaterialInputType::Float4:	return "float4";
			case EMaterialInputType::Texture: return "float4";
			// A bindless index rather than a sampled color, the one non-float type the graph can carry.
			case EMaterialInputType::TextureHandle: return "uint";
			case EMaterialInputType::Surface: return "FMaterialPixelInputs";
			default: return "float";
		}
	}

	static FString GetVectorType(int32 ComponentCount)
	{
		return FormulaVectorType(ComponentCount);
	}

	static EComponentMask GetMaskFromComponentCount(int32 Count)
	{
		switch (Count)
		{
			case 1: return EComponentMask::R;
			case 2: return EComponentMask::RG;
			case 3: return EComponentMask::RGB;
			case 4: return EComponentMask::RGBA;
			default: return EComponentMask::None;
		}
	}

	int32 FMaterialCompiler::GetComponentCount(EComponentMask Mask)
	{
		switch (Mask)
		{
			case EComponentMask::None: return 0;
			case EComponentMask::RGBA: return 4;
			case EComponentMask::R: return 1;
			case EComponentMask::G: return 1;
			case EComponentMask::B: return 1;
			case EComponentMask::A: return 1;
			case EComponentMask::RG: return 2;
			case EComponentMask::GB: return 2;
			case EComponentMask::RGB: return 3;
		}

		return 0;
	}

	int32 FMaterialCompiler::GetComponentCount(EMaterialInputType Type)
	{
		switch (Type)
		{
			case EMaterialInputType::Float:		return 1;
			case EMaterialInputType::Float2:	return 2;
			case EMaterialInputType::Float3:	return 3;
			case EMaterialInputType::Float4:	return 4;
			case EMaterialInputType::Texture:	return 4;
			case EMaterialInputType::TextureHandle:	return 1;
			default: return 1;
		}
	}

	FString FMaterialCompiler::GetHLSLTypeName(EMaterialInputType Type)
	{
		return GetVectorType(Type);
	}

	FString FMaterialCompiler::ValueAsWidth(const FInputValue& Value, int32 Width)
	{
		const FString Swizzle = GetSwizzleForMask(Value.Mask);
		const FString Expr    = Value.Value + Swizzle;
		const int32 Count     = Swizzle.IsEmpty() ? Value.ComponentCount : GetComponentCount(Value.Mask);
		if (Count == Width)
		{
			return Expr;
		}
		if (Count > Width)
		{
			return "(" + Expr + ")." + FString("xyzw").Left(Width);
		}
		if (Count <= 1)
		{
			return GetVectorType(Width) + "(" + Expr + ")";
		}
		FString Padded = GetVectorType(Width) + "(" + Expr;
		for (int32 i = Count; i < Width; ++i)
		{
			Padded += ", 0.0";
		}
		return Padded + ")";
	}

	const FString& FMaterialCompiler::GetCurrentInlinePrefix() const
	{
		static const FString Empty;
		return InlinePrefixStack.IsEmpty() ? Empty : InlinePrefixStack.Last();
	}

	bool FMaterialCompiler::BeginInlineFunction(CMaterialFunction* Function)
	{
		for (CMaterialFunction* Active : InlineFunctionStack)
		{
			if (Active == Function)
			{
				return false;
			}
		}
		InlineFunctionStack.Add(Function);
		return true;
	}

	void FMaterialCompiler::EndInlineFunction(CMaterialFunction* Function)
	{
		if (!InlineFunctionStack.IsEmpty())
		{
			InlineFunctionStack.Pop();
		}
	}

	static EMaterialInputType GetTypeFromComponentCount(int32 Count)
	{
		switch (Count)
		{
		case 1: return EMaterialInputType::Float;
		case 2: return EMaterialInputType::Float2;
		case 3: return EMaterialInputType::Float3;
		case 4: return EMaterialInputType::Float4;
		default: return EMaterialInputType::Float;
		}
	}

	FMaterialCompiler::FInputValue FMaterialCompiler::GetTypedInputValue(CMaterialInput* Input, float DefaultValue)
	{
		return GetTypedInputValue(Input, Format("{}", DefaultValue));
	}

	CMaterialOutput* FMaterialCompiler::ResolveThroughReroutes(CMaterialOutput* OutputPin)
	{
		// Cap the walk so a malformed/cyclic graph can't hang the compiler.
		constexpr int MaxHops = 64;
		int Hops = 0;
		while (OutputPin != nullptr && Hops++ < MaxHops)
		{
			CEdGraphNode* Owner = OutputPin->GetOwningNode();
			if (Owner == nullptr || !Owner->IsRerouteNode())
			{
				return OutputPin;
			}

			// A plain reroute chases its own input pin, while a named one chases its declaration's input.
			CEdNodeGraphPin* RerouteInput = Owner->GetRerouteSourcePin();
			if (RerouteInput == nullptr || !RerouteInput->HasConnection())
			{
				return nullptr;
			}

			OutputPin = static_cast<CMaterialOutput*>(RerouteInput->GetConnection(0));
		}
		return nullptr;
	}

	// Width of a default literal such as 0.5 or float3(0.0, 0.0, 1.0), or zero for a named alias it cannot see into.
	static int32 LiteralComponentCount(const FString& Literal)
	{
		for (int32 Width = 2; Width <= 4; ++Width)
		{
			if (Literal.StartsWith(Format("float{}*(", Width)))
			{
				return Width;
			}
		}
		if (Literal.IsEmpty())
		{
			return 0;
		}
		const char First = Literal[0];
		return (First == '-' || First == '.' || (First >= '0' && First <= '9')) ? 1 : 0;
	}

	FMaterialCompiler::FInputValue FMaterialCompiler::GetTypedInputValue(CMaterialInput* Input, const FString& DefaultValueStr)
	{
		FInputValue Result;

		if (Input->HasConnection())
		{
			CMaterialOutput* Conn	= Input->GetConnection<CMaterialOutput>(0);
			Conn					= ResolveThroughReroutes(Conn);

			if (Conn == nullptr)
			{
				FString NodeName		= Input->GetOwningNode()->GetNodeFullName();
				Result.Type				= GetTypeFromComponentCount(GetComponentCount(Input->GetComponentMask()));
				Result.ComponentCount	= GetComponentCount(Input->GetComponentMask());
				Result.Value 			= DefaultValueStr;
				Result.Mask  			= Input->GetComponentMask();
				return Result;
			}

			// A function-call output binds its own emitted local, while everything else uses the node name.
			FString NodeName		= Conn->ResolvedVar.IsEmpty() ? Conn->GetOwningNode()->GetNodeFullName() : Conn->ResolvedVar;

			Result.Type				= Conn->InputType;
			Result.ComponentCount	= GetComponentCount(Result.Type);
			Result.Value 			= NodeName;
			Result.Mask  			= Conn->GetComponentMask();

			// Absent means Unknown, or a node with no rule silently samples the wrong mip.
			auto It = DerivByVar.Find(Result.Value);
			if (It != nullptr)
			{
				Result.Deriv = It->State;
				Result.DDX   = It->DDX;
				Result.DDY   = It->DDY;
			}
			else
			{
				Result.Deriv = EDerivState::Unknown;
			}
		}
		else
		{
			const int32 LiteralWidth = LiteralComponentCount(DefaultValueStr);
			const int32 Count       = LiteralWidth > 0 ? LiteralWidth : GetComponentCount(Input->GetComponentMask());

			Result.Type				= GetTypeFromComponentCount(Count);
			Result.ComponentCount	= Count;
			Result.Value 			= DefaultValueStr;
			Result.Mask  			= LiteralWidth > 0 ? EComponentMask::None : Input->GetComponentMask();
			ApplyFallbackAliasDeriv(Result);
		}

		return Result;
	}

	void FMaterialCompiler::ApplyFallbackAliasDeriv(FInputValue& Value) const
	{
		const FString& Fallback = Value.Value;
		FString Alias;
		if (Fallback == "UV0" || Fallback == "float2(UV0)")
		{
			Alias = "UV0";
		}
		else if (Fallback == kAbsoluteWorldPosition)
		{
			Alias = "WorldPosition";
		}
		else if (Fallback == "WorldPosition" || Fallback == "WorldPositionExcludingOffsets" || Fallback == "VertexColor")
		{
			Alias = Fallback;
		}
		else if (Fallback == "WorldNormal")
		{
			// The deferred pass declares no normal gradient, since its normal is normalized and two-sided-flipped.
			Value.Deriv = EDerivState::Unknown;
			return;
		}

		// The vertex templates declare none of the pairs, and nothing samples with gradients there.
		if (Alias.IsEmpty() || CurrentStage == EMaterialCompileStage::Vertex)
		{
			return;
		}

		Value.Deriv = EDerivState::Valid;
		Value.DDX   = Alias + "_DDX";
		Value.DDY   = Alias + "_DDY";
	}

	void FMaterialCompiler::EmitDedupedParamFetch(const FString& TypeStr, const FString& NodeID, const FString& FetchExpr)
	{
		auto It = EmittedParamFetches.Find(FetchExpr);
		if (It != nullptr)
		{
			// Downstream nodes address it by name, so the variable still has to exist and just aliases.
			GetActiveChunk().Append(TypeStr + " " + NodeID + " = " + (*It) + ";\n");
		}
		else
		{
			GetActiveChunk().Append(TypeStr + " " + NodeID + " = " + FetchExpr + ";\n");
			EmittedParamFetches[FetchExpr] = NodeID;
		}

		// Material parameters are uniform, so a parameter-driven tiling value keeps a valid UV gradient.
		RegisterDeriv(NodeID, EDerivState::Zero);
	}

	void FMaterialCompiler::RegisterExternalDeriv(const FString& ID, EDerivState State)
	{
		FDerivInfo Info;
		Info.State = (State == EDerivState::Valid && CurrentStage == EMaterialCompileStage::Vertex) ? EDerivState::Unknown : State;
		if (Info.State == EDerivState::Valid)
		{
			Info.DDX = ID + "_DDX";
			Info.DDY = ID + "_DDY";
		}
		DerivByVar[ID] = Info;
	}

	void FMaterialCompiler::RegisterDeriv(const FString& ID, EDerivState State,
	                                      const FString& DdxExpr, const FString& DdyExpr,
	                                      int32 ComponentCount)
	{
		FDerivInfo Info;
		Info.State = State;

		// A vertex shader has no quad to differentiate against, so record the state and emit nothing.
		if (Info.State == EDerivState::Valid && CurrentStage == EMaterialCompileStage::Vertex)
		{
			Info.State = EDerivState::Unknown;
		}

		if (Info.State == EDerivState::Valid)
		{
			// Named off the value so a consumer finds them from FInputValue alone, and they dead-strip.
			Info.DDX = ID + "_DDX";
			Info.DDY = ID + "_DDY";

			const FString Type = GetVectorType(Math::Clamp(ComponentCount, 1, 4));
			GetActiveChunk().Append(Type + " " + Info.DDX + " = " + DdxExpr + ";\n");
			GetActiveChunk().Append(Type + " " + Info.DDY + " = " + DdyExpr + ";\n");
		}

		DerivByVar[ID] = Info;
	}

	void FMaterialCompiler::RegisterScaledDeriv(const FString& ID, const FInputValue& Source, const FString& ScaleExpr)
	{
		switch (Source.Deriv)
		{
		case EDerivState::Valid:
		{
			// The companion takes the same mask the value does, or the two describe different channels.
			const FString Mask = GetSwizzleForMask(Source.Mask);
			RegisterDeriv(ID, EDerivState::Valid,
			              Source.DDX + Mask + " * " + ScaleExpr,
			              Source.DDY + Mask + " * " + ScaleExpr,
			              Source.ComponentCount);
			break;
		}

		case EDerivState::Zero:
			// A constant UV scaled by anything is still constant.
			RegisterDeriv(ID, EDerivState::Zero);
			break;

		default:
			RegisterDeriv(ID, EDerivState::Unknown);
			break;
		}
	}

	void FMaterialCompiler::RegisterChainDeriv(const FString& ID, const FInputValue& A, const FString& Factor)
	{
		if (A.Deriv != EDerivState::Valid)
		{
			RegisterDeriv(ID, A.Deriv);
			return;
		}
		const FString Mask = GetSwizzleForMask(A.Mask);
		const FString Scale = Factor.IsEmpty() ? FString() : " * (" + Factor + ")";
		RegisterDeriv(ID, EDerivState::Valid, "(" + A.DDX + Mask + Scale + ")", "(" + A.DDY + Mask + Scale + ")",
		              Math::Clamp(A.ComponentCount, 1, 4));
	}

	FString FMaterialCompiler::DerivOrZero(const FInputValue& V, bool bDdx, const FString& TypeStr)
	{
		return V.Deriv == EDerivState::Valid ? (bDdx ? V.DDX : V.DDY) + GetSwizzleForMask(V.Mask) : TypeStr + "(0.0)";
	}

	void FMaterialCompiler::GetUVGradients(const FInputValue& UV, FString& OutDdx, FString& OutDdy) const
	{
		if (UV.Deriv == EDerivState::Valid)
		{
			// Shaped exactly like the UV expression TextureSample builds from the same FInputValue.
			if (UV.ComponentCount >= 2)
			{
				OutDdx = UV.DDX + ".xy";
				OutDdy = UV.DDY + ".xy";
			}
			else
			{
				OutDdx = "float2(" + UV.DDX + ")";
				OutDdy = "float2(" + UV.DDY + ")";
			}
			return;
		}

		// Zero would mean one texel per pixel, so UV0's gradient is the honest approximation.
		++UVGradientFallbackCount;
		OutDdx = "UV0_DDX";
		OutDdy = "UV0_DDY";
	}

	void FMaterialCompiler::RegisterBinaryDeriv(const FString& ID, const FString& Op,
	                                            const FInputValue& A, const FString& AExpr,
	                                            const FInputValue& B, const FString& BExpr,
	                                            EMaterialInputType ResultType)
	{
		// Shapes must broadcast the way HLSL does, so the companions mirror the value term for term.
		const int32 ResultComponents = GetComponentCount(ResultType);
		const bool bShapeOK = ResultComponents >= 1 && ResultComponents <= 4
		                   && (A.ComponentCount == B.ComponentCount
		                    || A.ComponentCount == 1 || B.ComponentCount == 1);

		if (!bShapeOK || A.Deriv == EDerivState::Unknown || B.Deriv == EDerivState::Unknown)
		{
			RegisterDeriv(ID, EDerivState::Unknown);
			return;
		}

		// The companions hold each operand's FULL width, so mask them identically to the value.
		const FString ADdx = A.DDX + GetSwizzleForMask(A.Mask);
		const FString ADdy = A.DDY + GetSwizzleForMask(A.Mask);
		const FString BDdx = B.DDX + GetSwizzleForMask(B.Mask);
		const FString BDdy = B.DDY + GetSwizzleForMask(B.Mask);

		const bool bAZero = A.Deriv == EDerivState::Zero;
		const bool bBZero = B.Deriv == EDerivState::Zero;

		if (bAZero && bBZero)
		{
			RegisterDeriv(ID, EDerivState::Zero);
			return;
		}

		FString Ddx, Ddy;

		if (Op == "+" || Op == "-")
		{
			// d(A +- B) = dA +- dB. A zero side just drops out (negated for the B side of a subtract).
			if (bAZero)      { Ddx = Op + BDdx;                       Ddy = Op + BDdy; }
			else if (bBZero) { Ddx = ADdx;                            Ddy = ADdy; }
			else             { Ddx = "(" + ADdx + " " + Op + " " + BDdx + ")";
			                   Ddy = "(" + ADdy + " " + Op + " " + BDdy + ")"; }
		}
		else if (Op == "*")
		{
			// Product rule. Scalar operands broadcast against the wider companion on their own.
			if (bBZero)      { Ddx = "(" + ADdx + " * " + BExpr + ")";
			                   Ddy = "(" + ADdy + " * " + BExpr + ")"; }
			else if (bAZero) { Ddx = "(" + AExpr + " * " + BDdx + ")";
			                   Ddy = "(" + AExpr + " * " + BDdy + ")"; }
			else             { Ddx = "(" + ADdx + " * " + BExpr + " + " + AExpr + " * " + BDdx + ")";
			                   Ddy = "(" + ADdy + " * " + BExpr + " + " + AExpr + " * " + BDdy + ")"; }
		}
		else if (Op == "/")
		{
			// Quotient rule; a constant divisor collapses it to a scale.
			if (bBZero)      { Ddx = "(" + ADdx + " / " + BExpr + ")";
			                   Ddy = "(" + ADdy + " / " + BExpr + ")"; }
			else             { Ddx = "((" + ADdx + " * " + BExpr + " - " + AExpr + " * " + BDdx + ") / (" + BExpr + " * " + BExpr + "))";
			                   Ddy = "((" + ADdy + " * " + BExpr + " - " + AExpr + " * " + BDdy + ") / (" + BExpr + " * " + BExpr + "))"; }
		}
		else
		{
			RegisterDeriv(ID, EDerivState::Unknown);
			return;
		}

		RegisterDeriv(ID, EDerivState::Valid, Ddx, Ddy, ResultComponents);
	}

	void FMaterialCompiler::SetOwningOutputType(CMaterialInput* AnyInputOnNode, EMaterialInputType Type)
	{
		if (!AnyInputOnNode)
		{
			return;
		}

		CMaterialExpression* Owner = AnyInputOnNode->GetOwningNode<CMaterialExpression>();
		if (Owner && Owner->Output)
		{
			Owner->Output->SetInputType(Type);
			Owner->Output->SetComponentMask(GetMaskFromComponentCount(GetComponentCount(Type)));
		}
	}

	EMaterialInputType FMaterialCompiler::DetermineResultType(EMaterialInputType A, EMaterialInputType B, bool IsComponentWise)
	{
		int32 CountA = GetComponentCount(A);
		int32 CountB = GetComponentCount(B);

		if (IsComponentWise)
		{
			if (CountA == 1)
			{
				return B;
			}
			if (CountB == 1)
			{
				return A;
			}

			return CountA >= CountB ? A : B;
		}
		else
		{
			return EMaterialInputType::Float;
		}
	}

	EMaterialInputType FMaterialCompiler::EmitBinaryOp(const FString& Op, CMaterialInput* A, CMaterialInput* B, float DefaultA, float DefaultB, bool IsComponentWise)
	{
		FString OwningNode = A->GetOwningNode()->GetNodeFullName();

		FInputValue AValue = GetTypedInputValue(A, DefaultA);
		FInputValue BValue = GetTypedInputValue(B, DefaultB);

		EMaterialInputType ResultType = DetermineResultType(AValue.Type, BValue.Type, IsComponentWise);
		FString ResultTypeStr = GetVectorType(ResultType);

		if (AValue.ComponentCount > 1 && BValue.ComponentCount > 1 && AValue.ComponentCount != BValue.ComponentCount)
		{
			EdNodeGraph::FError Error;
			Error.Node = A->GetOwningNode<CMaterialGraphNode>();
			Error.Name = "Type Mismatch";
			Error.Description = "Cannot perform " + Op + " between " + GetVectorType(AValue.Type) + " and " + GetVectorType(BValue.Type);
			AddError(Error);

			GetActiveChunk().Append("// ERROR: Type mismatch\n");
		}

		FString RMask = GetSwizzleForMask(AValue.Mask);
		FString GMask = GetSwizzleForMask(BValue.Mask);

		GetActiveChunk().Append(ResultTypeStr + " " + OwningNode + " = " + AValue.Value + RMask + " " + Op + " " + BValue.Value + GMask + ";\n");

		RegisterBinaryDeriv(OwningNode, Op, AValue, AValue.Value + RMask, BValue, BValue.Value + GMask, ResultType);

		// Stamp both type and mask; leaving Mask=None causes downstream consumers to see component count 0 and emit a broken float3() wrap for float4 inputs.
		SetOwningOutputType(A, ResultType);
		return ResultType;
	}

	EMaterialInputType FMaterialCompiler::EmitUnaryFunc(const FString& Func, CMaterialInput* A, float DefaultA)
	{
		FString OwningNode = A->GetOwningNode()->GetNodeFullName();
		FInputValue AValue = GetTypedInputValue(A, DefaultA);
		FString TypeStr = GetVectorType(AValue.Type);

		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = " + Func + "(" + AValue.Value + GetSwizzleForMask(AValue.Mask) + ");\n");

		const FString X = "(" + AValue.Value + GetSwizzleForMask(AValue.Mask) + ")";
		const FString Safe = "max(abs(" + X + "), 1e-6)";
		// Piecewise-constant functions have a zero gradient almost everywhere; frac keeps the UV's own, as tiling expects.
		static const THashSet<FString> Flat = { "floor", "ceil", "round", "trunc", "sign" };
		if (Flat.Contains(Func) && AValue.Deriv != EDerivState::Unknown)
		{
			RegisterDeriv(OwningNode, EDerivState::Zero);
		}
		else if (Func == "frac")        { RegisterChainDeriv(OwningNode, AValue, FString()); }
		else if (Func == "sin")         { RegisterChainDeriv(OwningNode, AValue, "cos" + X); }
		else if (Func == "cos")         { RegisterChainDeriv(OwningNode, AValue, "-sin" + X); }
		else if (Func == "tan")         { RegisterChainDeriv(OwningNode, AValue, "1.0 / max(cos" + X + " * cos" + X + ", 1e-6)"); }
		else if (Func == "asin")        { RegisterChainDeriv(OwningNode, AValue, "rsqrt(max(1.0 - " + X + " * " + X + ", 1e-6))"); }
		else if (Func == "acos")        { RegisterChainDeriv(OwningNode, AValue, "-rsqrt(max(1.0 - " + X + " * " + X + ", 1e-6))"); }
		else if (Func == "atan")        { RegisterChainDeriv(OwningNode, AValue, "1.0 / (1.0 + " + X + " * " + X + ")"); }
		else if (Func == "sinh")        { RegisterChainDeriv(OwningNode, AValue, "cosh" + X); }
		else if (Func == "cosh")        { RegisterChainDeriv(OwningNode, AValue, "sinh" + X); }
		else if (Func == "tanh")        { RegisterChainDeriv(OwningNode, AValue, "1.0 - tanh" + X + " * tanh" + X); }
		else if (Func == "sqrt")        { RegisterChainDeriv(OwningNode, AValue, "0.5 * rsqrt(" + Safe + ")"); }
		else if (Func == "rsqrt")       { RegisterChainDeriv(OwningNode, AValue, "-0.5 * rsqrt(" + Safe + ") / " + Safe); }
		else if (Func == "log")         { RegisterChainDeriv(OwningNode, AValue, "1.0 / " + Safe); }
		else if (Func == "log2")        { RegisterChainDeriv(OwningNode, AValue, "1.442695041 / " + Safe); }
		else if (Func == "log10")       { RegisterChainDeriv(OwningNode, AValue, "0.4342944819 / " + Safe); }
		else if (Func == "exp")         { RegisterChainDeriv(OwningNode, AValue, "exp" + X); }
		else if (Func == "exp2")        { RegisterChainDeriv(OwningNode, AValue, "exp2" + X + " * 0.6931471806"); }
		else if (Func == "abs")         { RegisterChainDeriv(OwningNode, AValue, "sign" + X); }
		else if (Func == "saturate")    { RegisterChainDeriv(OwningNode, AValue, "step(0.0, " + X + ") * step(" + X + ", 1.0)"); }
		else
		{
			RegisterDeriv(OwningNode, AValue.Deriv == EDerivState::Zero ? EDerivState::Zero : EDerivState::Unknown);
		}

		SetOwningOutputType(A, AValue.Type);
		return AValue.Type;
	}

	EMaterialInputType FMaterialCompiler::EmitBinaryFunc(const FString& Func, CMaterialInput* A, CMaterialInput* B, float DefaultA, float DefaultB)
	{
		FString OwningNode = A->GetOwningNode()->GetNodeFullName();
		FInputValue AValue = GetTypedInputValue(A, DefaultA);
		FInputValue BValue = GetTypedInputValue(B, DefaultB);

		EMaterialInputType ResultType = DetermineResultType(AValue.Type, BValue.Type, true);
		FString TypeStr = GetVectorType(ResultType);

		if (AValue.ComponentCount > 1 && BValue.ComponentCount > 1 && AValue.ComponentCount != BValue.ComponentCount)
		{
			EdNodeGraph::FError Error;
			Error.Node = A->GetOwningNode<CMaterialGraphNode>();
			Error.Name = "Type Mismatch";
			Error.Description = "Cannot perform " + Func + " between " + GetVectorType(AValue.Type) + " and " + GetVectorType(BValue.Type);
			AddError(Error);
			GetActiveChunk().Append("// ERROR: Type mismatch\n");
		}

		const FString AExpr = "(" + AValue.Value + GetSwizzleForMask(AValue.Mask) + ")";
		const FString BExpr = "(" + BValue.Value + GetSwizzleForMask(BValue.Mask) + ")";
		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = " + Func + "(" + AExpr + ", " + BExpr + ");\n");

		RegisterBinaryFuncDeriv(OwningNode, Func, AValue, AExpr, BValue, BExpr, ResultType);

		SetOwningOutputType(A, ResultType);
		return ResultType;
	}

	void FMaterialCompiler::RegisterBinaryFuncDeriv(const FString& ID, const FString& Func, const FInputValue& A, const FString& AExpr,
	                                                const FInputValue& B, const FString& BExpr, EMaterialInputType ResultType)
	{
		const int32 Components = GetComponentCount(ResultType);
		if (A.Deriv == EDerivState::Unknown || B.Deriv == EDerivState::Unknown || Components < 1 || Components > 4)
		{
			RegisterDeriv(ID, EDerivState::Unknown);
			return;
		}
		if (Func == "step" || (A.Deriv == EDerivState::Zero && B.Deriv == EDerivState::Zero))
		{
			RegisterDeriv(ID, EDerivState::Zero);
			return;
		}

		const FString T = GetVectorType(ResultType);
		auto Pair = [&](auto&& Build)
		{
			RegisterDeriv(ID, EDerivState::Valid, Build(DerivOrZero(A, true, T), DerivOrZero(B, true, T)),
			              Build(DerivOrZero(A, false, T), DerivOrZero(B, false, T)), Components);
		};

		if (Func == "min")
		{
			Pair([&](const FString& DA, const FString& DB) { return "lerp(" + DB + ", " + DA + ", " + T + "(step(" + AExpr + ", " + BExpr + ")))"; });
		}
		else if (Func == "max")
		{
			Pair([&](const FString& DA, const FString& DB) { return "lerp(" + DA + ", " + DB + ", " + T + "(step(" + AExpr + ", " + BExpr + ")))"; });
		}
		else if (Func == "pow")
		{
			const FString SafeA = "max(" + AExpr + ", 1e-6)";
			Pair([&](const FString& DA, const FString& DB)
			{
				return "(pow(" + SafeA + ", " + BExpr + ") * (" + DB + " * log(" + SafeA + ") + " + BExpr + " * " + DA + " / " + SafeA + "))";
			});
		}
		else if (Func == "fmod" && B.Deriv == EDerivState::Zero)
		{
			Pair([&](const FString& DA, const FString&) { return DA; });
		}
		else if (Func == "atan2")
		{
			// atan2(y, x) with A the y operand.
			Pair([&](const FString& DY, const FString& DX)
			{
				return "((" + BExpr + " * " + DY + " - " + AExpr + " * " + DX + ") / max(" + AExpr + " * " + AExpr + " + " + BExpr + " * " + BExpr + ", 1e-6))";
			});
		}
		else
		{
			RegisterDeriv(ID, EDerivState::Unknown);
		}
	}

	EMaterialInputType FMaterialCompiler::EmitTernaryFunc(const FString& Func, CMaterialInput* A, CMaterialInput* B, CMaterialInput* C, float DA, float DB, float DC)
	{
		FString OwningNode = A->GetOwningNode()->GetNodeFullName();
		FInputValue AValue = GetTypedInputValue(A, DA);
		FInputValue BValue = GetTypedInputValue(B, DB);
		FInputValue CValue = GetTypedInputValue(C, DC);

		const FInputValue* Values[3] = { &AValue, &BValue, &CValue };
		int32 Widths[3];
		int32 Narrowest = 4;
		int32 Widest = 1;
		for (int32 I = 0; I < 3; ++I)
		{
			Widths[I] = GetSwizzleForMask(Values[I]->Mask).IsEmpty() ? Values[I]->ComponentCount : GetComponentCount(Values[I]->Mask);
			if (Widths[I] > 1)
			{
				Narrowest = Math::Min(Narrowest, Widths[I]);
				Widest = Math::Max(Widest, Widths[I]);
			}
		}

		const int32 ResultWidth = Widest > 1 ? Narrowest : 1;
		if (Widest > 1 && Narrowest != Widest)
		{
			EdNodeGraph::FError Error;
			Error.Node = A->GetOwningNode<CMaterialGraphNode>();
			Error.Name = "Type Mismatch";
			Error.Description = Func + " got inputs of " + Format("{}", Narrowest) + " and " + Format("{}", Widest)
			                  + " components, so the wider ones were cut to " + Format("{}", Narrowest) + ".";
			// The trimmed call is valid code, so this warns rather than failing the compile.
			AddWarning(Error);
		}

		auto Operand = [&](int32 I)
		{
			const FString Expr = Values[I]->Value + GetSwizzleForMask(Values[I]->Mask);
			return (Widths[I] > ResultWidth) ? "(" + Expr + ")." + FString("xyzw").Mid(0, ResultWidth) : Expr;
		};

		EMaterialInputType ResultType = GetTypeFromComponentCount(ResultWidth);
		FString TypeStr = GetVectorType(ResultType);

		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = " + Func + "(" + Operand(0) + ", " + Operand(1) + ", " + Operand(2) + ");\n");

		auto OperandDeriv = [&](int32 I, bool bDdx)
		{
			const FString D = DerivOrZero(*Values[I], bDdx, GetVectorType(GetTypeFromComponentCount(Math::Max(Widths[I], 1))));
			return (Widths[I] > ResultWidth) ? "(" + D + ")." + FString("xyzw").Mid(0, ResultWidth) : D;
		};

		const bool bAnyUnknown = AValue.Deriv == EDerivState::Unknown || BValue.Deriv == EDerivState::Unknown || CValue.Deriv == EDerivState::Unknown;
		const bool bAllZero    = AValue.Deriv == EDerivState::Zero && BValue.Deriv == EDerivState::Zero && CValue.Deriv == EDerivState::Zero;
		if (bAllZero)
		{
			RegisterDeriv(OwningNode, EDerivState::Zero);
		}
		else if (bAnyUnknown)
		{
			RegisterDeriv(OwningNode, EDerivState::Unknown);
		}
		else if (Func == "lerp")
		{
			// d lerp(a, b, t) = da (1 - t) + db t + (b - a) dt
			auto Build = [&](bool bDdx)
			{
				return "(" + OperandDeriv(0, bDdx) + " * (1.0 - " + Operand(2) + ") + " + OperandDeriv(1, bDdx) + " * " + Operand(2)
				     + " + (" + Operand(1) + " - " + Operand(0) + ") * " + OperandDeriv(2, bDdx) + ")";
			};
			RegisterDeriv(OwningNode, EDerivState::Valid, Build(true), Build(false), ResultWidth);
		}
		else if (Func == "clamp" && BValue.Deriv == EDerivState::Zero && CValue.Deriv == EDerivState::Zero)
		{
			// The value passes through between the bounds and is flat outside them.
			const FString Inside = "step(" + Operand(1) + ", " + Operand(0) + ") * step(" + Operand(0) + ", " + Operand(2) + ")";
			RegisterDeriv(OwningNode, EDerivState::Valid, "(" + OperandDeriv(0, true) + " * " + Inside + ")",
			              "(" + OperandDeriv(0, false) + " * " + Inside + ")", ResultWidth);
		}
		else if (Func == "smoothstep" && AValue.Deriv == EDerivState::Zero && BValue.Deriv == EDerivState::Zero)
		{
			const FString Range = "max(" + Operand(1) + " - " + Operand(0) + ", 1e-6)";
			const FString T = "saturate((" + Operand(2) + " - " + Operand(0) + ") / " + Range + ")";
			const FString Slope = "(6.0 * " + T + " * (1.0 - " + T + ") / " + Range + ")";
			RegisterDeriv(OwningNode, EDerivState::Valid, "(" + OperandDeriv(2, true) + " * " + Slope + ")",
			              "(" + OperandDeriv(2, false) + " * " + Slope + ")", ResultWidth);
		}
		else
		{
			RegisterDeriv(OwningNode, EDerivState::Unknown);
		}

		SetOwningOutputType(A, ResultType);
		return ResultType;
	}

	void FMaterialCompiler::DefineFloatParameter(const FString& NodeID, const FName& ParamID, float Value, CEdGraphNode* Node)
	{
		if (!ScalarParameters.Contains(ParamID))
		{
			if (!ClaimUniformSlot(NumScalarParams, MAX_SCALARS, "scalar", ParamID, Node))
			{
				DefineConstantFloat(NodeID, Value);
				RegisterDeriv(NodeID, EDerivState::Zero);
				return;
			}

			ScalarParameters[ParamID].Index = NumScalarParams++;
			ScalarParameters[ParamID].Value = Value;
		}

		FString IndexString = Format("{}", ScalarParameters[ParamID].Index);
		EmitDedupedParamFetch("float", NodeID, "GetMaterialScalar(MaterialIndex, " + IndexString + ")");
	}

	void FMaterialCompiler::DefineFloat2Parameter(const FString& NodeID, const FName& ParamID, float Value[2], CEdGraphNode* Node)
	{
		if (!VectorParameters.Contains(ParamID))
		{
			if (!ClaimUniformSlot(NumVectorParams, MAX_VECTORS, "vector", ParamID, Node))
			{
				DefineConstantFloat2(NodeID, Value);
				RegisterDeriv(NodeID, EDerivState::Zero);
				return;
			}

			VectorParameters[ParamID].Index = NumVectorParams++;
			VectorParameters[ParamID].Value = FVector4(Value[0], Value[1], 0.0f, 1.0f);
		}

		FString IndexString = Format("{}", VectorParameters[ParamID].Index);
		EmitDedupedParamFetch("float2", NodeID, "GetMaterialVec4(MaterialIndex, " + IndexString + ").xy");
	}

	void FMaterialCompiler::DefineFloat3Parameter(const FString& NodeID, const FName& ParamID, float Value[3], CEdGraphNode* Node)
	{
		if (!VectorParameters.Contains(ParamID))
		{
			if (!ClaimUniformSlot(NumVectorParams, MAX_VECTORS, "vector", ParamID, Node))
			{
				DefineConstantFloat3(NodeID, Value);
				RegisterDeriv(NodeID, EDerivState::Zero);
				return;
			}

			VectorParameters[ParamID].Index = NumVectorParams++;
			VectorParameters[ParamID].Value = FVector4(Value[0], Value[1], Value[2], 1.0f);
		}

		FString IndexString = Format("{}", VectorParameters[ParamID].Index);
		EmitDedupedParamFetch("float3", NodeID, "GetMaterialVec4(MaterialIndex, " + IndexString + ").xyz");
	}

	void FMaterialCompiler::DefineFloat4Parameter(const FString& NodeID, const FName& ParamID, float Value[4], CEdGraphNode* Node)
	{
		if (!VectorParameters.Contains(ParamID))
		{
			if (!ClaimUniformSlot(NumVectorParams, MAX_VECTORS, "vector", ParamID, Node))
			{
				DefineConstantFloat4(NodeID, Value);
				RegisterDeriv(NodeID, EDerivState::Zero);
				return;
			}

			VectorParameters[ParamID].Index = NumVectorParams++;
			VectorParameters[ParamID].Value = FVector4(Value[0], Value[1], Value[2], Value[3]);
		}

		FString IndexString = Format("{}", VectorParameters[ParamID].Index);
		EmitDedupedParamFetch("float4", NodeID, "GetMaterialVec4(MaterialIndex, " + IndexString + ")");
	}

	void FMaterialCompiler::DefineConstantFloat(const FString& ID, float Value)
	{
		FString ValueString = Format("{}", Value);
		GetActiveChunk().Append("float " + ID + " = " + ValueString + ";\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	void FMaterialCompiler::DefineConstantFloat2(const FString& ID, float Value[2])
	{
		FString ValueStringX = Format("{}", Value[0]);
		FString ValueStringY = Format("{}", Value[1]);
		GetActiveChunk().Append("float2 " + ID + " = float2(" + ValueStringX + ", " + ValueStringY + ");\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	void FMaterialCompiler::DefineConstantFloat3(const FString& ID, float Value[3])
	{
		FString ValueStringX = Format("{}", Value[0]);
		FString ValueStringY = Format("{}", Value[1]);
		FString ValueStringZ = Format("{}", Value[2]);
		GetActiveChunk().Append("float3 " + ID + " = float3(" + ValueStringX + ", " + ValueStringY + ", " + ValueStringZ + ");\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	void FMaterialCompiler::DefineConstantFloat4(const FString& ID, float Value[4])
	{
		FString ValueStringX = Format("{}", Value[0]);
		FString ValueStringY = Format("{}", Value[1]);
		FString ValueStringZ = Format("{}", Value[2]);
		FString ValueStringW = Format("{}", Value[3]);
		GetActiveChunk().Append("float4 " + ID + " = float4(" + ValueStringX + ", " + ValueStringY + ", " + ValueStringZ + ", " + ValueStringW + ");\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	void FMaterialCompiler::BreakFloat2(CMaterialInput* A)
	{
		const FString OwningNode = A->GetOwningNode()->GetNodeFullName();

		FInputValue ValueString = GetTypedInputValue(A, 0.0);

		const FString TypeStr = GetVectorType(EMaterialInputType::Float2);

		if (ValueString.ComponentCount != 2)
		{
			EdNodeGraph::FError Error;
			Error.Node = A->GetOwningNode<CMaterialGraphNode>();
			Error.Name = "Type Mismatch";
			Error.Description = "BreakFloat2 requires a Float2 input, got " + GetVectorType(ValueString.Type);
			AddError(Error);
			GetActiveChunk().Append("// ERROR: Type mismatch in BreakFloat2\n");
		}

		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = " + ValueString.Value + ".xy" + ";\n");
		if (ValueString.Deriv == EDerivState::Valid && ValueString.ComponentCount == 2)
		{
			RegisterDeriv(OwningNode, EDerivState::Valid, ValueString.DDX + ".xy", ValueString.DDY + ".xy", 2);
		}
		else
		{
			RegisterDeriv(OwningNode, ValueString.Deriv == EDerivState::Zero ? EDerivState::Zero : EDerivState::Unknown);
		}
	}

	void FMaterialCompiler::BreakFloat3(CMaterialInput* A)
	{
		const FString OwningNode = A->GetOwningNode()->GetNodeFullName();

		FInputValue ValueString = GetTypedInputValue(A, 0.0);
		const FString TypeStr = GetVectorType(EMaterialInputType::Float3);

		if (ValueString.ComponentCount != 3)
		{
			EdNodeGraph::FError Error;
			Error.Node = A->GetOwningNode<CMaterialGraphNode>();
			Error.Name = "Type Mismatch";
			Error.Description = "BreakFloat3 requires a Float3 input, got " + GetVectorType(ValueString.Type);
			AddError(Error);
			GetActiveChunk().Append("// ERROR: Type mismatch in BreakFloat3\n");
		}

		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = " + ValueString.Value + ".xyz" + ";\n");
		if (ValueString.Deriv == EDerivState::Valid && ValueString.ComponentCount == 3)
		{
			RegisterDeriv(OwningNode, EDerivState::Valid, ValueString.DDX + ".xyz", ValueString.DDY + ".xyz", 3);
		}
		else
		{
			RegisterDeriv(OwningNode, ValueString.Deriv == EDerivState::Zero ? EDerivState::Zero : EDerivState::Unknown);
		}
	}

	void FMaterialCompiler::BreakFloat4(CMaterialInput* A)
	{
		const FString OwningNode = A->GetOwningNode()->GetNodeFullName();

		FInputValue ValueString = GetTypedInputValue(A, 0.0);

		const FString TypeStr = GetVectorType(EMaterialInputType::Float4);

		if (ValueString.ComponentCount != 4)
		{
			EdNodeGraph::FError Error;
			Error.Node = A->GetOwningNode<CMaterialGraphNode>();
			Error.Name = "Type Mismatch";
			Error.Description = "BreakFloat4 requires a Float4 input, got " + GetVectorType(ValueString.Type);
			AddError(Error);
			GetActiveChunk().Append("// ERROR: Type mismatch in BreakFloat4\n");
		}

		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = " + ValueString.Value + ".xyzw" + ";\n");
		if (ValueString.Deriv == EDerivState::Valid && ValueString.ComponentCount == 4)
		{
			RegisterDeriv(OwningNode, EDerivState::Valid, ValueString.DDX + ".xyzw", ValueString.DDY + ".xyzw", 4);
		}
		else
		{
			RegisterDeriv(OwningNode, ValueString.Deriv == EDerivState::Zero ? EDerivState::Zero : EDerivState::Unknown);
		}
	}

	void FMaterialCompiler::RegisterComposedDeriv(const FString& ID, std::initializer_list<const FInputValue*> Components)
	{
		bool bAllZero = true;
		for (const FInputValue* C : Components)
		{
			if (C->Deriv == EDerivState::Unknown || C->ComponentCount != 1)
			{
				RegisterDeriv(ID, EDerivState::Unknown);
				return;
			}
			bAllZero = bAllZero && C->Deriv == EDerivState::Zero;
		}
		if (bAllZero)
		{
			RegisterDeriv(ID, EDerivState::Zero);
			return;
		}

		const int32 Count = (int32)Components.size();
		const FString T = GetVectorType(GetTypeFromComponentCount(Count));
		FString Ddx = T + "(";
		FString Ddy = T + "(";
		bool bFirst = true;
		for (const FInputValue* C : Components)
		{
			Ddx += (bFirst ? "" : ", ") + DerivOrZero(*C, true, "float");
			Ddy += (bFirst ? "" : ", ") + DerivOrZero(*C, false, "float");
			bFirst = false;
		}
		RegisterDeriv(ID, EDerivState::Valid, Ddx + ")", Ddy + ")", Count);
	}

	void FMaterialCompiler::MakeFloat2(CMaterialInput* R, CMaterialInput* G)
	{
		const FString OwningNode = R->GetOwningNode()->GetNodeFullName();
		FInputValue ValueR = GetTypedInputValue(R, 0.0f);
		FInputValue ValueG = GetTypedInputValue(G, 0.0f);

		const FString TypeStr = GetVectorType(EMaterialInputType::Float2);

		if (ValueR.ComponentCount != 1 || ValueG.ComponentCount != 1)
		{
			EdNodeGraph::FError Error;
			Error.Node = R->GetOwningNode<CMaterialGraphNode>();
			Error.Name = "Type Mismatch";
			Error.Description = Format("MakeFloat2 requires two Float inputs, got {} and {}",
				*GetVectorType(ValueR.Type),
				*GetVectorType(ValueG.Type));

			AddError(Error);
			GetActiveChunk().Append("// ERROR: Type mismatch in MakeFloat2\n");
			return;
		}

		FString RMask = GetSwizzleForMask(ValueR.Mask);
		FString GMask = GetSwizzleForMask(ValueG.Mask);

		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = float2(" + ValueR.Value + RMask + ", " +  ValueG.Value + GMask + ");\n");
		RegisterComposedDeriv(OwningNode, { &ValueR, &ValueG });
	}

	void FMaterialCompiler::MakeFloat3(CMaterialInput* R, CMaterialInput* G, CMaterialInput* B)
	{
		const FString OwningNode = R->GetOwningNode()->GetNodeFullName();
		FInputValue ValueR = GetTypedInputValue(R, 0.0f);
		FInputValue ValueG = GetTypedInputValue(G, 0.0f);
		FInputValue ValueB = GetTypedInputValue(B, 0.0f);

		const FString TypeStr = GetVectorType(EMaterialInputType::Float3);

		if (ValueR.ComponentCount != 1 || ValueG.ComponentCount != 1 || ValueB.ComponentCount != 1)
		{
			EdNodeGraph::FError Error;
			Error.Node = R->GetOwningNode<CMaterialGraphNode>();
			Error.Name = "Type Mismatch";
			Error.Description = Format("MakeFloat3 requires three Float inputs, got {}, {} and {}",
				*GetVectorType(ValueR.Type),
				*GetVectorType(ValueG.Type),
				*GetVectorType(ValueB.Type));

			AddError(Error);
			GetActiveChunk().Append("// ERROR: Type mismatch in MakeFloat3\n");
			return;
		}

		FString RMask = GetSwizzleForMask(ValueR.Mask);
		FString GMask = GetSwizzleForMask(ValueG.Mask);
		FString BMask = GetSwizzleForMask(ValueB.Mask);

		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = float3(" + ValueR.Value + RMask + ", " +  ValueG.Value + GMask + ", " + ValueB.Value + BMask + ");\n");
		RegisterComposedDeriv(OwningNode, { &ValueR, &ValueG, &ValueB });
	}

	void FMaterialCompiler::MakeFloat4(CMaterialInput* R, CMaterialInput* G, CMaterialInput* B, CMaterialInput* A)
	{
		const FString OwningNode = R->GetOwningNode()->GetNodeFullName();
		FInputValue ValueR = GetTypedInputValue(R, 0.0f);
		FInputValue ValueG = GetTypedInputValue(G, 0.0f);
		FInputValue ValueB = GetTypedInputValue(B, 0.0f);
		FInputValue ValueA = GetTypedInputValue(A, 0.0f);

		const FString TypeStr = GetVectorType(EMaterialInputType::Float4);

		if (ValueR.ComponentCount != 1 || ValueG.ComponentCount != 1 || ValueB.ComponentCount != 1 || ValueA.ComponentCount != 1)
		{
			EdNodeGraph::FError Error;
			Error.Node = R->GetOwningNode<CMaterialGraphNode>();
			Error.Name = "Type Mismatch";
			Error.Description = Format("MakeFloat4 requires four Float inputs, got {}, {}, {} and {}",
				*GetVectorType(ValueR.Type),
				*GetVectorType(ValueG.Type),
				*GetVectorType(ValueB.Type),
				*GetVectorType(ValueA.Type));

			AddError(Error);
			GetActiveChunk().Append("// ERROR: Type mismatch in MakeFloat4\n");
		}

		FString RMask = GetSwizzleForMask(ValueR.Mask);
		FString GMask = GetSwizzleForMask(ValueG.Mask);
		FString BMask = GetSwizzleForMask(ValueB.Mask);
		FString AMask = GetSwizzleForMask(ValueA.Mask);

		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = float4(" + ValueR.Value + RMask + ", "
			+  ValueG.Value + GMask + ", " + ValueB.Value + BMask + ", " + ValueA.Value + AMask + ");\n");
		RegisterComposedDeriv(OwningNode, { &ValueR, &ValueG, &ValueB, &ValueA });
	}

	void FMaterialCompiler::Append(CMaterialInput* A, CMaterialInput* B)
	{
		const FString OwningNode = A->GetOwningNode()->GetNodeFullName();
		FInputValue AValue = GetTypedInputValue(A, 0.0f);
		FInputValue BValue = GetTypedInputValue(B, 0.0f);

		int32 TotalComponents = AValue.ComponentCount + BValue.ComponentCount;
		if (TotalComponents > 4)
		{
			EdNodeGraph::FError Error;
			Error.Node = A->GetOwningNode<CMaterialGraphNode>();
			Error.Name = "Append Too Wide";
			Error.Description = "Append result would have more than 4 components.";
			AddError(Error);
			TotalComponents = 4;
		}

		EMaterialInputType ResultType = GetTypeFromComponentCount(TotalComponents);
		FString TypeStr = GetVectorType(ResultType);

		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = " + TypeStr + "(" + AValue.Value + GetSwizzleForMask(AValue.Mask) + ", " + BValue.Value + GetSwizzleForMask(BValue.Mask) + ");\n");

		// This carries a uniform tiling value through to TexCoords instead of degrading the UV chain.
		RegisterDeriv(OwningNode, (AValue.Deriv == EDerivState::Zero && BValue.Deriv == EDerivState::Zero)
		                        ? EDerivState::Zero : EDerivState::Unknown);

		SetOwningOutputType(A, ResultType);
	}

	void FMaterialCompiler::ComponentMask(CMaterialInput* A)
	{
		CMaterialExpression_ComponentMask* OwningNode = A->GetOwningNode<CMaterialExpression_ComponentMask>();
		const FString ResultName = OwningNode->GetNodeFullName();

		// Falling through used to append a bare masked scalar and surface later as a Slang syntax error.
		auto EmitFallback = [&]
		{
			GetActiveChunk().Append("float " + ResultName + " = 0.0;\n");
			SetOwningOutputType(A, EMaterialInputType::Float);
		};

		if (!A->HasConnection())
		{
			EdNodeGraph::FError Error;
			Error.Node = A->GetOwningNode<CMaterialGraphNode>();
			Error.Name = "Invalid Action";
			Error.Description.Append("ComponentMask is required to have an input value");

			AddError(Error);
			EmitFallback();
			return;
		}

		FInputValue Value = GetTypedInputValue(A, "");

		// The node offers every channel whatever it is fed, so selecting past the end is the failure.
		const int32 MaskComponents = GetComponentCount(Value.Mask);
		const int32 Available = MaskComponents > 0 ? MaskComponents : GetComponentCount(Value.Type);

		const bool bRequested[4] = { OwningNode->R, OwningNode->G, OwningNode->B, OwningNode->A };
		constexpr char Channels[4] = { 'r', 'g', 'b', 'a' };

		FString Swizzle;
		int32 ComponentCount = 0;
		FString Missing;

		for (int32 Index = 0; Index < 4; ++Index)
		{
			if (!bRequested[Index])
			{
				continue;
			}

			if (Index >= Available)
			{
				Missing.AppendChar(Channels[Index]);
				continue;
			}

			Swizzle.AppendChar(Channels[Index]);
			ComponentCount++;
		}

		if (!Missing.IsEmpty())
		{
			EdNodeGraph::FError Error;
			Error.Node = A->GetOwningNode<CMaterialGraphNode>();
			Error.Name = "Type Mismatch";
			Error.Description = Format("ComponentMask selects channel(s) '{}' that its input does not have; the input is a {}.",
				*Missing, *GetVectorType(Available));

			AddError(Error);
		}

		if (ComponentCount == 0)
		{
			EdNodeGraph::FError Error;
			Error.Node = A->GetOwningNode<CMaterialGraphNode>();
			Error.Name = "Invalid Action";
			Error.Description.Append("ComponentMask has no channel selected that its input provides");

			AddError(Error);
			EmitFallback();
			return;
		}

		// A channel output pin hands back the whole vector and relies on the consumer to swizzle.
		GetActiveChunk().Append(GetVectorType(ComponentCount) + " " + ResultName + " = "
			+ Value.Value + GetSwizzleForMask(Value.Mask) + "." + Swizzle + ";\n");

		// The derivative takes the same swizzle, so a world-space UV can arrive wide and leave narrow.
		if (Value.Deriv == EDerivState::Valid)
		{
			const FString Selector = GetSwizzleForMask(Value.Mask) + "." + Swizzle;
			RegisterDeriv(ResultName, EDerivState::Valid,
			              Value.DDX + Selector, Value.DDY + Selector, ComponentCount);
		}
		else
		{
			RegisterDeriv(ResultName, Value.Deriv == EDerivState::Zero
			                        ? EDerivState::Zero : EDerivState::Unknown);
		}

		SetOwningOutputType(A, GetTypeFromComponentCount(ComponentCount));
	}

	void FMaterialCompiler::DefineTextureSample(const FString& ID)
	{
		return;
	}

	int32 FMaterialCompiler::BindTexture(CTexture* Texture, CEdGraphNode* Node)
	{
		auto It = Algo::Find(BoundImages, Texture);
		if (It != BoundImages.end())
		{
			return (int32)std::distance(BoundImages.begin(), It);
		}

		if (!ClaimUniformSlot((uint32)BoundImages.Num(), MAX_TEXTURES, "texture",
			Texture ? Texture->GetName() : NAME_None, Node))
		{
			return Constants::kIndexNone;
		}

		const int32 Index = BoundImages.Num();
		BoundImages.Add(Texture);
		NumTextureParams++;
		return Index;
	}

	int32 FMaterialCompiler::BindTextureParameter(const FName& ParamID, CTexture* Texture, CEdGraphNode* Node)
	{
		auto Existing = TextureParameters.Find(ParamID);
		if (Existing != nullptr)
		{
			return (int32)Existing->Index;
		}

		if (!ClaimUniformSlot((uint32)BoundImages.Num(), MAX_TEXTURES, "texture", ParamID, Node))
		{
			return Constants::kIndexNone;
		}

		const int32 Index = BoundImages.Num();
		BoundImages.Add(Texture);
		TextureParameters[ParamID] = FTextureParam{ (uint16)Index, Texture };
		NumTextureParams++;
		return Index;
	}

	int32 FMaterialCompiler::BindParameterCollection(CMaterialParameterCollection* Collection, CEdGraphNode* Node)
	{
		if (Collection == nullptr)
		{
			return Constants::kIndexNone;
		}

		auto It = Algo::Find(BoundCollections, Collection);
		if (It != BoundCollections.end())
		{
			return (int32)std::distance(BoundCollections.begin(), It);
		}

		if (!ClaimUniformSlot((uint32)BoundCollections.Num(), MAX_MATERIAL_COLLECTIONS, "parameter collection",
			Collection->GetName(), Node))
		{
			return Constants::kIndexNone;
		}

		BoundCollections.Add(Collection);
		return BoundCollections.Num() - 1;
	}

	void FMaterialCompiler::DefineCollectionScalar(const FString& NodeID, CMaterialParameterCollection* Collection,
		const FName& ParamID, CEdGraphNode* Node)
	{
		const int32 Slot  = BindParameterCollection(Collection, Node);
		const int32 Index = (Collection != nullptr) ? Collection->FindScalarIndex(ParamID) : Constants::kIndexNone;

		if (Slot == Constants::kIndexNone || Index == Constants::kIndexNone)
		{
			if (Collection != nullptr && Index == Constants::kIndexNone)
			{
				EdNodeGraph::FError Error;
				Error.Node        = Node;
				Error.Name        = "Unknown Collection Parameter";
				Error.Description = Format("Collection '{}' declares no scalar parameter named '{}'.",
					Collection->GetName(), ParamID);
				AddError(Error);
			}
			DefineConstantFloat(NodeID, 0.0f);
			RegisterDeriv(NodeID, EDerivState::Zero);
			return;
		}

		EmitDedupedParamFetch("float", NodeID,
			Format("GetCollectionScalar(MaterialIndex, {}, {})", Slot, Index));
		RegisterDeriv(NodeID, EDerivState::Zero);
	}

	void FMaterialCompiler::DefineCollectionVector(const FString& NodeID, CMaterialParameterCollection* Collection,
		const FName& ParamID, CEdGraphNode* Node)
	{
		const int32 Slot  = BindParameterCollection(Collection, Node);
		const int32 Index = (Collection != nullptr) ? Collection->FindVectorIndex(ParamID) : Constants::kIndexNone;

		if (Slot == Constants::kIndexNone || Index == Constants::kIndexNone)
		{
			if (Collection != nullptr && Index == Constants::kIndexNone)
			{
				EdNodeGraph::FError Error;
				Error.Node        = Node;
				Error.Name        = "Unknown Collection Parameter";
				Error.Description = Format("Collection '{}' declares no vector parameter named '{}'.",
					Collection->GetName(), ParamID);
				AddError(Error);
			}
			float Zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
			DefineConstantFloat4(NodeID, Zero);
			RegisterDeriv(NodeID, EDerivState::Zero);
			return;
		}

		EmitDedupedParamFetch("float4", NodeID,
			Format("GetCollectionVec4(MaterialIndex, {}, {})", Slot, Index));
		RegisterDeriv(NodeID, EDerivState::Zero);
	}

	void FMaterialCompiler::GetBoundCollections(TVector<TStrongObjectPtr<CMaterialParameterCollection>>& Out) const
	{
		Out = BoundCollections;
	}

	void FMaterialCompiler::SeedManifest(const TVector<SMaterialParameter>& Params, const FMaterialUniforms& Uniforms,
		const TVector<TStrongObjectPtr<CTexture>>& Textures,
		const TVector<TStrongObjectPtr<CMaterialParameterCollection>>& Collections)
	{
		// Position here is the shader slot, so this has to be the material's order exactly.
		BoundCollections = Collections;

		// Interior nulls stay, because dropping one would renumber every slot after it.
		int32 NumTextures = Textures.Num();
		while (NumTextures > 0 && Textures[NumTextures - 1] == nullptr)
		{
			--NumTextures;
		}

		BoundImages.Reset();
		BoundImages.Append(Textures.begin(), Textures.begin() + NumTextures);
		NumTextureParams = (uint16)NumTextures;

		for (const SMaterialParameter& Param : Params)
		{
			switch (Param.Type)
			{
			case EMaterialParameterType::Scalar:
				if (Param.Index < MAX_SCALARS)
				{
					ScalarParameters[Param.ParameterName] = FScalarParam{ Param.Index, Uniforms.Scalars[Param.Index] };
					NumScalarParams = Math::Max<uint16>(NumScalarParams, (uint16)(Param.Index + 1));
				}
				break;

			case EMaterialParameterType::Vector:
				if (Param.Index < MAX_VECTORS)
				{
					VectorParameters[Param.ParameterName] = FVectorParam{ Param.Index, Uniforms.Vectors[Param.Index] };
					NumVectorParams = Math::Max<uint16>(NumVectorParams, (uint16)(Param.Index + 1));
				}
				break;

			case EMaterialParameterType::Texture:
				if (Param.Index < MAX_TEXTURES && Param.Index < NumTextures)
				{
					TextureParameters[Param.ParameterName] = FTextureParam{ Param.Index, Textures[Param.Index] };
				}
				break;
			}
		}
	}

	bool FMaterialCompiler::ResolveStaticSwitch(const FName& ParamID, bool bDefaultValue, CEdGraphNode* Node)
	{
		if (ParamID.IsNone())
		{
			return bDefaultValue;
		}

		auto Existing = Algo::FindIf(StaticSwitches,
			[&ParamID](const SMaterialStaticSwitch& Switch) { return Switch.ParameterName == ParamID; });

		if (Existing == StaticSwitches.end())
		{
			if ((uint32)StaticSwitches.Num() >= kMaxStaticSwitches)
			{
				EdNodeGraph::FError Error;
				Error.Node        = Node;
				Error.Name        = "Static Switch Budget";
				Error.Description = Format("'{}' would be static switch number {}, and a permutation key is a "
					"uint64 with one bit per switch. Fold two switches into one, or fix one of them at the "
					"master by clearing its parameter name.", ParamID, (uint32)StaticSwitches.Num() + 1u);
				AddError(Error);
				return bDefaultValue;
			}

			SMaterialStaticSwitch Switch;
			Switch.ParameterName = ParamID;
			Switch.bDefaultValue = bDefaultValue;
			StaticSwitches.Add(Switch);
			Existing = StaticSwitches.end() - 1;
		}
		else if (Existing->bDefaultValue != bDefaultValue)
		{
			// One name is one key bit, so two nodes disagreeing would make that bit mean two things.
			EdNodeGraph::FError Error;
			Error.Node        = Node;
			Error.Name        = "Static Switch Conflict";
			Error.Description = Format("Two static switches are named '{}' but default differently. They share "
				"one bit in the permutation key, so they have to agree.", ParamID);
			AddError(Error);
		}

		const auto Override = StaticSwitchOverrides.Find(ParamID);
		return Override != nullptr ? (*Override) : Existing->bDefaultValue;
	}

	void FMaterialCompiler::GetStaticSwitches(TVector<SMaterialStaticSwitch>& OutSwitches) const
	{
		OutSwitches = StaticSwitches;

		// By name, so adding a node above an existing one does not renumber every instance's key.
		Algo::Sort(OutSwitches, [](const SMaterialStaticSwitch& A, const SMaterialStaticSwitch& B)
		{
			// Two operator* calls per compare, well inside FName's 4-slot suffix buffer.
			return std::strcmp(*A.ParameterName, *B.ParameterName) < 0;
		});

		for (int32 i = 0; i < OutSwitches.Num(); ++i)
		{
			OutSwitches[i].BitIndex = (uint8)i;
		}
	}

	bool FMaterialCompiler::HasErrorForNode(const CEdGraphNode* Node) const
	{
		if (Node == nullptr)
		{
			return false;
		}

		return Algo::AnyOf(Errors, [Node](const EdNodeGraph::FError& Error) { return Error.Node == Node; });
	}

	// A node inside an inlined function is not in the open graph, so it can neither turn red nor be focused.
	void FMaterialCompiler::RetargetDiagnosticsToCallNode(int32 FirstError, int32 FirstWarning, CEdGraphNode* CallNode, const FString& FunctionName)
	{
		auto Retarget = [&](TVector<EdNodeGraph::FError>& Diagnostics, int32 First)
		{
			for (int32 i = First; i < Diagnostics.Num(); ++i)
			{
				EdNodeGraph::FError& Diag = Diagnostics[i];
				if (Diag.Node == nullptr || Diag.Node->GetOwningGraph() == CallNode->GetOwningGraph())
				{
					continue;
				}

				Diag.Description = "In function '" + FunctionName + "', node '" + Diag.Node->GetNodeTitleText() + "': " + Diag.Description;
				Diag.Node = CallNode;
			}
		};

		Retarget(Errors, FirstError);
		Retarget(Warnings, FirstWarning);
	}

	bool FMaterialCompiler::ClaimUniformSlot(uint32 Used, uint32 Capacity, FStringView SlotKind, const FName& Subject, CEdGraphNode* Node)
	{
		if (Used < Capacity)
		{
			return true;
		}

		EdNodeGraph::FError Error;
		Error.Node        = Node;
		Error.Name        = "Material Parameter Budget";
		Error.Description = Format("'{}' needs a {} slot, but this material already uses all {} of them. "
			"FMaterialUniforms holds a fixed-size array per kind, so an index past the end would read a "
			"neighboring field at runtime; the slot is refused rather than clamped. Remove an unused {} "
			"parameter to make room.", Subject, SlotKind, Capacity, SlotKind);
		AddError(Error);
		return false;
	}

	// A 32x-tiled UV on UV0's gradient picks a mip five levels too fine, so this warns in the editor.
	void FMaterialCompiler::WarnUVGradientFallback(const FInputValue& UVValue, CEdGraphNode* Node)
	{
		if (UVValue.Deriv == EDerivState::Valid)
		{
			return;
		}

		EdNodeGraph::FError Warning;
		Warning.Node        = Node;
		Warning.Name        = "UV Gradient Fallback";
		Warning.Description = "This sample's UV chain ('" + UVValue.Value + "') has no analytic derivative, so "
		                      "the deferred pass samples it with UV0's gradient instead. Mips will be selected "
		                      "too fine wherever the UV is scaled or distorted relative to UV0 -- a tiled UV is "
		                      "the common case, and the cost is texture bandwidth, not a visible error. Feed the "
		                      "sample from UV0 through nodes that carry derivatives, or accept the cost if the "
		                      "UV is close to UV0 in scale.";
		AddWarning(Warning);
	}

	void FMaterialCompiler::TextureSample(const FString& ID, CTexture* Texture, CMaterialInput* Input, CEdGraphNode* Node, FStringView SamplerName, EMaterialSampleColorSpace ColorSpace)
	{
		if (!CheckSampledTexture(ID, Texture, Node))
		{
			return;
		}

		SampleTexture2D(ID, Texture, GetTypedInputValue(Input, "float2(UV0)"), Node, SamplerName, ColorSpace);
	}

	bool FMaterialCompiler::CheckSampledTexture(const FString& ID, CTexture* Texture, CEdGraphNode* Node)
	{
		if (Texture != nullptr && Texture->GetResourceID() >= 0)
		{
			return true;
		}

		EdNodeGraph::FError Error;
		Error.Node = Node;
		Error.Name = "Missing Texture";
		Error.Description = Texture == nullptr ? FString("Texture Sample has no texture assigned.") : FString("Texture Sample's texture has no GPU resource.");
		AddError(Error);
		// Downstream nodes bind by name, so leaving it undeclared turns one error into a cascade.
		GetActiveChunk().Append("float4 " + ID + " = float4(0.0, 0.0, 0.0, 1.0);\n");
		RegisterDeriv(ID, EDerivState::Zero);
		return false;
	}

	void FMaterialCompiler::ApplySampleColorSpace(const FString& ID, const CTexture* Texture, EMaterialSampleColorSpace ColorSpace)
	{
		if (Texture == nullptr)
		{
			return;
		}

		const bool bCookedAsNormalMap = Texture->ColorSpace == ETextureColorSpace::NormalMap;
		if (ColorSpace == EMaterialSampleColorSpace::FromTexture)
		{
			ColorSpace = bCookedAsNormalMap ? EMaterialSampleColorSpace::NormalMap : EMaterialSampleColorSpace::FromTexture;
		}

		const bool bSamplesDecoded = Texture->SamplesLinearColor();
		switch (ColorSpace)
		{
		case EMaterialSampleColorSpace::SRGB:
			if (!bSamplesDecoded)
			{
				GetActiveChunk().Append(ID + ".rgb = TextureSRGBToLinear(" + ID + ".rgb);\n");
			}
			break;
		case EMaterialSampleColorSpace::Linear:
			if (bSamplesDecoded)
			{
				GetActiveChunk().Append(ID + ".rgb = TextureLinearToSRGB(" + ID + ".rgb);\n");
			}
			break;
		case EMaterialSampleColorSpace::NormalMap:
			if (bSamplesDecoded)
			{
				GetActiveChunk().Append(ID + ".rgb = TextureLinearToSRGB(" + ID + ".rgb);\n");
			}
			// Rebuilt even when the texture stores blue, since BC5 has none and a rebuilt Z is unit length either way.
			GetActiveChunk().Append(ID + ".b = sqrt(saturate(1.0 - dot(" + ID + ".rg * 2.0 - 1.0, " + ID + ".rg * 2.0 - 1.0))) * 0.5 + 0.5;\n");
			GetActiveChunk().Append(ID + ".a = 1.0;\n");
			break;
		default:
			break;
		}
	}

	void FMaterialCompiler::SampleTexture2D(const FString& ID, CTexture* Texture, const FInputValue& UVValue, CEdGraphNode* Node, FStringView SamplerName, EMaterialSampleColorSpace ColorSpace)
	{
		FString UVStr;
		if (UVValue.ComponentCount >= 2)
		{
			UVStr = UVValue.Value + ".xy";
		}
		else
		{
			UVStr = "float2(" + UVValue.Value + ")";
		}

		const int32 Index = BindTexture(Texture, Node);
		if (Index == Constants::kIndexNone)
		{
			// Downstream nodes bind by name, so leaving it undeclared turns one error into a cascade.
			GetActiveChunk().Append("float4 " + ID + " = float4(0.0, 0.0, 0.0, 1.0);\n");
			RegisterDeriv(ID, EDerivState::Zero);
			return;
		}

		const FString SamplerStr(SamplerName.GetData(), SamplerName.Len());

		if (!LaneSamplesWithGradients())
		{
			GetActiveChunk().Append("float4 " + ID + " = SampleTexture2DLevel(GetMaterialTexture(MaterialIndex, "
				+ Format("{}", Index) + "), " + SamplerStr + ", " + UVStr + ", 0.0);\n");
			ApplySampleColorSpace(ID, Texture, ColorSpace);
			return;
		}

		// The forward templates ignore these, so the chunks dead-strip outside the deferred pass.
		FString Ddx, Ddy;
		GetUVGradients(UVValue, Ddx, Ddy);

		// Names the variable that broke the chain, so a shader dump localizes the unruled node.
		if (UVValue.Deriv != EDerivState::Valid)
		{
			GetActiveChunk().Append("// UV-GRADIENT FALLBACK: '" + UVValue.Value
				+ "' has no analytic derivative, sampling with UV0's gradient (mip may be too fine).\n");
		}
		WarnUVGradientFallback(UVValue, Node);

		GetActiveChunk().Append("float4 " + ID + " = SampleTexture2DAuto(GetMaterialTexture(MaterialIndex, " + Format("{}", Index) + "), " + SamplerStr + ", " + UVStr + ", " + Ddx + ", " + Ddy + ");\n");
		ApplySampleColorSpace(ID, Texture, ColorSpace);
	}

	void FMaterialCompiler::AtlasSpriteSample(const FString& ID, CTextureAtlas* Atlas, const FName& SpriteName, CMaterialInput* Input, CEdGraphNode* Node, FStringView SamplerName)
	{
		// Checked ahead of the GPU resource, since an atlas that was never packed has neither and the sprite error says what to do.
		const SAtlasSprite* Sprite = Atlas != nullptr ? Atlas->FindSprite(SpriteName) : nullptr;
		if (Atlas != nullptr && Sprite == nullptr)
		{
			EdNodeGraph::FError Error;
			Error.Node = Node;
			Error.Name = "Missing Sprite";
			Error.Description = Atlas->Sprites.IsEmpty()
				? Format("'{}' has no packed sprites. Open it and add textures to pack.", Atlas->GetName())
				: SpriteName.IsNone()
				? Format("Right-click the node to pick a sprite of '{}'.", Atlas->GetName())
				: Format("'{}' has no sprite named '{}'. Right-click the node to pick one of its sprites.", Atlas->GetName(), SpriteName);
			AddError(Error);
			GetActiveChunk().Append("float4 " + ID + " = float4(0.0, 0.0, 0.0, 1.0);\n");
			RegisterDeriv(ID, EDerivState::Zero);
			return;
		}

		if (!CheckSampledTexture(ID, Atlas, Node))
		{
			return;
		}

		const FInputValue UVValue = GetTypedInputValue(Input, "float2(UV0)");
		const FString UVStr = UVValue.ComponentCount >= 2 ? UVValue.Value + ".xy" : "float2(" + UVValue.Value + ")";
		const FVector4& Rect = Sprite->UVRect;
		const FString Origin = Format("float2({}, {})", Rect.x, Rect.y);
		const FString Extent = Format("float2({}, {})", Rect.z - Rect.x, Rect.w - Rect.y);

		// Clamped rather than wrapped, so UV 1.0 lands on the sprite's far edge instead of its near one.
		const FString SpriteUV = ID + "_SpriteUV";
		GetActiveChunk().Append("float2 " + SpriteUV + " = " + Origin + " + saturate(" + UVStr + ") * " + Extent + ";\n");
		if (UVValue.Deriv == EDerivState::Valid)
		{
			// Narrowed the way UVStr is, since a default UV pin reports four components.
			const FString Ddx = UVValue.ComponentCount >= 2 ? UVValue.DDX + ".xy" : "float2(" + UVValue.DDX + ")";
			const FString Ddy = UVValue.ComponentCount >= 2 ? UVValue.DDY + ".xy" : "float2(" + UVValue.DDY + ")";
			RegisterDeriv(SpriteUV, EDerivState::Valid, Ddx + " * " + Extent, Ddy + " * " + Extent, 2);
		}
		else
		{
			RegisterDeriv(SpriteUV, UVValue.Deriv);
		}

		FInputValue SpriteValue;
		SpriteValue.Value          = SpriteUV;
		SpriteValue.Type           = EMaterialInputType::Float2;
		SpriteValue.Mask           = EComponentMask::RG;
		SpriteValue.ComponentCount = 2;
		if (const FDerivInfo* Deriv = DerivByVar.Find(SpriteUV))
		{
			SpriteValue.Deriv = Deriv->State;
			SpriteValue.DDX   = Deriv->DDX;
			SpriteValue.DDY   = Deriv->DDY;
		}

		SampleTexture2D(ID, Atlas, SpriteValue, Node, SamplerName);
	}

	void FMaterialCompiler::TextureSampleParameter(const FString& ID, const FName& ParamID, CTexture* Texture, CMaterialInput* Input, CEdGraphNode* Node, FStringView SamplerName, EMaterialSampleColorSpace ColorSpace)
	{
		FInputValue UVValue = GetTypedInputValue(Input, "float2(UV0)");

		FString UVStr;
		if (UVValue.ComponentCount >= 2)
		{
			UVStr = UVValue.Value + ".xy";
		}
		else
		{
			UVStr = "float2(" + UVValue.Value + ")";
		}

		const int32 Index = BindTextureParameter(ParamID, Texture, Node);
		if (Index == Constants::kIndexNone)
		{
			// Downstream nodes bind by name, so leaving it undeclared turns one error into a cascade.
			GetActiveChunk().Append("float4 " + ID + " = float4(0.0, 0.0, 0.0, 1.0);\n");
			RegisterDeriv(ID, EDerivState::Zero);
			return;
		}

		const FString SamplerStr(SamplerName.GetData(), SamplerName.Len());

		if (!LaneSamplesWithGradients())
		{
			GetActiveChunk().Append("float4 " + ID + " = SampleTexture2DLevel(GetMaterialTexture(MaterialIndex, "
				+ Format("{}", Index) + "), " + SamplerStr + ", " + UVStr + ", 0.0);\n");
			ApplySampleColorSpace(ID, Texture, ColorSpace);
			return;
		}

		// The forward templates ignore these, so the chunks dead-strip outside the deferred pass.
		FString Ddx, Ddy;
		GetUVGradients(UVValue, Ddx, Ddy);

		// Names the variable that broke the chain, so a shader dump localizes the unruled node.
		if (UVValue.Deriv != EDerivState::Valid)
		{
			GetActiveChunk().Append("// UV-GRADIENT FALLBACK: '" + UVValue.Value
				+ "' has no analytic derivative, sampling with UV0's gradient (mip may be too fine).\n");
		}
		WarnUVGradientFallback(UVValue, Node);

		GetActiveChunk().Append("float4 " + ID + " = SampleTexture2DAuto(GetMaterialTexture(MaterialIndex, " + Format("{}", Index) + "), " + SamplerStr + ", " + UVStr + ", " + Ddx + ", " + Ddy + ");\n");
		ApplySampleColorSpace(ID, Texture, ColorSpace);
	}

	void FMaterialCompiler::TextureSampleArray(CMaterialGraphNode* Node, int32 TextureIndex, uint32 NumLayers,
	                                           CMaterialInput* UV, CMaterialInput* Slice)
	{
		const FString OwningNode = GetCurrentInlinePrefix() + Node->GetNodeFullName();

		// Downstream nodes read this by name, so a rejection below still leaves a compilable shader.
		AddRaw("float4 " + OwningNode + " = float4(0.0, 0.0, 0.0, 1.0);\n");
		SetOwningOutputType(UV, EMaterialInputType::Float4);

		if (TextureIndex < 0)
		{
			if (!HasErrorForNode(Node))
			{
				EdNodeGraph::FError Error;
				Error.Node        = Node;
				Error.Name        = "Texture Sample Array";
				Error.Description = "TextureSampleArray needs a Texture Array asset assigned, and that asset must "
				                    "have at least one built layer.";
				AddError(Error);
			}
			return;
		}

		FInputValue UVValue    = GetTypedInputValue(UV, "float2(UV0)");
		FInputValue SliceValue = GetTypedInputValue(Slice, 0.0f);

		const FString UVStr = UVValue.ComponentCount >= 2
		                    ? UVValue.Value + ".xy"
		                    : "float2(" + UVValue.Value + ")";

		// Rounded, since arithmetic lands on 2.999 as readily as 3.0, and clamped since an OOB index is undefined.
		const FString MaxLayer = Format("{}", NumLayers > 0 ? NumLayers - 1u : 0u);
		AddRaw("uint " + OwningNode + "_Slice = (uint)clamp(round(" + SliceValue.Value + "), 0.0, "
			+ MaxLayer + ".0);\n");

		const FString TexStr = "GetMaterialTexture(MaterialIndex, " + Format("{}", TextureIndex) + ")";

		if (!LaneSamplesWithGradients())
		{
			AddRaw(OwningNode + " = SampleTexture2DArrayLevel(" + TexStr + ", SAMPLER_LINEAR_WRAP, "
				+ UVStr + ", " + OwningNode + "_Slice, 0.0);\n");
			return;
		}

		FString Ddx, Ddy;
		GetUVGradients(UVValue, Ddx, Ddy);

		if (UVValue.Deriv != EDerivState::Valid)
		{
			AddRaw("// UV-GRADIENT FALLBACK: '" + UVValue.Value
				+ "' has no analytic derivative, sampling with UV0's gradient (mip may be too fine).\n");
		}
		WarnUVGradientFallback(UVValue, Node);

		AddRaw(OwningNode + " = SampleTexture2DArrayAuto(" + TexStr + ", SAMPLER_LINEAR_WRAP, " + UVStr + ", "
			+ OwningNode + "_Slice, " + Ddx + ", " + Ddy + ");\n");
	}

	namespace
	{
		// Curve constants are emitted as plain literals; matches the formatting the other emitters use.
		FString CurveFloat(float Value)
		{
			return Format("{}", Value);
		}
	}

	void FMaterialCompiler::CurveSample(const FString& ID, const SKeyedCurve& Curve, CMaterialInput* TimeInput)
	{
		SetOwningOutputType(TimeInput, EMaterialInputType::Float);

		FString& Chunk = GetActiveChunk();

		const int32 NumKeys = Curve.NumKeys();
		if (NumKeys == 0)
		{
			Chunk.Append("float " + ID + " = 0.0;\n");
			return;
		}

		if (NumKeys == 1)
		{
			Chunk.Append("float " + ID + " = " + CurveFloat(Curve.Keys[0].Value) + ";\n");
			return;
		}

		TVector<FCurveSegment> Segments;
		Curve.BakeSegments(Segments);
		if (Segments.IsEmpty())
		{
			Chunk.Append("float " + ID + " = " + CurveFloat(Curve.Keys[0].Value) + ";\n");
			return;
		}

		const FInputValue TimeValue = GetTypedInputValue(TimeInput, "0.0");
		const FString TimeStr = TimeValue.ComponentCount >= 2 ? ("(" + TimeValue.Value + ").x") : TimeValue.Value;

		const float FirstTime  = Curve.Keys[0].Time;
		const float LastTime   = Curve.Keys.Last().Time;
		const float FirstValue = Curve.Keys[0].Value;
		const float LastValue  = Curve.Keys.Last().Value;
		const float Span       = LastTime - FirstTime;

		Chunk.Append("float " + ID + "_T = " + TimeStr + ";\n");

		if (Span <= 1e-6f)
		{
			// Every key shares a time, so only the two end values are reachable.
			Chunk.Append("float " + ID + " = (" + ID + "_T > " + CurveFloat(LastTime) + ") ? " + CurveFloat(LastValue) + " : " + CurveFloat(FirstValue) + ";\n");
			return;
		}

		float PreSlope = 0.0f;
		float PostSlope = 0.0f;
		Curve.GetExtrapolationSlopes(PreSlope, PostSlope);

		// _L is the sample time remapped into the keyed range, _O an offset for the shifting modes.
		Chunk.Append("float " + ID + "_L = clamp(" + ID + "_T, " + CurveFloat(FirstTime) + ", " + CurveFloat(LastTime) + ");\n");
		Chunk.Append("float " + ID + "_O = 0.0;\n");

		// The two guards are mutually exclusive, so each side can declare its own locals.
		auto EmitExtrapolation = [&](ECurveExtrapolation Mode, bool bBefore)
		{
			const FString Guard = bBefore
				? (ID + "_T < " + CurveFloat(FirstTime))
				: (ID + "_T > " + CurveFloat(LastTime));

			switch (Mode)
			{
			case ECurveExtrapolation::Linear:
				{
					const float Slope = bBefore ? PreSlope : PostSlope;
					const float Anchor = bBefore ? FirstTime : LastTime;
					Chunk.Append("if (" + Guard + ") { " + ID + "_O = " + CurveFloat(Slope) + " * (" + ID + "_T - " + CurveFloat(Anchor) + "); }\n");
				}
				break;

			case ECurveExtrapolation::Cycle:
			case ECurveExtrapolation::CycleWithOffset:
			case ECurveExtrapolation::Oscillate:
				{
					FString Body;
					Body.Append("float " + ID + "_D = " + ID + "_T - " + CurveFloat(FirstTime) + "; ");
					Body.Append("float " + ID + "_C = floor(" + ID + "_D / " + CurveFloat(Span) + "); ");
					Body.Append("float " + ID + "_W = " + ID + "_D - " + ID + "_C * " + CurveFloat(Span) + "; ");

					if (Mode == ECurveExtrapolation::Oscillate)
					{
						Body.Append("if (abs(fmod(" + ID + "_C, 2.0)) >= 0.5) { " + ID + "_W = " + CurveFloat(Span) + " - " + ID + "_W; } ");
					}

					Body.Append(ID + "_L = " + CurveFloat(FirstTime) + " + " + ID + "_W; ");

					if (Mode == ECurveExtrapolation::CycleWithOffset)
					{
						Body.Append(ID + "_O = " + ID + "_C * " + CurveFloat(LastValue - FirstValue) + "; ");
					}

					Chunk.Append("if (" + Guard + ") { " + Body + "}\n");
				}
				break;

			case ECurveExtrapolation::Clamp:
			default:
				break;   // the clamp() above already covers it.
			}
		};

		EmitExtrapolation(Curve.PreExtrapolation, true);
		EmitExtrapolation(Curve.PostExtrapolation, false);

		const int32 NumSegments = Segments.Num();
		FString Coefficients = "float4 " + ID + "_K[" + Format("{}", NumSegments) + "] = { ";
		FString Ranges       = "float2 " + ID + "_R[" + Format("{}", NumSegments) + "] = { ";

		for (int32 Index = 0; Index < NumSegments; ++Index)
		{
			const FCurveSegment& Segment = Segments[Index];
			const float InvDuration = Segment.Duration > 0.0f ? (1.0f / Segment.Duration) : 0.0f;

			if (Index > 0)
			{
				Coefficients.Append(", ");
				Ranges.Append(", ");
			}

			Coefficients.Append("float4(" + CurveFloat(Segment.A) + ", " + CurveFloat(Segment.B) + ", " + CurveFloat(Segment.C) + ", " + CurveFloat(Segment.D) + ")");
			Ranges.Append("float2(" + CurveFloat(Segment.StartTime) + ", " + CurveFloat(InvDuration) + ")");
		}

		Coefficients.Append(" };\n");
		Ranges.Append(" };\n");
		Chunk.Append(Coefficients);
		Chunk.Append(Ranges);

		// _L is clamped into the range, so the last segment whose start is behind it is the right one.
		const FString Loop = ID + "_i";
		Chunk.Append("float " + ID + "_V = " + CurveFloat(FirstValue) + ";\n");
		Chunk.Append("for (int " + Loop + " = 0; " + Loop + " < " + Format("{}", NumSegments) + "; ++" + Loop + ")\n");
		Chunk.Append("{\n");
		Chunk.Append("\tfloat " + ID + "_U = saturate((" + ID + "_L - " + ID + "_R[" + Loop + "].x) * " + ID + "_R[" + Loop + "].y);\n");
		Chunk.Append("\tfloat " + ID + "_E = " + ID + "_K[" + Loop + "].x + " + ID + "_U * (" + ID + "_K[" + Loop + "].y + " + ID + "_U * (" + ID + "_K[" + Loop + "].z + " + ID + "_U * " + ID + "_K[" + Loop + "].w));\n");
		Chunk.Append("\t" + ID + "_V = (" + ID + "_L >= " + ID + "_R[" + Loop + "].x) ? " + ID + "_E : " + ID + "_V;\n");
		Chunk.Append("}\n");
		Chunk.Append("float " + ID + " = " + ID + "_V + " + ID + "_O;\n");
	}

	namespace
	{
		// Substring-only match; patterns like '.Sample(' and 'sin(' are unambiguous in generated shader code.
		uint32 CountSubstring(const FString& Haystack, const char* Needle)
		{
			const int32 NeedleLen = FStringView(Needle).Len();
			if (NeedleLen == 0)
			{
				return 0;
			}

			uint32 Count = 0;
			int32 Pos = 0;
			while ((Pos = Haystack.Find(Needle, Pos)) != Constants::kIndexNone)
			{
				++Count;
				Pos += NeedleLen;
			}
			return Count;
		}

		uint32 CountLines(const FString& Source)
		{
			if (Source.IsEmpty())
			{
				return 0;
			}

			uint32 Count = 0;
			for (int32 i = 0; i < Source.Len(); ++i)
			{
				if (Source[i] == '\n')
				{
					++Count;
				}
			}
			return Count;
		}

		uint32 CountMathOps(const FString& Source)
		{
			static const char* const Patterns[] = {
				"sin(", "cos(", "tan(", "asin(", "acos(", "atan(", "atan2(",
				"sinh(", "cosh(", "tanh(",
				"sqrt(", "rsqrt(", "pow(", "exp(", "exp2(",
				"log(", "log2(", "log10(",
				"normalize(", "length(", "distance(", "dot(", "cross(",
				"reflect(", "refract(",
				"lerp(", "clamp(", "smoothstep(", "step(", "saturate(",
				"min(", "max(", "abs(", "sign(", "floor(", "ceil(", "round(",
				"trunc(", "frac(", "fmod(",
			};
			uint32 Total = 0;
			for (const char* P : Patterns)
			{
				Total += CountSubstring(Source, P);
			}
			return Total;
		}

		uint32 CountNoiseOps(const FString& Source)
		{
			static const char* const Patterns[] = {
				"ValueNoise(", "GradientNoise(", "PerlinNoise(",
				"VoronoiNoise(", "SimpleNoise(",
				"Hash11(", "Hash21(", "Hash22(", "Hash33(",
				// One ComputeWind is an Octaves-deep sine sum, so it belongs in the noise bucket.
				"ComputeWind(",
			};
			uint32 Total = 0;
			for (const char* P : Patterns)
			{
				Total += CountSubstring(Source, P);
			}
			return Total;
		}
	}

	FMaterialCompiler::FShaderStats FMaterialCompiler::GetStats() const
	{
		FShaderStats Stats;

		const FString PixelAll  = PixelChunks  + PixelOutputChunks;
		const FString VertexAll = VertexChunks + VertexOutputChunks;

		Stats.PixelInstructions   = CountLines(PixelAll);
		Stats.VertexInstructions  = CountLines(VertexAll);
		Stats.PixelCharacters     = static_cast<uint32>(PixelAll.Len());
		Stats.VertexCharacters    = static_cast<uint32>(VertexAll.Len());

		Stats.TextureSamples      = CountSubstring(PixelAll, ".Sample(") + CountSubstring(VertexAll, ".Sample(");
		Stats.MathOps             = CountMathOps(PixelAll) + CountMathOps(VertexAll);
		Stats.NoiseOps            = CountNoiseOps(PixelAll) + CountNoiseOps(VertexAll);
		Stats.UVGradientFallbacks = UVGradientFallbackCount;

		Stats.ScalarParameters    = NumScalarParams;
		Stats.VectorParameters    = NumVectorParams;
		Stats.TextureParameters   = NumTextureParams;
		Stats.BoundTextures       = static_cast<uint32>(BoundImages.Num());
		Stats.bUsesVertexStage    = UsesVertexStage();

		Stats.EstimatedCost = EstimateCost(PixelAll, VertexAll);
		return Stats;
	}

	uint32 FMaterialCompiler::EstimateCost(const FString& PixelCode, const FString& VertexCode)
	{
		// Vertex-stage work is amortized across vertices, so it counts less than per-pixel work.
		return (CountSubstring(PixelCode, ".Sample(") + CountSubstring(VertexCode, ".Sample(")) * 8
			 + (CountNoiseOps(PixelCode) + CountNoiseOps(VertexCode)) * 16
			 + CountMathOps(PixelCode) + CountMathOps(VertexCode)
			 + CountLines(PixelCode) + CountLines(VertexCode) / 2;
	}

	void FMaterialCompiler::GetParameters(TVector<SMaterialParameter>& OutParams, FMaterialUniforms& OutUniforms) const
	{
		for (const auto& [ParamName, Param] : ScalarParameters)
		{
			SMaterialParameter Out;
			Out.ParameterName = ParamName;
			Out.Type = EMaterialParameterType::Scalar;
			Out.Index = Param.Index;
			Out.ScalarDefault = Param.Value;
			OutParams.Add(Out);

			if (Param.Index < MAX_SCALARS)
			{
				OutUniforms.Scalars[Param.Index] = Param.Value;
			}
		}

		for (const auto& [ParamName, Param] : VectorParameters)
		{
			SMaterialParameter Out;
			Out.ParameterName = ParamName;
			Out.Type = EMaterialParameterType::Vector;
			Out.Index = Param.Index;
			Out.VectorDefault = Param.Value;
			OutParams.Add(Out);

			if (Param.Index < MAX_VECTORS)
			{
				OutUniforms.Vectors[Param.Index] = Param.Value;
			}
		}

		for (const auto& [ParamName, Param] : TextureParameters)
		{
			SMaterialParameter Out;
			Out.ParameterName = ParamName;
			Out.Type = EMaterialParameterType::Texture;
			Out.Index = Param.Index;
			OutParams.Add(Out);
		}
	}

	bool FMaterialCompiler::RequirePixelStage(CMaterialGraphNode* Node, const FString& NodeKindName)
	{
		if (CurrentStage == EMaterialCompileStage::Pixel)
		{
			return true;
		}

		EdNodeGraph::FError Error;
		Error.Node = Node;
		Error.Name = "Stage Error";
		Error.Description = NodeKindName + " is only available in the pixel stage and cannot feed World Position Offset.";
		AddError(Error);
		return false;
	}

	bool FMaterialCompiler::RejectInUI(CMaterialGraphNode* Node, const char* NodeName)
	{
		if (CurrentMaterialType != EMaterialType::UI)
		{
			return false;
		}

		EdNodeGraph::FError Error;
		Error.Name        = NodeName;
		Error.Description = FString(NodeName) + " is not available in UI materials -- the fullscreen brush pass has no surface geometry, camera, or scene depth. It reads as a neutral default.";
		Error.Node        = Node;
		AddError(Error);
		return true;
	}

	bool FMaterialCompiler::RejectOutsideParticle(CMaterialGraphNode* Node, const char* NodeName)
	{
		if (CurrentMaterialType == EMaterialType::Particle)
		{
			return false;
		}

		EdNodeGraph::FError Error;
		Error.Name        = NodeName;
		Error.Description = FString(NodeName) + " is only available in Particle materials, where the sprite "
		                    "stage supplies it. It reads as a neutral default here.";
		Error.Node        = Node;
		AddError(Error);
		return true;
	}

	void FMaterialCompiler::NewLine()
	{
		GetActiveChunk().Append("\n");
	}

	// Built-in scene inputs

	void FMaterialCompiler::VertexNormal(const FString& ID, CMaterialGraphNode* Node)
	{
		if (RejectInUI(Node, "Vertex Normal"))
		{
			GetActiveChunk().Append("float3 " + ID + " = float3(0.0, 0.0, 1.0);\n");
			return;
		}
		GetActiveChunk().Append("float3 " + ID + " = WorldNormal.xyz;\n");
	}

	void FMaterialCompiler::VertexTangent(const FString& ID, CMaterialGraphNode* Node)
	{
		if (RejectInUI(Node, "Vertex Tangent"))
		{
			GetActiveChunk().Append("float3 " + ID + " = float3(1.0, 0.0, 0.0);\n");
			return;
		}
		// Input is the pixel stage's interpolant struct, and both stages declare WorldTangent.
		GetActiveChunk().Append("float3 " + ID + " = WorldTangent.xyz;\n");
	}

	void FMaterialCompiler::VertexBitangent(const FString& ID, CMaterialGraphNode* Node)
	{
		if (RejectInUI(Node, "Vertex Bitangent"))
		{
			GetActiveChunk().Append("float3 " + ID + " = float3(0.0, 1.0, 0.0);\n");
			return;
		}
		// WorldTangent's w carries the handedness sign the bitangent needs on mirrored UVs.
		GetActiveChunk().Append("float3 " + ID + " = cross(WorldNormal.xyz, WorldTangent.xyz) * WorldTangent.w;\n");
	}

	void FMaterialCompiler::VertexColor(const FString& ID, CMaterialGraphNode* Node)
	{
		if (RejectInUI(Node, "Vertex Color"))
		{
			GetActiveChunk().Append("float4 " + ID + " = float4(1.0, 1.0, 1.0, 1.0);\n");
			RegisterDeriv(ID, EDerivState::Zero);
			return;
		}
		GetActiveChunk().Append("float4 " + ID + " = VertexColor;\n");
		RegisterDeriv(ID, EDerivState::Valid, "VertexColor_DDX", "VertexColor_DDY", 4);
	}

	void FMaterialCompiler::TexCoords(const FString& ID, uint32 Index, CMaterialInput* Tiling, float UTiling, float VTiling,
	                                  CMaterialInput* Rotation, float RotationDegrees)
	{
		// Connected Tiling pin overrides the inline UTiling/VTiling defaults.
		FInputValue TilingValue = GetTypedInputValue(Tiling, "float2(" + Format("{}", UTiling) + ", " + Format("{}", VTiling) + ")");

		FString Scale = TilingValue.Value;

		// The unconnected default is already a float2 literal; only a connection needs widening.
		if (Tiling != nullptr && Tiling->HasConnection())
		{
			Scale += GetSwizzleForMask(TilingValue.Mask);

			// A mask narrows the connection, so it decides the width where there is one.
			const int32 MaskComponents = GetComponentCount(TilingValue.Mask);
			const int32 Components = MaskComponents > 0 ? MaskComponents : TilingValue.ComponentCount;

			if (Components <= 1)
			{
				// A scalar tiles both axes by the same amount, which is what tiling usually wants.
				Scale = "float2(" + Scale + ")";
			}
			else if (Components > 2)
			{
				Scale = "float2((" + Scale + ").xy)";
			}
		}

		// Every stage declares both sets, so an out-of-range index clamps rather than reading zero.
		const FString SetName = (Index >= 1) ? FString("UV1") : FString("UV0");

		// Rotation applies after tiling about the UV origin, matching KHR_texture_transform order.
		const bool bRotationConnected = (Rotation != nullptr && Rotation->HasConnection());
		FInputValue RotationValue = GetTypedInputValue(Rotation, Format("{}", Math::Radians(RotationDegrees)));
		const bool  bHasRotation  = bRotationConnected || RotationDegrees != 0.0f;

		if (!bHasRotation)
		{
			GetActiveChunk().Append("float2 " + ID + " = " + SetName + " * " + Scale + ";\n");
		}
		else
		{
			const FString Scaled = ID + "_Scaled";
			const FString Cos    = ID + "_Cos";
			const FString Sin    = ID + "_Sin";

			GetActiveChunk().Append("float2 " + Scaled + " = " + SetName + " * " + Scale + ";\n");
			GetActiveChunk().Append("float " + Cos + " = cos(" + RotationValue.Value + ");\n");
			GetActiveChunk().Append("float " + Sin + " = sin(" + RotationValue.Value + ");\n");
			GetActiveChunk().Append("float2 " + ID + " = float2("
			                      + Scaled + ".x * " + Cos + " - " + Scaled + ".y * " + Sin + ", "
			                      + Scaled + ".x * " + Sin + " + " + Scaled + ".y * " + Cos + ");\n");
		}

		// Without the chain rule the deferred pass sampled tiled materials several mips too fine.
		FInputValue UVSetValue;
		UVSetValue.Value = SetName;
		UVSetValue.Deriv = EDerivState::Valid;
		UVSetValue.DDX   = SetName + "_DDX";
		UVSetValue.DDY   = SetName + "_DDY";
		UVSetValue.ComponentCount = 2;

		const bool bScaleIsConstant = (Tiling == nullptr || !Tiling->HasConnection())
		                           || TilingValue.Deriv == EDerivState::Zero;

		// A uniform-driven rotation is still derivative-free, so only a per-pixel one forces a fallback.
		const bool bRotationIsConstant = !bRotationConnected || RotationValue.Deriv == EDerivState::Zero;

		if (!bScaleIsConstant || !bRotationIsConstant)
		{
			RegisterDeriv(ID, EDerivState::Unknown);
			return;
		}

		if (!bHasRotation)
		{
			RegisterScaledDeriv(ID, UVSetValue, Scale);
			return;
		}

		// Rotation is linear, so the same basis change applies to the gradients.
		const FString Cos = ID + "_Cos";
		const FString Sin = ID + "_Sin";

		auto RotateGradient = [&](const FString& Source) -> FString
		{
			const FString Scaled = "(" + Source + " * " + Scale + ")";
			return "float2(" + Scaled + ".x * " + Cos + " - " + Scaled + ".y * " + Sin + ", "
			                 + Scaled + ".x * " + Sin + " + " + Scaled + ".y * " + Cos + ")";
		};

		RegisterDeriv(ID, EDerivState::Valid,
		              RotateGradient(UVSetValue.DDX),
		              RotateGradient(UVSetValue.DDY),
		              2);
	}

	void FMaterialCompiler::Panner(CMaterialInput* UV, CMaterialInput* Time, CMaterialInput* Speed)
	{
		CMaterialExpression_Panner* PannerNode = UV->GetOwningNode<CMaterialExpression_Panner>();

		FInputValue UVValue = GetTypedInputValue(UV, "float2(UV0)");
		FInputValue TimeValue = GetTypedInputValue(Time, "GetTime()");
		FInputValue SpeedValue = GetTypedInputValue(Speed, "float2(" + Format("{}", PannerNode->SpeedX) + ", " + Format("{}", PannerNode->SpeedY) + ")");
		const FString OwningNode = UV->GetOwningNode()->GetNodeFullName();

		GetActiveChunk().Append("float2 " + OwningNode + " = " + UVValue.Value + " + " + SpeedValue.Value + " * " + TimeValue.Value + ";\n");

		// A pan is a translation, and panning must not change the mip.
		const bool bOffsetIsConstant = SpeedValue.Deriv == EDerivState::Zero
		                            && TimeValue.Deriv  == EDerivState::Zero;
		if (bOffsetIsConstant && UVValue.Deriv == EDerivState::Valid)
		{
			RegisterDeriv(OwningNode, EDerivState::Valid, UVValue.DDX, UVValue.DDY);
		}
		else if (bOffsetIsConstant && UVValue.Deriv == EDerivState::Zero)
		{
			RegisterDeriv(OwningNode, EDerivState::Zero);
		}
		else
		{
			RegisterDeriv(OwningNode, EDerivState::Unknown);
		}

		PannerNode->Output->SetInputType(EMaterialInputType::Float2);
		PannerNode->Output->SetComponentMask(EComponentMask::RG);
	}

	void FMaterialCompiler::RotateUV(CMaterialInput* UV, CMaterialInput* Center, CMaterialInput* Rotation)
	{
		FString OwningNode = UV->GetOwningNode()->GetNodeFullName();
		FInputValue UVValue = GetTypedInputValue(UV, "float2(UV0)");
		FInputValue CenterValue = GetTypedInputValue(Center, "float2(0.5, 0.5)");
		FInputValue RotValue = GetTypedInputValue(Rotation, 0.0f);

		GetActiveChunk().Append("float2 " + OwningNode + "_C = " + UVValue.Value + " - " + CenterValue.Value + ";\n");
		GetActiveChunk().Append("float  " + OwningNode + "_S = sin(" + RotValue.Value + ");\n");
		GetActiveChunk().Append("float  " + OwningNode + "_K = cos(" + RotValue.Value + ");\n");
		GetActiveChunk().Append("float2 " + OwningNode + " = float2("
			+ OwningNode + "_C.x * " + OwningNode + "_K - " + OwningNode + "_C.y * " + OwningNode + "_S, "
			+ OwningNode + "_C.x * " + OwningNode + "_S + " + OwningNode + "_C.y * " + OwningNode + "_K) + " + CenterValue.Value + ";\n");

		// A rotation is linear provided the angle and center are uniform, reusing the sin and cos locals.
		if (UVValue.Deriv == EDerivState::Valid
		 && RotValue.Deriv == EDerivState::Zero
		 && CenterValue.Deriv == EDerivState::Zero)
		{
			auto Rotate = [&](const FString& D)
			{
				return "float2(" + D + ".x * " + OwningNode + "_K - " + D + ".y * " + OwningNode + "_S, "
				                 + D + ".x * " + OwningNode + "_S + " + D + ".y * " + OwningNode + "_K)";
			};
			RegisterDeriv(OwningNode, EDerivState::Valid, Rotate(UVValue.DDX), Rotate(UVValue.DDY));
		}
		else if (UVValue.Deriv == EDerivState::Zero && RotValue.Deriv == EDerivState::Zero)
		{
			RegisterDeriv(OwningNode, EDerivState::Zero);
		}
		else
		{
			RegisterDeriv(OwningNode, EDerivState::Unknown);
		}

		SetOwningOutputType(UV, EMaterialInputType::Float2);
	}

	void FMaterialCompiler::TilingAndOffset(CMaterialInput* UV, CMaterialInput* Tiling, CMaterialInput* Offset)
	{
		FString OwningNode = UV->GetOwningNode()->GetNodeFullName();
		FInputValue UVValue = GetTypedInputValue(UV, "float2(UV0)");
		FInputValue TilingValue = GetTypedInputValue(Tiling, "float2(1.0, 1.0)");
		FInputValue OffsetValue = GetTypedInputValue(Offset, "float2(0.0, 0.0)");

		GetActiveChunk().Append("float2 " + OwningNode + " = " + UVValue.Value + " * " + TilingValue.Value + " + " + OffsetValue.Value + ";\n");

		// Affine in UV, provided the tiling and offset are themselves constant.
		if (TilingValue.Deriv == EDerivState::Zero && OffsetValue.Deriv == EDerivState::Zero)
		{
			RegisterScaledDeriv(OwningNode, UVValue, TilingValue.Value);
		}
		else
		{
			RegisterDeriv(OwningNode, EDerivState::Unknown);
		}

		SetOwningOutputType(UV, EMaterialInputType::Float2);
	}

	void FMaterialCompiler::FlipBookUV(CMaterialInput* UV, CMaterialInput* NumCols, CMaterialInput* NumRows, CMaterialInput* Time, CMaterialInput* FPS)
	{
		FString OwningNode = UV->GetOwningNode()->GetNodeFullName();
		FInputValue UVValue = GetTypedInputValue(UV, "float2(UV0)");
		FInputValue ColsValue = GetTypedInputValue(NumCols, 1.0f);
		FInputValue RowsValue = GetTypedInputValue(NumRows, 1.0f);
		FInputValue TimeValue = GetTypedInputValue(Time, "GetTime()");
		FInputValue FPSValue = GetTypedInputValue(FPS, 30.0f);

		GetActiveChunk().Append("float " + OwningNode + "_FN = floor((" + TimeValue.Value + ") * (" + FPSValue.Value + "));\n");
		GetActiveChunk().Append("float " + OwningNode + "_NF = max((" + ColsValue.Value + ") * (" + RowsValue.Value + "), 1.0);\n");
		GetActiveChunk().Append("float " + OwningNode + "_FI = fmod(" + OwningNode + "_FN, " + OwningNode + "_NF);\n");
		GetActiveChunk().Append("float " + OwningNode + "_CX = fmod(" + OwningNode + "_FI, max((" + ColsValue.Value + "), 1.0));\n");
		GetActiveChunk().Append("float " + OwningNode + "_CY = floor(" + OwningNode + "_FI / max((" + ColsValue.Value + "), 1.0));\n");
		GetActiveChunk().Append("float2 " + OwningNode + " = float2(((" + UVValue.Value + ").x + " + OwningNode + "_CX) / max((" + ColsValue.Value + "), 1.0), 1.0 - (((" + UVValue.Value + ").y + " + OwningNode + "_CY + 1.0) / max((" + RowsValue.Value + "), 1.0)));\n");
		SetOwningOutputType(UV, EMaterialInputType::Float2);
	}

	void FMaterialCompiler::ParallaxOcclusionMapping(CMaterialGraphNode* Node, int32 HeightTextureIndex, const FParallaxInputs& Inputs,
	                                                 CMaterialOutput* UVOut, CMaterialOutput* ShadowOut, CMaterialOutput* HeightOut)
	{
		const FString Prefix = GetCurrentInlinePrefix() + Node->GetNodeFullName();
		const FString UVVar     = Prefix + "_UV";
		const FString ShadowVar = Prefix + "_Shadow";
		const FString HeightVar = Prefix + "_Height";

		FInputValue UVValue = GetTypedInputValue(Inputs.UV, "float2(UV0)");
		FString     UVStr   = UVValue.ComponentCount >= 2 ? UVValue.Value + ".xy" : "float2(" + UVValue.Value + ")";

		// Every downstream node reads these through ResolvedVar, so a rejection must still compile.
		AddRaw("float2 " + UVVar + " = " + UVStr + ";\n");
		AddRaw("float " + ShadowVar + " = 1.0;\n");
		AddRaw("float " + HeightVar + " = 1.0;\n");

		if (UVOut)     UVOut->ResolvedVar     = UVVar;
		if (ShadowOut) ShadowOut->ResolvedVar = ShadowVar;
		if (HeightOut) HeightOut->ResolvedVar = HeightVar;

		// The vertex graph has no view ray or tangent frame, so the march would reference missing locals.
		if (CurrentStage != EMaterialCompileStage::Pixel)
		{
			EdNodeGraph::FError Error;
			Error.Node        = Node;
			Error.Name        = "Parallax Occlusion Mapping";
			Error.Description = "ParallaxOcclusionMapping is a pixel-stage node; it cannot be reached from World Position Offset.";
			AddError(Error);
			return;
		}

		// UI, PostProcess and LightFunction are fullscreen passes with no tangent frame and no view ray to displace along.
		const EMaterialType Domain = GetMaterialType();
		if (Domain == EMaterialType::UI || Domain == EMaterialType::PostProcess || Domain == EMaterialType::LightFunction)
		{
			EdNodeGraph::FError Error;
			Error.Node        = Node;
			Error.Name        = "Parallax Occlusion Mapping";
			Error.Description = "ParallaxOcclusionMapping needs a surface to displace; it is not available in UI, PostProcess or LightFunction materials.";
			AddError(Error);
			return;
		}

		if (HeightTextureIndex < 0)
		{
			if (!HasErrorForNode(Node))
			{
				EdNodeGraph::FError Error;
				Error.Node        = Node;
				Error.Name        = "Parallax Occlusion Mapping";
				Error.Description = "ParallaxOcclusionMapping needs a Height Map texture assigned.";
				AddError(Error);
			}
			return;
		}

		// A masked material also runs in the VisBuffer pre-pass, so the march is paid twice per pixel.
		if (IsMasked())
		{
			LOG_WARN("[Material] ParallaxOcclusionMapping in a MASKED material: the height-field march also runs "
			         "in the VisBuffer masked pre-pass, roughly doubling its cost. Prefer Opaque unless the "
			         "cutout is required.");
		}

		FInputValue ScaleValue     = GetTypedInputValue(Inputs.HeightScale, 0.05f);
		FInputValue MinValue       = GetTypedInputValue(Inputs.MinSamples, 8.0f);
		FInputValue MaxValue       = GetTypedInputValue(Inputs.MaxSamples, 32.0f);
		FInputValue LODValue       = GetTypedInputValue(Inputs.LODThreshold, 6.0f);
		FInputValue ShadowSamples  = GetTypedInputValue(Inputs.ShadowSamples, 0.0f);
		FInputValue ShadowSoftness = GetTypedInputValue(Inputs.ShadowSoftness, 1.0f);

		const FString TexStr = "GetMaterialTexture(MaterialIndex, " + Format("{}", HeightTextureIndex) + ")";

		AddRaw("FParallaxResult " + Prefix + "_R = ParallaxOcclusion(" + TexStr + ", SAMPLER_LINEAR_WRAP, "
			+ UVStr + ", normalize(GetCameraPosition() - WorldPosition), WorldNormal, WorldTangent, "
			+ "(" + ScaleValue.Value + "), (" + MinValue.Value + "), (" + MaxValue.Value + "), (" + LODValue.Value + "), "
			+ "UV0_DDX, UV0_DDY);\n");
		AddRaw(UVVar + " = " + Prefix + "_R.UV;\n");
		AddRaw(HeightVar + " = " + Prefix + "_R.Height;\n");

		// Opt-in, since it is a second march per pixel and an unused Shadow output should cost nothing.
		AddRaw("if ((" + ShadowSamples.Value + ") > 0.0 && LightData().bHasSun != 0u && " + Prefix + "_R.Weight > 0.0)\n");
		AddRaw("{\n");
		AddRaw("\t" + ShadowVar + " = ParallaxSelfShadow(" + TexStr + ", SAMPLER_LINEAR_WRAP, " + UVVar + ", "
			+ Prefix + "_R.Height, GetSunDirection(), WorldNormal, WorldTangent, (" + ScaleValue.Value + "), ("
			+ ShadowSamples.Value + "), (" + ShadowSoftness.Value + "), ParallaxMipLevel(" + TexStr + ", UV0_DDX, UV0_DDY));\n");
		// A surface faded to flat normal mapping must not still cast parallax shadows onto itself.
		AddRaw("\t" + ShadowVar + " = lerp(1.0, " + ShadowVar + ", " + Prefix + "_R.Weight);\n");
		AddRaw("}\n");
	}

	void FMaterialCompiler::TriplanarSample(const FString& ID, CMaterialGraphNode* Node, int32 TextureIndex,
	                                        const FTriplanarInputs& Inputs, FStringView SamplerName, bool bNormalMap)
	{
		// Downstream nodes bind by name, so every rejection below must still leave ID declared.
		const FString Neutral = bNormalMap ? FString("float4(0.5, 0.5, 1.0, 1.0)") : FString("float4(0.0, 0.0, 0.0, 1.0)");
		auto Reject = [&](const FString& Description)
		{
			AddRaw("float4 " + ID + " = " + Neutral + ";\n");
			RegisterDeriv(ID, EDerivState::Zero);
			if (HasErrorForNode(Node))
			{
				return;
			}
			EdNodeGraph::FError Error;
			Error.Node        = Node;
			Error.Name        = "Triplanar Sample";
			Error.Description = Description;
			AddError(Error);
		};

		const EMaterialType Domain = GetMaterialType();
		if (Domain == EMaterialType::UI || Domain == EMaterialType::PostProcess || Domain == EMaterialType::LightFunction)
		{
			Reject("TriplanarSample projects onto a surface; it is not available in UI, PostProcess or LightFunction materials.");
			return;
		}

		FString TextureStr;
		if (Inputs.TextureHandle != nullptr && Inputs.TextureHandle->HasConnection())
		{
			TextureStr = GetTypedInputValue(Inputs.TextureHandle, "0u").Value;
		}
		else if (TextureIndex >= 0)
		{
			TextureStr = "GetMaterialTexture(MaterialIndex, " + Format("{}", TextureIndex) + ")";
		}
		else
		{
			Reject("TriplanarSample needs a 2D texture assigned or a TextureHandle wired in, and a free material "
			       "texture slot.");
			return;
		}

		FInputValue PositionValue  = GetTypedInputValue(Inputs.Position, kAbsoluteWorldPosition);
		FInputValue NormalValue    = GetTypedInputValue(Inputs.Normal, "WorldNormal");
		FInputValue TilingValue    = GetTypedInputValue(Inputs.Tiling, 1.0f);
		FInputValue SharpnessValue = GetTypedInputValue(Inputs.Sharpness, 4.0f);

		auto AsFloat3 = [](const FString& Value, int32 ComponentCount)
		{
			return ComponentCount >= 3 ? Value + ".xyz" : "float3(" + Value + ")";
		};

		// The vertex lane has no screen footprint; zero gradients make SampleGrad read mip 0.
		FString PDdx = "float3(0.0, 0.0, 0.0)";
		FString PDdy = PDdx;
		if (LaneSamplesWithGradients())
		{
			if (!Inputs.Position->HasConnection())
			{
				PDdx = "WorldPosition_DDX";
				PDdy = "WorldPosition_DDY";
			}
			else if (PositionValue.Deriv == EDerivState::Valid)
			{
				PDdx = AsFloat3(PositionValue.DDX, PositionValue.ComponentCount);
				PDdy = AsFloat3(PositionValue.DDY, PositionValue.ComponentCount);
			}
			else if (PositionValue.Deriv == EDerivState::Unknown)
			{
				// World position's footprint is right for any position at world scale, and only mip choice is at stake.
				PDdx = "WorldPosition_DDX";
				PDdy = "WorldPosition_DDY";

				EdNodeGraph::FError Warning;
				Warning.Node        = Node;
				Warning.Name        = "Triplanar Gradient Fallback";
				Warning.Description = "TriplanarSample's Position ('" + PositionValue.Value + "') has no analytic "
				                      "derivative, so mips are chosen from World Position's footprint instead. That is "
				                      "correct for a world-scale position and too fine or too coarse otherwise.";
				AddWarning(Warning);
			}
		}

		const FString SamplerStr(SamplerName.GetData(), SamplerName.Len());
		const FString Args = TextureStr + ", " + SamplerStr + ", "
			+ AsFloat3(PositionValue.Value, PositionValue.ComponentCount) + ", " + PDdx + ", " + PDdy + ", "
			+ AsFloat3(NormalValue.Value, NormalValue.ComponentCount);
		const FString Tail = "(" + TilingValue.Value + "), (" + SharpnessValue.Value + "));\n";

		if (bNormalMap)
		{
			AddRaw("float4 " + ID + " = TriplanarSampleNormal(" + Args + ", WorldTangent, " + Tail);
		}
		else
		{
			AddRaw("float4 " + ID + " = TriplanarSample(" + Args + ", " + Tail);
		}
	}

	namespace
	{
		// The field is reached through the meshlet header, which only the surface pixel lane can resolve.
		bool RejectDistanceFieldNode(FMaterialCompiler& Compiler, CMaterialGraphNode* Node, const char* NodeName)
		{
			auto Fail = [&](const char* Reason)
			{
				EdNodeGraph::FError Error;
				Error.Node        = Node;
				Error.Name        = NodeName;
				Error.Description = Reason;
				Compiler.AddError(Error);
				return true;
			};

			if (Compiler.GetStage() != EMaterialCompileStage::Pixel)
			{
				return Fail("Mesh distance field nodes are pixel-stage; they cannot be reached from World Position Offset.");
			}

			if (Compiler.GetMaterialType() != EMaterialType::PBR)
			{
				return Fail("Mesh distance field nodes need a mesh instance; they are only available in Surface (PBR) materials.");
			}

			return false;
		}

		// Returns the variable-name prefix the caller appends to.
		FString EmitDistanceFieldPreamble(FMaterialCompiler& Compiler, CMaterialGraphNode* Node)
		{
			const FString Prefix = Compiler.GetCurrentInlinePrefix() + Node->GetNodeFullName();

			// Only the deferred template declares that local, and all three pixel templates share this chunk.
			Compiler.AddRaw("FGPUInstance " + Prefix + "_Inst = GetInstance(Input.InstanceIndex);\n");
			Compiler.AddRaw("float4x4 " + Prefix + "_M = " + Prefix + "_Inst.ModelMatrix;\n");
			Compiler.AddRaw("float4x4 " + Prefix + "_W2L = MakeInstanceWorldToLocal(" + Prefix + "_M);\n");
			Compiler.AddRaw("float3 " + Prefix + "_Scale = GetInstanceScale(" + Prefix + "_M);\n");
			Compiler.AddRaw("FDistanceFieldVolume " + Prefix + "_Vol = GetInstanceDistanceFieldVolume(" + Prefix + "_Inst);\n");

			return Prefix;
		}
	}

	void FMaterialCompiler::VirtualTextureSample(CMaterialGraphNode* Node, CTexture* Texture, CMaterialInput* Position, bool bObjectOrigin,
	                                             CMaterialOutput* RGBAOut, CMaterialOutput* RGBOut, CMaterialOutput* AlphaOut, CMaterialOutput* ValidOut)
	{
		const FString Prefix   = GetCurrentInlinePrefix() + Node->GetNodeFullName();
		const FString ValueVar = Prefix + "_Value";
		const FString RGBVar   = Prefix + "_RGB";
		const FString AlphaVar = Prefix + "_A";
		const FString ValidVar = Prefix + "_Valid";

		// Downstream nodes bind by ResolvedVar, so every output is declared before anything can bail.
		AddRaw("float4 " + ValueVar + " = float4(0.0, 0.0, 0.0, 0.0);\n");
		AddRaw("float " + ValidVar + " = 0.0;\n");
		if (RGBAOut)  RGBAOut->ResolvedVar  = ValueVar;
		if (RGBOut)   RGBOut->ResolvedVar   = RGBVar;
		if (AlphaOut) AlphaOut->ResolvedVar = AlphaVar;
		if (ValidOut) ValidOut->ResolvedVar = ValidVar;

		if (!RejectInUI(Node, "Virtual Texture Sample"))
		{
			const int32 Index = Texture != nullptr && Texture->GetResourceID() >= 0 ? BindTexture(Texture, Node) : Constants::kIndexNone;
			if (Index == Constants::kIndexNone)
			{
				EdNodeGraph::FError Error;
				Error.Node        = Node;
				Error.Name        = "Missing Virtual Texture";
				Error.Description = "Virtual Texture Sample has no runtime virtual texture assigned.";
				AddError(Error);
			}
			else
			{
				FString Default = kAbsoluteWorldPosition;
				const bool bPivot = bObjectOrigin && CurrentMaterialType == EMaterialType::PBR;
				if (bObjectOrigin && CurrentMaterialType == EMaterialType::PBR)
				{
					ObjectPosition(Prefix + "_Pivot", Node);
					Default = Prefix + "_Pivot";
				}
				const FInputValue PositionValue = GetTypedInputValue(Position, Default);
				const FString PositionStr = PositionValue.ComponentCount >= 3 ? PositionValue.Value + ".xyz" : "float3(" + PositionValue.Value + ")";
				AddRaw("FVirtualTextureSample " + Prefix + "_S = SampleVirtualTexture(GetMaterialTexture(MaterialIndex, " + Format("{}", Index) + "), ("
					+ (bPivot ? "WorldToRender(" + PositionStr + ")" : RenderPositionArg(Position, PositionStr)) + ").xz);\n");
				AddRaw(ValueVar + " = " + Prefix + "_S.Value;\n");
				AddRaw(ValidVar + " = " + Prefix + "_S.Valid;\n");
			}
		}

		AddRaw("float3 " + RGBVar + " = " + ValueVar + ".rgb;\n");
		AddRaw("float " + AlphaVar + " = " + ValueVar + ".a;\n");
		RegisterDeriv(ValueVar, EDerivState::Zero);
		RegisterDeriv(RGBVar, EDerivState::Zero);
		RegisterDeriv(AlphaVar, EDerivState::Zero);
		RegisterDeriv(ValidVar, EDerivState::Zero);
	}

	void FMaterialCompiler::MeshDistanceField(CMaterialGraphNode* Node, CMaterialInput* Position,
	                                          CMaterialOutput* DistanceOut, CMaterialOutput* GradientOut,
	                                          CMaterialOutput* ValidOut)
	{
		const FString Prefix       = GetCurrentInlinePrefix() + Node->GetNodeFullName();
		const FString DistanceVar  = Prefix + "_Distance";
		const FString GradientVar  = Prefix + "_Gradient";
		const FString ValidVar     = Prefix + "_Valid";

		// Downstream nodes bind by ResolvedVar, and a large default reads as nothing nearby.
		AddRaw("float " + DistanceVar + " = 1e6;\n");
		AddRaw("float3 " + GradientVar + " = float3(0.0, 0.0, 1.0);\n");
		AddRaw("float " + ValidVar + " = 0.0;\n");

		if (DistanceOut) DistanceOut->ResolvedVar = DistanceVar;
		if (GradientOut) GradientOut->ResolvedVar = GradientVar;
		if (ValidOut)    ValidOut->ResolvedVar    = ValidVar;

		if (RejectDistanceFieldNode(*this, Node, "Mesh Distance Field"))
		{
			return;
		}

		FInputValue PositionValue = GetTypedInputValue(Position, "WorldPosition");
		const FString PositionStr = PositionValue.ComponentCount >= 3
		                          ? PositionValue.Value + ".xyz"
		                          : "float3(" + PositionValue.Value + ")";

		EmitDistanceFieldPreamble(*this, Node);

		AddRaw("FDistanceFieldQuery " + Prefix + "_Q = QueryDistanceField(" + Prefix + "_Vol, "
			+ Prefix + "_W2L, " + Prefix + "_Scale, " + RenderPositionArg(Position, PositionStr) + ");\n");
		AddRaw(DistanceVar + " = " + Prefix + "_Q.Distance;\n");
		AddRaw(ValidVar + " = " + Prefix + "_Q.bValid ? 1.0 : 0.0;\n");
		// The gradient is zero on a saturated plateau, so keep the default and avoid a NaN downstream.
		AddRaw("if (any(" + Prefix + "_Q.Gradient != 0.0)) { " + GradientVar + " = " + Prefix + "_Q.Gradient; }\n");
	}

	void FMaterialCompiler::MeshDistanceFieldOcclusion(CMaterialGraphNode* Node, const FDistanceFieldOcclusionInputs& Inputs,
	                                                   int32 StepCount, CMaterialOutput* OcclusionOut)
	{
		const FString Prefix        = GetCurrentInlinePrefix() + Node->GetNodeFullName();
		const FString OcclusionVar  = Prefix + "_Occlusion";

		// 1 = fully unoccluded, which is the neutral value every AO consumer multiplies by.
		AddRaw("float " + OcclusionVar + " = 1.0;\n");
		if (OcclusionOut) OcclusionOut->ResolvedVar = OcclusionVar;

		if (RejectDistanceFieldNode(*this, Node, "Mesh Distance Field Occlusion"))
		{
			return;
		}

		// A masked material runs the whole pixel graph again in the pre-pass, so this is paid twice.
		if (IsMasked())
		{
			LOG_WARN("[Material] MeshDistanceFieldOcclusion in a MASKED material: the cone trace also runs in "
			         "the VisBuffer masked pre-pass, roughly doubling its cost.");
		}

		FInputValue NormalValue    = GetTypedInputValue(Inputs.Normal, "WorldNormal");
		FInputValue RadiusValue    = GetTypedInputValue(Inputs.Radius, 0.25f);
		FInputValue ConeValue      = GetTypedInputValue(Inputs.ConeAngle, 0.5f);
		FInputValue IntensityValue = GetTypedInputValue(Inputs.Intensity, 1.0f);

		const FString NormalStr = NormalValue.ComponentCount >= 3
		                        ? NormalValue.Value + ".xyz"
		                        : "float3(" + NormalValue.Value + ")";

		EmitDistanceFieldPreamble(*this, Node);

		AddRaw("if (" + Prefix + "_Vol.IsValid())\n");
		AddRaw("{\n");

		// A normal transforms by the transpose of object to world, whose rows are the model columns.
		AddRaw("\tfloat3 " + Prefix + "_LP = mul(" + Prefix + "_W2L, float4(WorldPosition, 1.0)).xyz;\n");
		AddRaw("\tfloat3 " + Prefix + "_NW = normalize(" + NormalStr + ");\n");
		AddRaw("\tfloat3 " + Prefix + "_LN = normalize(float3("
			"dot(float3(" + Prefix + "_M[0][0], " + Prefix + "_M[1][0], " + Prefix + "_M[2][0]), " + Prefix + "_NW), "
			"dot(float3(" + Prefix + "_M[0][1], " + Prefix + "_M[1][1], " + Prefix + "_M[2][1]), " + Prefix + "_NW), "
			"dot(float3(" + Prefix + "_M[0][2], " + Prefix + "_M[1][2], " + Prefix + "_M[2][2]), " + Prefix + "_NW)));\n");

		// Authored as a fraction of the volume extent, so one value works on a prop and a building alike.
		AddRaw("\tfloat " + Prefix + "_R = max(" + RadiusValue.Value + ", 0.0) * "
			"max(max(" + Prefix + "_Vol.VolumeSize.x, " + Prefix + "_Vol.VolumeSize.y), " + Prefix + "_Vol.VolumeSize.z);\n");

		// The field is 0 AT the surface, so a cone starting there reads full occlusion and never recovers.
		AddRaw("\tfloat3 " + Prefix + "_Start = " + Prefix + "_LP + " + Prefix + "_LN * (" + Prefix + "_Vol.MaxDistance * 0.05);\n");

		AddRaw("\tfloat " + Prefix + "_Vis = DistanceFieldConeOcclusion(" + Prefix + "_Vol, " + Prefix + "_Start, "
			+ Prefix + "_LN, " + Prefix + "_R, max(" + ConeValue.Value + ", 0.01), " + Format("{}", StepCount) + ");\n");
		AddRaw("\t" + OcclusionVar + " = saturate(lerp(1.0, " + Prefix + "_Vis, saturate(" + IntensityValue.Value + ")));\n");
		AddRaw("}\n");
	}

	void FMaterialCompiler::MeshDistanceFieldThickness(CMaterialGraphNode* Node, CMaterialInput* Normal,
	                                                   CMaterialInput* MaxDistance, int32 StepCount,
	                                                   CMaterialOutput* ThicknessOut, CMaterialOutput* NormalizedOut)
	{
		const FString Prefix         = GetCurrentInlinePrefix() + Node->GetNodeFullName();
		const FString ThicknessVar   = Prefix + "_Thickness";
		const FString NormalizedVar  = Prefix + "_Normalized";

		AddRaw("float " + ThicknessVar + " = 0.0;\n");
		AddRaw("float " + NormalizedVar + " = 0.0;\n");

		if (ThicknessOut)  ThicknessOut->ResolvedVar  = ThicknessVar;
		if (NormalizedOut) NormalizedOut->ResolvedVar = NormalizedVar;

		if (RejectDistanceFieldNode(*this, Node, "Mesh Distance Field Thickness"))
		{
			return;
		}

		FInputValue NormalValue = GetTypedInputValue(Normal, "WorldNormal");
		FInputValue MaxValue    = GetTypedInputValue(MaxDistance, 0.5f);

		const FString NormalStr = NormalValue.ComponentCount >= 3
		                        ? NormalValue.Value + ".xyz"
		                        : "float3(" + NormalValue.Value + ")";

		EmitDistanceFieldPreamble(*this, Node);

		AddRaw("if (" + Prefix + "_Vol.IsValid() && !" + Prefix + "_Vol.bTwoSided)\n");
		AddRaw("{\n");
		AddRaw("\tfloat3 " + Prefix + "_LP = mul(" + Prefix + "_W2L, float4(WorldPosition, 1.0)).xyz;\n");
		AddRaw("\tfloat3 " + Prefix + "_NW = normalize(" + NormalStr + ");\n");
		AddRaw("\tfloat3 " + Prefix + "_LN = normalize(float3("
			"dot(float3(" + Prefix + "_M[0][0], " + Prefix + "_M[1][0], " + Prefix + "_M[2][0]), " + Prefix + "_NW), "
			"dot(float3(" + Prefix + "_M[0][1], " + Prefix + "_M[1][1], " + Prefix + "_M[2][1]), " + Prefix + "_NW), "
			"dot(float3(" + Prefix + "_M[0][2], " + Prefix + "_M[1][2], " + Prefix + "_M[2][2]), " + Prefix + "_NW)));\n");

		// Max March is a fraction of the volume extent, same convention as the occlusion radius.
		AddRaw("\tfloat " + Prefix + "_Max = max(" + MaxValue.Value + ", 0.0) * "
			"max(max(" + Prefix + "_Vol.VolumeSize.x, " + Prefix + "_Vol.VolumeSize.y), " + Prefix + "_Vol.VolumeSize.z);\n");

		AddRaw("\t" + ThicknessVar + " = DistanceFieldThickness(" + Prefix + "_Vol, " + Prefix + "_LP, "
			+ Prefix + "_LN, " + Prefix + "_Max, " + Prefix + "_Scale, " + Format("{}", StepCount) + ");\n");

		// Normalized in WORLD units, so the output is usable without the material knowing the mesh size.
		AddRaw("\t" + NormalizedVar + " = saturate(" + ThicknessVar + " / max(LocalDistanceToWorld("
			+ Prefix + "_Max, " + Prefix + "_Scale), 1e-4));\n");
		AddRaw("}\n");
	}

	void FMaterialCompiler::WindAnimation(CMaterialGraphNode* Node, const FWindInputs& Inputs, int32 Octaves,
	                                      bool bLODGate, float GlobalWindReference, CMaterialOutput* OffsetOut,
	                                      CMaterialOutput* WeightOut, CMaterialOutput* NoiseOut)
	{
		const FString Prefix    = GetCurrentInlinePrefix() + Node->GetNodeFullName();
		const FString OffsetVar = Prefix + "_Offset";
		const FString WeightVar = Prefix + "_Weight";
		const FString NoiseVar  = Prefix + "_Noise";

		// Downstream nodes bind by ResolvedVar, and zero offset and weight is exactly no wind.
		AddRaw("float3 " + OffsetVar + " = float3(0.0, 0.0, 0.0);\n");
		AddRaw("float " + WeightVar + " = 0.0;\n");
		AddRaw("float " + NoiseVar + " = 0.0;\n");

		if (OffsetOut) OffsetOut->ResolvedVar = OffsetVar;
		if (WeightOut) WeightOut->ResolvedVar = WeightVar;
		if (NoiseOut)  NoiseOut->ResolvedVar  = NoiseVar;

		// Only World Position Offset consumes this, so a pixel pin would burn the octave sum per pixel.
		if (CurrentStage != EMaterialCompileStage::Vertex)
		{
			EdNodeGraph::FError Error;
			Error.Node        = Node;
			Error.Name        = "Wind Animation";
			Error.Description = "WindAnimation is a vertex-stage node; connect its Offset to World Position Offset. "
			                    "It cannot be reached from the pixel outputs.";
			AddError(Error);
			return;
		}

		FInputValue PositionValue   = GetTypedInputValue(Inputs.Position, "WorldPosition");
		FInputValue DirectionValue  = GetTypedInputValue(Inputs.Direction, "float3(1.0, 0.0, 0.0)");
		FInputValue StrengthValue   = GetTypedInputValue(Inputs.Strength, 0.25f);
		FInputValue SpeedValue      = GetTypedInputValue(Inputs.Speed, 1.0f);
		FInputValue FrequencyValue  = GetTypedInputValue(Inputs.Frequency, 0.15f);
		FInputValue LacunarityValue = GetTypedInputValue(Inputs.Lacunarity, 2.1f);
		FInputValue GainValue       = GetTypedInputValue(Inputs.Gain, 0.5f);
		FInputValue MaskValue       = GetTypedInputValue(Inputs.Mask, 1.0f);
		FInputValue PhaseValue      = GetTypedInputValue(Inputs.Phase, 0.0f);
		FInputValue GustinessValue  = GetTypedInputValue(Inputs.Gustiness, 0.5f);
		FInputValue FadeStartValue  = GetTypedInputValue(Inputs.FadeStart, 150.0f);
		FInputValue FadeEndValue    = GetTypedInputValue(Inputs.FadeEnd, 300.0f);

		const FString PositionStr = PositionValue.ComponentCount >= 3
		                          ? PositionValue.Value + ".xyz"
		                          : "float3(" + PositionValue.Value + ")";
		const FString DirectionStr = DirectionValue.ComponentCount >= 3
		                           ? DirectionValue.Value + ".xyz"
		                           : "float3(" + DirectionValue.Value + ")";

		AddRaw("float3 " + Prefix + "_P = " + RenderPositionArg(Inputs.Position, PositionStr) + ";\n");

		// The weather's gusts already ride in its speed, so the node's own gust envelope stays out of the way.
		FString WindDirectionStr = DirectionStr;
		FString WindStrengthStr  = "(" + StrengthValue.Value + ")";
		FString WindGustStr      = "(" + GustinessValue.Value + ")";
		if (GlobalWindReference > 0.0f)
		{
			constexpr float kMaxGlobalWindRatio = 4.0f;
			AddRaw("FGlobalWind " + Prefix + "_G = SampleGlobalWind(" + Prefix + "_P);\n");
			WindDirectionStr = Prefix + "_G.Direction";
			WindStrengthStr  = "((" + StrengthValue.Value + ") * min(" + Prefix + "_G.Speed / " + Format("{:.4f}", GlobalWindReference)
			                 + ", " + Format("{:.1f}", kMaxGlobalWindRatio) + "))";
			WindGustStr      = "0.0";
		}

		// Off, the weight is a literal, so the distance test folds away instead of leaving a dead compare.
		const FString LODWeightStr = bLODGate
			? "WindLODWeight(" + Prefix + "_P, (" + FadeStartValue.Value + "), (" + FadeEndValue.Value + "))"
			: FString("1.0");

		AddRaw("FWindResult " + Prefix + "_W = ComputeWind(" + Prefix + "_P, " + WindDirectionStr + ", "
			+ WindStrengthStr + ", (" + SpeedValue.Value + "), (" + FrequencyValue.Value + "), "
			+ "(" + LacunarityValue.Value + "), (" + GainValue.Value + "), " + Format("{}", Octaves) + ", "
			+ "(" + MaskValue.Value + "), (" + PhaseValue.Value + "), " + WindGustStr + ", "
			+ LODWeightStr + ");\n");

		AddRaw(OffsetVar + " = " + Prefix + "_W.Offset;\n");
		AddRaw(WeightVar + " = " + Prefix + "_W.Weight;\n");
		AddRaw(NoiseVar + " = " + Prefix + "_W.Noise;\n");
	}

	void FMaterialCompiler::MetallicFlakes(CMaterialGraphNode* Node, CMaterialInput* Position, CMaterialInput* Size, CMaterialInput* Tilt,
	                                       CMaterialOutput* NormalOut, CMaterialOutput* GlintOut, CMaterialOutput* VisibilityOut)
	{
		const FString Prefix        = GetCurrentInlinePrefix() + Node->GetNodeFullName();
		const FString NormalVar     = Prefix + "_Normal";
		const FString GlintVar      = Prefix + "_Glint";
		const FString VisibilityVar = Prefix + "_Visibility";

		// A flat normal and no flakes, so downstream nodes still bind if this node errors out below.
		AddRaw("float3 " + NormalVar + " = float3(0.5, 0.5, 1.0);\n");
		AddRaw("float " + GlintVar + " = 0.0;\n");
		AddRaw("float " + VisibilityVar + " = 0.0;\n");
		if (NormalOut)     NormalOut->ResolvedVar     = NormalVar;
		if (GlintOut)      GlintOut->ResolvedVar      = GlintVar;
		if (VisibilityOut) VisibilityOut->ResolvedVar = VisibilityVar;

		if (RejectInUI(Node, "Metallic Flakes"))
		{
			return;
		}
		if (CurrentStage == EMaterialCompileStage::Vertex)
		{
			EdNodeGraph::FError Error;
			Error.Node        = Node;
			Error.Name        = "Metallic Flakes";
			Error.Description = "Metallic Flakes needs pixel derivatives, so it only works in the pixel stage. Connect its Normal "
			                    "to Bottom Normal rather than to anything reaching World Position Offset.";
			AddError(Error);
			return;
		}

		const FString SizeStr = ValueAsWidth(GetTypedInputValue(Size, 0.001f), 1);
		const FString TiltStr = ValueAsWidth(GetTypedInputValue(Tilt, 0.5f), 1);

		FString P;
		FString Ddx = "WorldPosition_DDX";
		FString Ddy = "WorldPosition_DDY";
		if (Position->HasConnection())
		{
			const FInputValue PositionValue = GetTypedInputValue(Position, "WorldPosition");
			P = ValueAsWidth(PositionValue, 3);
			// Without a derivative the footprint falls back to the world position's, right whenever Position is in meters.
			if (PositionValue.Deriv == EDerivState::Valid)
			{
				FInputValue Derivative = PositionValue;
				Derivative.Value = PositionValue.DDX;
				Ddx = ValueAsWidth(Derivative, 3);
				Derivative.Value = PositionValue.DDY;
				Ddy = ValueAsWidth(Derivative, 3);
			}
		}
		else if (CurrentMaterialType == EMaterialType::PBR)
		{
			// Object space, so the flakes ride along with a moving or animated mesh.
			const FString W2L = Prefix + "_W2L";
			AddRaw("float4x4 " + W2L + " = MakeInstanceWorldToLocal(" + EmitInstanceModelMatrix(Prefix) + ");\n");
			P   = "mul(" + W2L + ", float4(WorldPosition, 1.0)).xyz";
			Ddx = "mul(" + W2L + ", float4(WorldPosition_DDX, 0.0)).xyz";
			Ddy = "mul(" + W2L + ", float4(WorldPosition_DDY, 0.0)).xyz";
		}
		else
		{
			P = "WorldPosition";
		}

		const FString FlakesVar = Prefix + "_F";
		AddRaw("FMetallicFlakes " + FlakesVar + " = EvaluateMetallicFlakes(" + P + ", " + Ddx + ", " + Ddy + ", "
			+ SizeStr + ", " + TiltStr + ");\n");
		AddRaw(NormalVar + " = " + FlakesVar + ".Normal;\n");
		AddRaw(GlintVar + " = " + FlakesVar + ".Glint;\n");
		AddRaw(VisibilityVar + " = " + FlakesVar + ".Visibility;\n");
	}

	void FMaterialCompiler::GlobalWind(CMaterialGraphNode* Node, CMaterialInput* Position, CMaterialOutput* DirectionOut, CMaterialOutput* SpeedOut,
	                                   CMaterialOutput* GustOut, CMaterialOutput* ShelterOut, CMaterialOutput* VelocityOut)
	{
		const FString Prefix       = GetCurrentInlinePrefix() + Node->GetNodeFullName();
		const FString DirectionVar = Prefix + "_Direction";
		const FString SpeedVar     = Prefix + "_Speed";
		const FString GustVar      = Prefix + "_Gust";
		const FString ShelterVar   = Prefix + "_Shelter";
		const FString VelocityVar  = Prefix + "_Velocity";

		if (DirectionOut) DirectionOut->ResolvedVar = DirectionVar;
		if (SpeedOut)     SpeedOut->ResolvedVar     = SpeedVar;
		if (GustOut)      GustOut->ResolvedVar      = GustVar;
		if (ShelterOut)   ShelterOut->ResolvedVar   = ShelterVar;
		if (VelocityOut)  VelocityOut->ResolvedVar  = VelocityVar;

		// Still air, which is also what a UI material gets since it has no scene to read.
		GetActiveChunk().Append("float3 " + DirectionVar + " = float3(1.0, 0.0, 0.0);\n");
		GetActiveChunk().Append("float " + SpeedVar + " = 0.0;\n");
		GetActiveChunk().Append("float " + GustVar + " = 0.0;\n");
		GetActiveChunk().Append("float " + ShelterVar + " = 0.0;\n");
		GetActiveChunk().Append("float3 " + VelocityVar + " = float3(0.0, 0.0, 0.0);\n");
		if (RejectInUI(Node, "Global Wind"))
		{
			return;
		}

		const FInputValue PositionValue = GetTypedInputValue(Position, "WorldPosition");
		const FString PositionStr = PositionValue.ComponentCount >= 3
		                          ? PositionValue.Value + ".xyz"
		                          : "float3(" + PositionValue.Value + ")";

		GetActiveChunk().Append("FGlobalWind " + Prefix + "_W = SampleGlobalWind(" + RenderPositionArg(Position, PositionStr) + ");\n");
		GetActiveChunk().Append(DirectionVar + " = " + Prefix + "_W.Direction;\n");
		GetActiveChunk().Append(SpeedVar + " = " + Prefix + "_W.Speed;\n");
		GetActiveChunk().Append(GustVar + " = " + Prefix + "_W.Gust;\n");
		GetActiveChunk().Append(ShelterVar + " = " + Prefix + "_W.Shelter;\n");
		GetActiveChunk().Append(VelocityVar + " = " + Prefix + "_W.Velocity;\n");
	}

	void FMaterialCompiler::PolarCoordinates(CMaterialInput* UV, CMaterialInput* Center)
	{
		FString OwningNode = UV->GetOwningNode()->GetNodeFullName();
		FInputValue UVValue = GetTypedInputValue(UV, "float2(UV0)");
		FInputValue CenterValue = GetTypedInputValue(Center, "float2(0.5, 0.5)");

		GetActiveChunk().Append("float2 " + OwningNode + "_D = " + UVValue.Value + " - " + CenterValue.Value + ";\n");
		GetActiveChunk().Append("float2 " + OwningNode + " = float2(length(" + OwningNode + "_D), atan2(" + OwningNode + "_D.y, " + OwningNode + "_D.x) / 6.2831853 + 0.5);\n");
		SetOwningOutputType(UV, EMaterialInputType::Float2);
	}

	void FMaterialCompiler::TwirlUV(CMaterialInput* UV, CMaterialInput* Center, CMaterialInput* Strength)
	{
		FString OwningNode = UV->GetOwningNode()->GetNodeFullName();
		FInputValue UVValue = GetTypedInputValue(UV, "float2(UV0)");
		FInputValue CenterValue = GetTypedInputValue(Center, "float2(0.5, 0.5)");
		FInputValue StrengthValue = GetTypedInputValue(Strength, 1.0f);

		GetActiveChunk().Append("float2 " + OwningNode + "_O = " + UVValue.Value + " - " + CenterValue.Value + ";\n");
		GetActiveChunk().Append("float  " + OwningNode + "_R = length(" + OwningNode + "_O);\n");
		GetActiveChunk().Append("float  " + OwningNode + "_A = atan2(" + OwningNode + "_O.y, " + OwningNode + "_O.x) + " + StrengthValue.Value + " * " + OwningNode + "_R;\n");
		GetActiveChunk().Append("float2 " + OwningNode + " = " + CenterValue.Value + " + float2(cos(" + OwningNode + "_A), sin(" + OwningNode + "_A)) * " + OwningNode + "_R;\n");
		SetOwningOutputType(UV, EMaterialInputType::Float2);
	}

	void FMaterialCompiler::WorldPos(const FString& ID, bool bCameraRelative, bool bExcludeOffsets, CMaterialGraphNode* Node)
	{
		if (RejectInUI(Node, "World Position"))
		{
			GetActiveChunk().Append("float3 " + ID + " = float3(0.0, 0.0, 0.0);\n");
			RegisterDeriv(ID, EDerivState::Zero);
			return;
		}

		const FString Source = bExcludeOffsets ? FString("WorldPositionExcludingOffsets") : FString("WorldPosition");

		// The camera position is frame-uniform, so subtracting it leaves the screen-space derivative alone.
		const FString Value = bCameraRelative ? Source + " - GetCameraPosition()" : "RenderToWorld(" + Source + ")";
		GetActiveChunk().Append("float3 " + ID + " = " + Value + ";\n");

		// Every pixel template declares this pair, exact in the deferred lane and ddx/ddy in the forward ones.
		RegisterDeriv(ID, EDerivState::Valid, Source + "_DDX", Source + "_DDY", 3);
	}

	void FMaterialCompiler::CameraPos(const FString& ID, CMaterialGraphNode* Node)
	{
		if (RejectInUI(Node, "Camera Position"))
		{
			GetActiveChunk().Append("float3 " + ID + " = float3(0.0, 0.0, 0.0);\n");
			return;
		}
		GetActiveChunk().Append("float3 " + ID + " = RenderToWorld(GetCameraPosition());\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	FString FMaterialCompiler::EmitInstanceModelMatrix(const FString& ID)
	{
		const FString MatrixVar = ID + "_M";

		// Only the deferred template declares an Inst local, so the pixel lane resolves from the index.
		const FString Source = (CurrentStage == EMaterialCompileStage::Vertex)
		                     ? FString("Inst.ModelMatrix")
		                     : FString("GetInstance(Input.InstanceIndex).ModelMatrix");

		// ObjectScale reads it three times, and each pixel-lane reference would re-fetch through a BDA load.
		GetActiveChunk().Append("float4x4 " + MatrixVar + " = " + Source + ";\n");
		return MatrixVar;
	}

	void FMaterialCompiler::ObjectScale(const FString& ID, CMaterialGraphNode* Node)
	{
		// Only PBR surface passes carry the per-instance FGPUInstance; others get a neutral 1.
		if (RejectInUI(Node, "Object Scale") || CurrentMaterialType != EMaterialType::PBR)
		{
			GetActiveChunk().Append("float3 " + ID + " = float3(1.0, 1.0, 1.0);\n");
			return;
		}

		const FString M = EmitInstanceModelMatrix(ID);

		// Scale = world-space length of each basis column of the object->world matrix.
		GetActiveChunk().Append(
			"float3 " + ID + " = float3("
			"length(mul(" + M + ", float4(1.0, 0.0, 0.0, 0.0)).xyz), "
			"length(mul(" + M + ", float4(0.0, 1.0, 0.0, 0.0)).xyz), "
			"length(mul(" + M + ", float4(0.0, 0.0, 1.0, 0.0)).xyz));\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	void FMaterialCompiler::ObjectPosition(const FString& ID, CMaterialGraphNode* Node)
	{
		if (RejectInUI(Node, "Object Position") || CurrentMaterialType != EMaterialType::PBR)
		{
			GetActiveChunk().Append("float3 " + ID + " = float3(0.0, 0.0, 0.0);\n");
			return;
		}

		const FString M = EmitInstanceModelMatrix(ID);
		GetActiveChunk().Append("float3 " + ID + " = RenderToWorld(mul(" + M + ", float4(0.0, 0.0, 0.0, 1.0)).xyz);\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	// Same lane split as EmitInstanceModelMatrix, since only the deferred pixel template declares Inst.
	FString FMaterialCompiler::EmitInstanceMeshletHeader(const FString& ID)
	{
		const FString HeaderVar = ID + "_H";

		const FString Slot = (CurrentStage == EMaterialCompileStage::Vertex)
		                   ? FString("Inst.MeshletHeaderSlot")
		                   : FString("GetInstance(Input.InstanceIndex).MeshletHeaderSlot");

		GetActiveChunk().Append("FMeshletHeader* " + HeaderVar + " = MeshletHeaders().At(" + Slot + ");\n");
		return HeaderVar;
	}

	void FMaterialCompiler::LocalBounds(CMaterialGraphNode* Node, CMaterialOutput* HalfExtentsOut,
	                                    CMaterialOutput* FullExtentsOut, CMaterialOutput* MinOut, CMaterialOutput* MaxOut)
	{
		const FString Prefix  = GetCurrentInlinePrefix() + Node->GetNodeFullName();
		const FString MinVar  = Prefix + "_Min";
		const FString MaxVar  = Prefix + "_Max";
		const FString FullVar = Prefix + "_Full";
		const FString HalfVar = Prefix + "_Half";

		if (MinOut)         MinOut->ResolvedVar         = MinVar;
		if (MaxOut)         MaxOut->ResolvedVar         = MaxVar;
		if (FullExtentsOut) FullExtentsOut->ResolvedVar = FullVar;
		if (HalfExtentsOut) HalfExtentsOut->ResolvedVar = HalfVar;

		// A unit box centered on the origin, so a graph dividing by the extents still divides by 1.
		GetActiveChunk().Append("float3 " + MinVar + " = float3(-0.5, -0.5, -0.5);\n");
		GetActiveChunk().Append("float3 " + MaxVar + " = float3(0.5, 0.5, 0.5);\n");

		// Only the surface passes carry a mesh instance, and the null header reads as a degenerate box.
		if (!RejectInUI(Node, "Local Bounds") && CurrentMaterialType == EMaterialType::PBR)
		{
			const FString Header = EmitInstanceMeshletHeader(Prefix);
			GetActiveChunk().Append("float3 " + Prefix + "_BMin = " + Header + "->LocalBoundsMin;\n");
			GetActiveChunk().Append("float3 " + Prefix + "_BMax = " + Header + "->LocalBoundsMax;\n");
			GetActiveChunk().Append("if (all(" + Prefix + "_BMax > " + Prefix + "_BMin)) { "
				+ MinVar + " = " + Prefix + "_BMin; " + MaxVar + " = " + Prefix + "_BMax; }\n");
		}

		GetActiveChunk().Append("float3 " + FullVar + " = " + MaxVar + " - " + MinVar + ";\n");
		GetActiveChunk().Append("float3 " + HalfVar + " = " + FullVar + " * 0.5;\n");
	}

	void FMaterialCompiler::TransformPosition(const FString& ID, CMaterialGraphNode* Node, CMaterialInput* Position,
	                                          EMaterialCoordinateSpace SourceSpace, EMaterialCoordinateSpace DestinationSpace)
	{
		const FInputValue PositionValue = GetTypedInputValue(Position, kAbsoluteWorldPosition);
		const FString Source = PositionValue.ComponentCount >= 3
		                     ? PositionValue.Value + ".xyz"
		                     : "float3(" + PositionValue.Value + ")";

		SetOwningOutputType(Position, EMaterialInputType::Float3);

		if (SourceSpace == DestinationSpace)
		{
			GetActiveChunk().Append("float3 " + ID + " = " + Source + ";\n");
			return;
		}

		const bool bNeedsInstance = SourceSpace == EMaterialCoordinateSpace::Local
		                         || DestinationSpace == EMaterialCoordinateSpace::Local;

		// The camera legs need the scene view, which the UI brush pass has no equivalent of.
		bool bHasScene = !RejectInUI(Node, "Transform Position");

		if (bNeedsInstance && bHasScene && CurrentMaterialType != EMaterialType::PBR)
		{
			EdNodeGraph::FError Error;
			Error.Node        = Node;
			Error.Name        = "Transform Position";
			Error.Description = "Local space needs a mesh instance, so it is only available in Surface (PBR) "
			                    "materials. The position passes through unchanged.";
			AddError(Error);
			bHasScene = false;
		}

		if (!bHasScene)
		{
			GetActiveChunk().Append("float3 " + ID + " = " + Source + ";\n");
			return;
		}

		const FString ModelMatrix = bNeedsInstance ? EmitInstanceModelMatrix(ID) : FString();

		FString ToWorld;
		switch (SourceSpace)
		{
		case EMaterialCoordinateSpace::Local: ToWorld = "mul(" + ModelMatrix + ", float4(" + Source + ", 1.0)).xyz"; break;
		case EMaterialCoordinateSpace::View:  ToWorld = "mul(GetInverseCameraView(), float4(" + Source + ", 1.0)).xyz"; break;
		default:                              ToWorld = RenderPositionArg(Position, Source); break;
		}

		const FString WorldVar = ID + "_W";
		GetActiveChunk().Append("float3 " + WorldVar + " = " + ToWorld + ";\n");

		FString FromWorld;
		switch (DestinationSpace)
		{
		case EMaterialCoordinateSpace::Local:
			GetActiveChunk().Append("float4x4 " + ID + "_W2L = MakeInstanceWorldToLocal(" + ModelMatrix + ");\n");
			FromWorld = "mul(" + ID + "_W2L, float4(" + WorldVar + ", 1.0)).xyz";
			break;
		case EMaterialCoordinateSpace::View:
			FromWorld = "mul(GetCameraView(), float4(" + WorldVar + ", 1.0)).xyz";
			break;
		default:
			FromWorld = "RenderToWorld(" + WorldVar + ")";
			break;
		}

		GetActiveChunk().Append("float3 " + ID + " = " + FromWorld + ";\n");
	}

	void FMaterialCompiler::EntityID(const FString& ID)
	{
		GetActiveChunk().Append("float " + ID + " = float(EntityID);\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	void FMaterialCompiler::Time(const FString& ID)
	{
		GetActiveChunk().Append("float " + ID + " = GetTime();\n");
		// GetTime() is frame-uniform, so its screen-space derivative is zero.
		RegisterDeriv(ID, EDerivState::Zero);
	}

	void FMaterialCompiler::ScreenPosition(const FString& ID, bool bRaw)
	{
		if (bRaw)
		{
			GetActiveChunk().Append("float2 " + ID + " = Input.Position.xy;\n");
		}
		else
		{
			GetActiveChunk().Append("float2 " + ID + " = Input.Position.xy / max(float2(GetScreenSize()), float2(1.0, 1.0));\n");
		}
		if (bRaw)
		{
			RegisterDeriv(ID, EDerivState::Valid, "float2(1.0, 0.0)", "float2(0.0, 1.0)", 2);
		}
		else
		{
			RegisterDeriv(ID, EDerivState::Valid, "float2(1.0 / max(float(GetScreenSize().x), 1.0), 0.0)", "float2(0.0, 1.0 / max(float(GetScreenSize().y), 1.0))", 2);
		}
		}

	void FMaterialCompiler::ViewDirection(const FString& ID, CMaterialGraphNode* Node)
	{
		if (RejectInUI(Node, "View Direction"))
		{
			GetActiveChunk().Append("float3 " + ID + " = float3(0.0, 0.0, 1.0);\n");
			return;
		}
		GetActiveChunk().Append("float3 " + ID + " = normalize(GetCameraPosition() - WorldPosition);\n");
	}

	void FMaterialCompiler::ReflectionVector(const FString& ID, CMaterialGraphNode* Node)
	{
		if (RejectInUI(Node, "Reflection Vector"))
		{
			GetActiveChunk().Append("float3 " + ID + " = float3(0.0, 0.0, 1.0);\n");
			return;
		}
		GetActiveChunk().Append("float3 " + ID + " = reflect(-normalize(GetCameraPosition() - WorldPosition), normalize(WorldNormal.xyz));\n");
	}

	void FMaterialCompiler::FragmentDepth(const FString& ID, bool bLinear, CMaterialGraphNode* Node)
	{
		if (RejectInUI(Node, "Fragment Depth"))
		{
			GetActiveChunk().Append("float " + ID + " = 0.0;\n");
			return;
		}
		if (bLinear)
		{
			GetActiveChunk().Append("float " + ID + " = abs(ViewPosition.z);\n");
		}
		else
		{
			GetActiveChunk().Append("float " + ID + " = Input.Position.z;\n");
		}
	}

	void FMaterialCompiler::ViewportSize(const FString& ID)
	{
		GetActiveChunk().Append("float2 " + ID + " = float2(GetScreenSize());\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	void FMaterialCompiler::AspectRatio(const FString& ID)
	{
		GetActiveChunk().Append("float " + ID + " = float(GetScreenSize().x) / max(float(GetScreenSize().y), 1.0);\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	// Other domains have no such binding, so emit a graph error rather than a shader that fails to link.
	bool FMaterialCompiler::RequirePostProcess(const FString& ID, CMaterialInput* UV, const char* NodeName, const char* Type, const char* Fallback)
	{
		if (CurrentMaterialType == EMaterialType::PostProcess)
		{
			return true;
		}

		EdNodeGraph::FError Error;
		Error.Name        = NodeName;
		Error.Description = FString(NodeName) + " is only valid in materials with MaterialType = PostProcess.";
		Error.Node        = UV ? UV->GetOwningNode() : nullptr;
		Errors.Add(Error);
		GetActiveChunk().Append(FString(Type) + " " + ID + " = " + Fallback + ";\n");
		return false;
	}

	FString FMaterialCompiler::ScreenUV(CMaterialInput* UV)
	{
		FInputValue UVValue = GetTypedInputValue(UV, "UV0");
		return (UV && UV->HasConnection()) ? (UVValue.Value + ".xy") : FString("UV0");
	}

	void FMaterialCompiler::SceneColor(const FString& ID, CMaterialInput* UV)
	{
		if (RequirePostProcess(ID, UV, "SceneColor", "float4", "float4(0.0, 0.0, 0.0, 1.0)"))
		{
			GetActiveChunk().Append("float4 " + ID + " = uSceneColor.Sample(" + ScreenUV(UV) + ");\n");
		}
	}

	void FMaterialCompiler::SceneDepth(const FString& ID, CMaterialInput* UV, bool bLinear)
	{
		if (RequirePostProcess(ID, UV, "SceneDepth", "float", "1.0"))
		{
			const FString Raw = "uSceneDepth.Sample(" + ScreenUV(UV) + ").r";
			GetActiveChunk().Append("float " + ID + " = " + (bLinear ? "LinearizeSceneDepth(" + Raw + ")" : Raw) + ";\n");
		}
	}

	void FMaterialCompiler::SceneHDRColor(const FString& ID, CMaterialInput* UV)
	{
		if (RequirePostProcess(ID, UV, "SceneHDRColor", "float4", "float4(0.0, 0.0, 0.0, 1.0)"))
		{
			GetActiveChunk().Append("float4 " + ID + " = uHDRSceneColor.Sample(" + ScreenUV(UV) + ");\n");
		}
	}

	void FMaterialCompiler::CustomDepth(const FString& ID, CMaterialInput* UV, bool bLinear)
	{
		if (RequirePostProcess(ID, UV, "CustomDepth", "float", "0.0"))
		{
			const FString Raw = "uCustomDepth.Sample(" + ScreenUV(UV) + ")";
			GetActiveChunk().Append("float " + ID + " = " + (bLinear ? "LinearizeSceneDepth(" + Raw + ")" : Raw) + ";\n");
		}
	}

	void FMaterialCompiler::CustomStencil(const FString& ID, CMaterialInput* UV)
	{
		if (RequirePostProcess(ID, UV, "CustomStencil", "float", "0.0"))
		{
			GetActiveChunk().Append("float " + ID + " = float(uCustomStencil.Load(" + ScreenUV(UV) + "));\n");
		}
	}

	void FMaterialCompiler::NumericConstant(const FString& ID, float Value)
	{
		GetActiveChunk().Append("float " + ID + " = " + Format("{}", Value) + ";\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	void FMaterialCompiler::CustomPrimitiveData(CMaterialExpression_CustomPrimitiveData* Node, ECustomPrimitiveDataType Type)
	{
		Node->Output->SetInputType(EMaterialInputType::Float);
		const FString ID = Node->GetNodeFullName();

		// Only PBR surface passes carry the per-instance FGPUInstance, so every other pass reads zero.
		const bool bHasInstance = !RejectInUI(Node, "Custom Primitive Data") && CurrentMaterialType == EMaterialType::PBR;
		const FString Data = !bHasInstance ? FString()
			: (CurrentStage == EMaterialCompileStage::Vertex) ? FString("Inst.CustomData")
			: FString("GetInstance(Input.InstanceIndex).CustomData");

		switch (Type)
		{
		case ECustomPrimitiveDataType::Float:
			GetActiveChunk().Append("float " + ID + " = " + (bHasInstance ? Data + ".AsFloat" : FString("0.0")) + ";\n");
			break;
		case ECustomPrimitiveDataType::Int:
			GetActiveChunk().Append("int " + ID + " = " + (bHasInstance ? Data + ".AsInt" : FString("0")) + ";\n");
			break;
		case ECustomPrimitiveDataType::UInt:
			GetActiveChunk().Append("uint " + ID + " = " + (bHasInstance ? Data + ".AsUInt" : FString("0u")) + ";\n");
			break;
		case ECustomPrimitiveDataType::Color:
			GetActiveChunk().Append("float4 " + ID + " = " + (bHasInstance ? Data + ".AsColor" : FString("float4(0.0, 0.0, 0.0, 0.0)")) + ";\n");
			Node->Output->SetInputType(EMaterialInputType::Float4);
			Node->Output->SetComponentMask(EComponentMask::RGBA);
			break;
		case ECustomPrimitiveDataType::Bool:
			GetActiveChunk().Append("bool " + ID + " = " + (bHasInstance ? Data + ".AsBool" : FString("false")) + ";\n");
			break;
		}
		RegisterDeriv(ID, EDerivState::Zero);
		}

	// Math Operations - binary

	void FMaterialCompiler::Multiply(CMaterialInput* A, CMaterialInput* B)
	{
		CMaterialExpression_Math* Node = A->GetOwningNode<CMaterialExpression_Math>();
		Node->Output->InputType = EmitBinaryOp("*", A, B, Node->ConstA, Node->ConstB, true);
	}

	void FMaterialCompiler::Divide(CMaterialInput* A, CMaterialInput* B)
	{
		CMaterialExpression_Math* Node = A->GetOwningNode<CMaterialExpression_Math>();
		if ((B == nullptr || !B->HasConnection()) && Node->ConstB == 0.0f)
		{
			EdNodeGraph::FError Error;
			Error.Node = Node;
			Error.Name = "Divide By Zero";
			Error.Description = "B is unconnected and its constant is 0, which the shader compiler rejects. Connect B or set it to a nonzero value.";
			AddError(Error);
		}
		Node->Output->InputType = EmitBinaryOp("/", A, B, Node->ConstA, Node->ConstB, true);
	}

	void FMaterialCompiler::Add(CMaterialInput* A, CMaterialInput* B)
	{
		CMaterialExpression_Math* Node = A->GetOwningNode<CMaterialExpression_Math>();
		Node->Output->InputType = EmitBinaryOp("+", A, B, Node->ConstA, Node->ConstB, true);
	}

	void FMaterialCompiler::Subtract(CMaterialInput* A, CMaterialInput* B)
	{
		CMaterialExpression_Math* Node = A->GetOwningNode<CMaterialExpression_Math>();
		Node->Output->InputType = EmitBinaryOp("-", A, B, Node->ConstA, Node->ConstB, true);
	}

	void FMaterialCompiler::Power(CMaterialInput* A, CMaterialInput* B)
	{
		CMaterialExpression_Math* Node = A->GetOwningNode<CMaterialExpression_Math>();
		EmitBinaryFunc("pow", A, B, Node->ConstA, Node->ConstB);
	}

	void FMaterialCompiler::Mod(CMaterialInput* A, CMaterialInput* B)
	{
		CMaterialExpression_Math* Node = A->GetOwningNode<CMaterialExpression_Math>();
		EmitBinaryFunc("fmod", A, B, Node->ConstA, Node->ConstB);
	}

	void FMaterialCompiler::Min(CMaterialInput* A, CMaterialInput* B)
	{
		CMaterialExpression_Math* Node = A->GetOwningNode<CMaterialExpression_Math>();
		EmitBinaryFunc("min", A, B, Node->ConstA, Node->ConstB);
	}

	void FMaterialCompiler::Max(CMaterialInput* A, CMaterialInput* B)
	{
		CMaterialExpression_Math* Node = A->GetOwningNode<CMaterialExpression_Math>();
		EmitBinaryFunc("max", A, B, Node->ConstA, Node->ConstB);
	}

	void FMaterialCompiler::Step(CMaterialInput* A, CMaterialInput* B)
	{
		CMaterialExpression_Math* Node = A->GetOwningNode<CMaterialExpression_Math>();
		EmitBinaryFunc("step", A, B, Node->ConstA, Node->ConstB);
	}

	void FMaterialCompiler::Atan2Op(CMaterialInput* Y, CMaterialInput* X)
	{
		CMaterialExpression_Math* Node = Y->GetOwningNode<CMaterialExpression_Math>();
		EmitBinaryFunc("atan2", Y, X, Node->ConstA, Node->ConstB);
	}

	// Math Operations - unary

	void FMaterialCompiler::Sin(CMaterialInput* A)        { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("sin", A, N->ConstA); }
	void FMaterialCompiler::Cos(CMaterialInput* A)        { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("cos", A, N->ConstA); }
	void FMaterialCompiler::Tan(CMaterialInput* A)        { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("tan", A, N->ConstA); }
	void FMaterialCompiler::Asin(CMaterialInput* A)       { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("asin", A, N->ConstA); }
	void FMaterialCompiler::Acos(CMaterialInput* A)       { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("acos", A, N->ConstA); }
	void FMaterialCompiler::Atan(CMaterialInput* A)       { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("atan", A, N->ConstA); }
	void FMaterialCompiler::Sinh(CMaterialInput* A)       { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("sinh", A, N->ConstA); }
	void FMaterialCompiler::Cosh(CMaterialInput* A)       { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("cosh", A, N->ConstA); }
	void FMaterialCompiler::Tanh(CMaterialInput* A)       { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("tanh", A, N->ConstA); }
	void FMaterialCompiler::Sqrt(CMaterialInput* A)       { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("sqrt", A, N->ConstA); }
	void FMaterialCompiler::Rsqrt(CMaterialInput* A)      { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("rsqrt", A, N->ConstA); }
	void FMaterialCompiler::Log(CMaterialInput* A)        { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("log", A, N->ConstA); }
	void FMaterialCompiler::Log2(CMaterialInput* A)       { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("log2", A, N->ConstA); }
	void FMaterialCompiler::Log10(CMaterialInput* A)      { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("log10", A, N->ConstA); }
	void FMaterialCompiler::Exp(CMaterialInput* A)        { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("exp", A, N->ConstA); }
	void FMaterialCompiler::Exp2(CMaterialInput* A)       { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("exp2", A, N->ConstA); }
	void FMaterialCompiler::Sign(CMaterialInput* A)       { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("sign", A, N->ConstA); }
	void FMaterialCompiler::Round(CMaterialInput* A)      { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("round", A, N->ConstA); }
	void FMaterialCompiler::Truncate(CMaterialInput* A)   { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("trunc", A, N->ConstA); }
	void FMaterialCompiler::Fract(CMaterialInput* A)      { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("frac", A, N->ConstA); }
	void FMaterialCompiler::Floor(CMaterialInput* A)      { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("floor", A, N->ConstA); }
	void FMaterialCompiler::Ceil(CMaterialInput* A)       { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("ceil", A, N->ConstA); }
	void FMaterialCompiler::Abs(CMaterialInput* A)        { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("abs", A, N->ConstA); }
	void FMaterialCompiler::Saturate(CMaterialInput* A)   { CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>(); EmitUnaryFunc("saturate", A, N->ConstA); }

	void FMaterialCompiler::OneMinus(CMaterialInput* A)
	{
		CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>();
		FString OwningNode = A->GetOwningNode()->GetNodeFullName();
		FInputValue AValue = GetTypedInputValue(A, N->ConstA);
		FString TypeStr = GetVectorType(AValue.Type);
		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = 1.0 - " + AValue.Value + GetSwizzleForMask(AValue.Mask) + ";\n");

		// d(1 - A) = -dA. The constant contributes nothing.
		if (AValue.Deriv == EDerivState::Valid && AValue.ComponentCount <= 2)
		{
			RegisterDeriv(OwningNode, EDerivState::Valid, "-" + AValue.DDX, "-" + AValue.DDY);
		}
		else if (AValue.Deriv == EDerivState::Zero)
		{
			RegisterDeriv(OwningNode, EDerivState::Zero);
		}
		else
		{
			RegisterDeriv(OwningNode, EDerivState::Unknown);
		}

		SetOwningOutputType(A, AValue.Type);
	}

	void FMaterialCompiler::Reciprocal(CMaterialInput* A)
	{
		CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>();
		FString OwningNode = A->GetOwningNode()->GetNodeFullName();
		FInputValue AValue = GetTypedInputValue(A, N->ConstA);
		FString TypeStr = GetVectorType(AValue.Type);
		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = 1.0 / max(" + AValue.Value + GetSwizzleForMask(AValue.Mask) + ", " + TypeStr + "(1e-6));\n");
		RegisterChainDeriv(OwningNode, AValue, "-1.0 / max(" + AValue.Value + GetSwizzleForMask(AValue.Mask) + " * " + AValue.Value + GetSwizzleForMask(AValue.Mask) + ", " + TypeStr + "(1e-12))");
		SetOwningOutputType(A, AValue.Type);
	}

	void FMaterialCompiler::Negate(CMaterialInput* A)
	{
		CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>();
		FString OwningNode = A->GetOwningNode()->GetNodeFullName();
		FInputValue AValue = GetTypedInputValue(A, N->ConstA);
		FString TypeStr = GetVectorType(AValue.Type);
		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = -(" + AValue.Value + GetSwizzleForMask(AValue.Mask) + ");\n");
		RegisterChainDeriv(OwningNode, AValue, "-1.0");
		SetOwningOutputType(A, AValue.Type);
	}

	void FMaterialCompiler::Square(CMaterialInput* A)
	{
		CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>();
		FString OwningNode = A->GetOwningNode()->GetNodeFullName();
		FInputValue AValue = GetTypedInputValue(A, N->ConstA);
		FString TypeStr = GetVectorType(AValue.Type);
		FString V = AValue.Value + GetSwizzleForMask(AValue.Mask);
		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = (" + V + ") * (" + V + ");\n");
		RegisterChainDeriv(OwningNode, AValue, "2.0 * (" + V + ")");
		SetOwningOutputType(A, AValue.Type);
	}

	void FMaterialCompiler::DegreesToRadians(CMaterialInput* A)
	{
		CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>();
		FString OwningNode = A->GetOwningNode()->GetNodeFullName();
		FInputValue AValue = GetTypedInputValue(A, N->ConstA);
		FString TypeStr = GetVectorType(AValue.Type);
		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = (" + AValue.Value + GetSwizzleForMask(AValue.Mask) + ") * 0.01745329252;\n");
		RegisterChainDeriv(OwningNode, AValue, "0.01745329252");
		SetOwningOutputType(A, AValue.Type);
	}

	void FMaterialCompiler::RadiansToDegrees(CMaterialInput* A)
	{
		CMaterialExpression_Math* N = A->GetOwningNode<CMaterialExpression_Math>();
		FString OwningNode = A->GetOwningNode()->GetNodeFullName();
		FInputValue AValue = GetTypedInputValue(A, N->ConstA);
		FString TypeStr = GetVectorType(AValue.Type);
		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = (" + AValue.Value + GetSwizzleForMask(AValue.Mask) + ") * 57.29577951;\n");
		RegisterChainDeriv(OwningNode, AValue, "57.29577951");
		SetOwningOutputType(A, AValue.Type);
	}

	// Math Operations - ternary

	void FMaterialCompiler::Lerp(CMaterialInput* A, CMaterialInput* B, CMaterialInput* C)
	{
		CMaterialExpression_Lerp* Node = A->GetOwningNode<CMaterialExpression_Lerp>();
		EmitTernaryFunc("lerp", A, B, C, Node->ConstA, Node->ConstB, Node->Alpha);
	}

	void FMaterialCompiler::Clamp(CMaterialInput* A, CMaterialInput* B, CMaterialInput* C)
	{
		CMaterialExpression_Clamp* Node = A->GetOwningNode<CMaterialExpression_Clamp>();
		Node->Output->SetInputType(EmitTernaryFunc("clamp", C, A, B, 1.0f, Node->ConstA, Node->ConstB));
	}

	void FMaterialCompiler::SmoothStep(CMaterialInput* A, CMaterialInput* B, CMaterialInput* C)
	{
		CMaterialExpression_SmoothStep* Node = A->GetOwningNode<CMaterialExpression_SmoothStep>();
		EmitTernaryFunc("smoothstep", A, B, C, Node->ConstA, Node->ConstB, Node->X);
	}

	void FMaterialCompiler::Remap(CMaterialInput* X, CMaterialInput* InMin, CMaterialInput* InMax, CMaterialInput* OutMin, CMaterialInput* OutMax)
	{
		FString OwningNode = X->GetOwningNode()->GetNodeFullName();
		FInputValue XV = GetTypedInputValue(X, 0.5f);
		FInputValue InMinV = GetTypedInputValue(InMin, 0.0f);
		FInputValue InMaxV = GetTypedInputValue(InMax, 1.0f);
		FInputValue OutMinV = GetTypedInputValue(OutMin, 0.0f);
		FInputValue OutMaxV = GetTypedInputValue(OutMax, 1.0f);

		EMaterialInputType ResultType = DetermineResultType(XV.Type, OutMaxV.Type, true);
		FString TypeStr = GetVectorType(ResultType);

		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = " + OutMinV.Value + " + (" + XV.Value + " - " + InMinV.Value + ") * (" + OutMaxV.Value + " - " + OutMinV.Value + ") / max(" + InMaxV.Value + " - " + InMinV.Value + ", 1e-6);\n");
		const bool bConstantBounds = InMinV.Deriv == EDerivState::Zero && InMaxV.Deriv == EDerivState::Zero
		                          && OutMinV.Deriv == EDerivState::Zero && OutMaxV.Deriv == EDerivState::Zero;
		if (bConstantBounds && XV.ComponentCount == GetComponentCount(ResultType))
		{
			RegisterChainDeriv(OwningNode, XV, "(" + OutMaxV.Value + " - " + OutMinV.Value + ") / max(" + InMaxV.Value + " - " + InMinV.Value + ", 1e-6)");
		}
		else
		{
			RegisterDeriv(OwningNode, EDerivState::Unknown);
		}
		SetOwningOutputType(X, ResultType);
	}

	// Vector operations

	void FMaterialCompiler::Normalize(CMaterialInput* A)
	{
		FString OwningNode = A->GetOwningNode()->GetNodeFullName();

		FInputValue AValue = GetTypedInputValue(A, "float3(0.0, 0.0, 1.0)");

		if (AValue.ComponentCount < 2)
		{
			EdNodeGraph::FError Error;
			Error.Name = "Invalid Type";
			Error.Description = "Normalize requires at least a float2 input";
			Error.Node = A->GetOwningNode<CMaterialGraphNode>();
			AddError(Error);

			AValue.Value = "float3(0.0, 0.0, 1.0)";
			AValue.Type = EMaterialInputType::Float3;
			AValue.ComponentCount = 3;
		}

		FString TypeStr = GetVectorType(AValue.Type);
		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = normalize(" + AValue.Value + ");\n");
		SetOwningOutputType(A, AValue.Type);
	}

	void FMaterialCompiler::Distance(CMaterialInput* A, CMaterialInput* B)
	{
		FString OwningNode = A->GetOwningNode()->GetNodeFullName();

		FInputValue AValue = GetTypedInputValue(A, "0.0");
		FInputValue BValue = GetTypedInputValue(B, "0.0");

		if (AValue.ComponentCount != BValue.ComponentCount)
		{
			EdNodeGraph::FError Error;
			Error.Name = "Type Mismatch";
			Error.Description = "Distance requires vectors of the same dimension";
			Error.Node = A->GetOwningNode<CMaterialGraphNode>();
			AddError(Error);
		}

		GetActiveChunk().Append("float " + OwningNode + " = distance(" + AValue.Value + ", " + BValue.Value + ");\n");
		SetOwningOutputType(A, EMaterialInputType::Float);
	}

	void FMaterialCompiler::Length(CMaterialInput* A)
	{
		FString OwningNode = A->GetOwningNode()->GetNodeFullName();
		FInputValue AValue = GetTypedInputValue(A, "0.0");
		GetActiveChunk().Append("float " + OwningNode + " = length(" + AValue.Value + ");\n");
		SetOwningOutputType(A, EMaterialInputType::Float);
	}

	void FMaterialCompiler::Dot(CMaterialInput* A, CMaterialInput* B)
	{
		FString OwningNode = A->GetOwningNode()->GetNodeFullName();
		FInputValue AValue = GetTypedInputValue(A, "0.0");
		FInputValue BValue = GetTypedInputValue(B, "0.0");

		if (AValue.ComponentCount != BValue.ComponentCount)
		{
			EdNodeGraph::FError Error;
			Error.Name = "Type Mismatch";
			Error.Description = "Dot product requires vectors of the same dimension.";
			Error.Node = A->GetOwningNode<CMaterialGraphNode>();
			AddError(Error);
		}

		GetActiveChunk().Append("float " + OwningNode + " = dot(" + AValue.Value + ", " + BValue.Value + ");\n");
		SetOwningOutputType(A, EMaterialInputType::Float);
	}

	void FMaterialCompiler::Cross(CMaterialInput* A, CMaterialInput* B)
	{
		FString OwningNode = A->GetOwningNode()->GetNodeFullName();
		FInputValue AValue = GetTypedInputValue(A, "float3(1.0, 0.0, 0.0)");
		FInputValue BValue = GetTypedInputValue(B, "float3(0.0, 1.0, 0.0)");

		GetActiveChunk().Append("float3 " + OwningNode + " = cross(" + AValue.Value + ".xyz, " + BValue.Value + ".xyz);\n");
		SetOwningOutputType(A, EMaterialInputType::Float3);
	}

	void FMaterialCompiler::Reflect(CMaterialInput* I, CMaterialInput* N)
	{
		FString OwningNode = I->GetOwningNode()->GetNodeFullName();
		FInputValue IV = GetTypedInputValue(I, "float3(0.0, 0.0, -1.0)");
		FInputValue NV = GetTypedInputValue(N, "float3(0.0, 0.0, 1.0)");
		GetActiveChunk().Append("float3 " + OwningNode + " = reflect(" + IV.Value + ".xyz, normalize(" + NV.Value + ".xyz));\n");
		SetOwningOutputType(I, EMaterialInputType::Float3);
	}

	void FMaterialCompiler::Refract(CMaterialInput* I, CMaterialInput* N, CMaterialInput* Eta)
	{
		FString OwningNode = I->GetOwningNode()->GetNodeFullName();
		FInputValue IV = GetTypedInputValue(I, "float3(0.0, 0.0, -1.0)");
		FInputValue NV = GetTypedInputValue(N, "float3(0.0, 0.0, 1.0)");
		FInputValue EtaV = GetTypedInputValue(Eta, 1.0f);
		GetActiveChunk().Append("float3 " + OwningNode + " = refract(" + IV.Value + ".xyz, normalize(" + NV.Value + ".xyz), " + EtaV.Value + ");\n");
		SetOwningOutputType(I, EMaterialInputType::Float3);
	}

	void FMaterialCompiler::RotateAboutAxis(CMaterialInput* Position, CMaterialInput* Axis, CMaterialInput* Angle, CMaterialInput* Pivot)
	{
		FString OwningNode = Position->GetOwningNode()->GetNodeFullName();

		FInputValue PV = GetTypedInputValue(Position, "float3(0.0, 0.0, 0.0)");
		FInputValue AV = GetTypedInputValue(Axis, "float3(0.0, 0.0, 1.0)");
		FInputValue AngleV = GetTypedInputValue(Angle, 0.0f);
		FInputValue PivotV = GetTypedInputValue(Pivot, "float3(0.0, 0.0, 0.0)");

		auto AsFloat3 = [](const FInputValue& V) { return ValueAsWidth(V, 3); };
		const FString AngleStr = ValueAsWidth(AngleV, 1);

		GetActiveChunk().Append("float3 " + OwningNode + "_K = normalize(" + AsFloat3(AV) + ");\n");
		GetActiveChunk().Append("float  " + OwningNode + "_S = sin(" + AngleStr + ");\n");
		GetActiveChunk().Append("float  " + OwningNode + "_C = cos(" + AngleStr + ");\n");

		// translate to pivot space
		GetActiveChunk().Append("float3 " + OwningNode + "_V = " + AsFloat3(PV) + " - " + AsFloat3(PivotV) + ";\n");

		// rotate
		GetActiveChunk().Append(
			"float3 " + OwningNode + "_R = " + OwningNode + "_V * " + OwningNode + "_C + "
			"cross(" + OwningNode + "_K, " + OwningNode + "_V) * " + OwningNode + "_S + "
			+ OwningNode + "_K * dot(" + OwningNode + "_K, " + OwningNode + "_V) * (1.0 - " + OwningNode + "_C);\n"
		);

		// translate back
		GetActiveChunk().Append("float3 " + OwningNode + " = " + OwningNode + "_R + " + AsFloat3(PivotV) + ";\n");

		SetOwningOutputType(Position, EMaterialInputType::Float3);
	}

	// Color

	void FMaterialCompiler::Luminance(CMaterialInput* Color)
	{
		FString OwningNode = Color->GetOwningNode()->GetNodeFullName();
		FInputValue C = GetTypedInputValue(Color, "float3(1.0, 1.0, 1.0)");
		GetActiveChunk().Append("float " + OwningNode + " = dot(" + C.Value + ".rgb, float3(0.2126, 0.7152, 0.0722));\n");
		SetOwningOutputType(Color, EMaterialInputType::Float);
	}

	void FMaterialCompiler::Desaturate(CMaterialInput* Color, CMaterialInput* Amount)
	{
		FString OwningNode = Color->GetOwningNode()->GetNodeFullName();
		FInputValue C = GetTypedInputValue(Color, "float3(1.0, 1.0, 1.0)");
		FInputValue A = GetTypedInputValue(Amount, 1.0f);
		GetActiveChunk().Append("float  " + OwningNode + "_L = dot(" + C.Value + ".rgb, float3(0.2126, 0.7152, 0.0722));\n");
		GetActiveChunk().Append("float3 " + OwningNode + " = lerp(" + C.Value + ".rgb, float3(" + OwningNode + "_L, " + OwningNode + "_L, " + OwningNode + "_L), saturate(" + A.Value + "));\n");
		SetOwningOutputType(Color, EMaterialInputType::Float3);
	}

	void FMaterialCompiler::RGBToHSV(CMaterialInput* RGB)
	{
		FString OwningNode = RGB->GetOwningNode()->GetNodeFullName();
		FInputValue C = GetTypedInputValue(RGB, "float3(1.0, 1.0, 1.0)");
		FString In = C.Value + ".rgb";
		GetActiveChunk().Append("float4 " + OwningNode + "_K = float4(0.0, -1.0/3.0, 2.0/3.0, -1.0);\n");
		GetActiveChunk().Append("float4 " + OwningNode + "_P = lerp(float4((" + In + ").bg, " + OwningNode + "_K.wz), float4((" + In + ").gb, " + OwningNode + "_K.xy), step((" + In + ").b, (" + In + ").g));\n");
		GetActiveChunk().Append("float4 " + OwningNode + "_Q = lerp(float4(" + OwningNode + "_P.xyw, (" + In + ").r), float4((" + In + ").r, " + OwningNode + "_P.yzx), step(" + OwningNode + "_P.x, (" + In + ").r));\n");
		GetActiveChunk().Append("float  " + OwningNode + "_D = " + OwningNode + "_Q.x - min(" + OwningNode + "_Q.w, " + OwningNode + "_Q.y);\n");
		GetActiveChunk().Append("float3 " + OwningNode + " = float3(abs(" + OwningNode + "_Q.z + (" + OwningNode + "_Q.w - " + OwningNode + "_Q.y) / (6.0 * " + OwningNode + "_D + 1e-10)), " + OwningNode + "_D / max(" + OwningNode + "_Q.x, 1e-10), " + OwningNode + "_Q.x);\n");
		SetOwningOutputType(RGB, EMaterialInputType::Float3);
	}

	void FMaterialCompiler::HSVToRGB(CMaterialInput* HSV)
	{
		FString OwningNode = HSV->GetOwningNode()->GetNodeFullName();
		FInputValue C = GetTypedInputValue(HSV, "float3(0.0, 0.0, 1.0)");
		FString In = C.Value + ".xyz";
		GetActiveChunk().Append("float3 " + OwningNode + "_P = abs(frac(" + In + ".xxx + float3(1.0, 2.0/3.0, 1.0/3.0)) * 6.0 - 3.0);\n");
		GetActiveChunk().Append("float3 " + OwningNode + " = " + In + ".z * lerp(float3(1.0, 1.0, 1.0), saturate(" + OwningNode + "_P - 1.0), " + In + ".y);\n");
		SetOwningOutputType(HSV, EMaterialInputType::Float3);
	}

	void FMaterialCompiler::Posterize(CMaterialInput* Color, CMaterialInput* Steps)
	{
		FString OwningNode = Color->GetOwningNode()->GetNodeFullName();
		FInputValue C = GetTypedInputValue(Color, 0.5f);
		FInputValue S = GetTypedInputValue(Steps, 4.0f);
		FString TypeStr = GetVectorType(C.Type);
		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = floor((" + C.Value + ") * max(" + S.Value + ", 1.0)) / max(" + S.Value + ", 1.0);\n");
		SetOwningOutputType(Color, C.Type);
	}

	void FMaterialCompiler::GammaCorrection(CMaterialInput* Color, CMaterialInput* Gamma)
	{
		FString OwningNode = Color->GetOwningNode()->GetNodeFullName();
		FInputValue C = GetTypedInputValue(Color, 1.0f);
		FInputValue G = GetTypedInputValue(Gamma, 2.2f);
		FString TypeStr = GetVectorType(C.Type);
		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = pow(max(" + C.Value + ", " + TypeStr + "(0.0)), " + TypeStr + "(" + G.Value + "));\n");
		SetOwningOutputType(Color, C.Type);
	}

	void FMaterialCompiler::Contrast(CMaterialInput* Color, CMaterialInput* Amount)
	{
		FString OwningNode = Color->GetOwningNode()->GetNodeFullName();
		FInputValue C = GetTypedInputValue(Color, 0.5f);
		FInputValue A = GetTypedInputValue(Amount, 1.0f);
		FString TypeStr = GetVectorType(C.Type);
		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = (" + C.Value + " - " + TypeStr + "(0.5)) * " + A.Value + " + " + TypeStr + "(0.5);\n");
		SetOwningOutputType(Color, C.Type);
	}

	void FMaterialCompiler::Brightness(CMaterialInput* Color, CMaterialInput* Amount)
	{
		FString OwningNode = Color->GetOwningNode()->GetNodeFullName();
		FInputValue C = GetTypedInputValue(Color, 0.5f);
		FInputValue A = GetTypedInputValue(Amount, 1.0f);
		FString TypeStr = GetVectorType(C.Type);
		GetActiveChunk().Append(TypeStr + " " + OwningNode + " = (" + C.Value + ") * (" + A.Value + ");\n");
		SetOwningOutputType(Color, C.Type);
	}

	void FMaterialCompiler::Tint(CMaterialInput* Color, CMaterialInput* TintColor, CMaterialInput* Amount)
	{
		FString OwningNode = Color->GetOwningNode()->GetNodeFullName();
		FInputValue C = GetTypedInputValue(Color, "float3(1.0, 1.0, 1.0)");
		FInputValue T = GetTypedInputValue(TintColor, "float3(1.0, 1.0, 1.0)");
		FInputValue A = GetTypedInputValue(Amount, 1.0f);
		GetActiveChunk().Append("float3 " + OwningNode + " = lerp(" + C.Value + ".rgb, (" + C.Value + ".rgb) * (" + T.Value + ".rgb), saturate(" + A.Value + "));\n");
		SetOwningOutputType(Color, EMaterialInputType::Float3);
	}

	void FMaterialCompiler::LinearToSRGB(CMaterialInput* Color)
	{
		FString OwningNode = Color->GetOwningNode()->GetNodeFullName();
		FInputValue C = GetTypedInputValue(Color, "float3(1.0, 1.0, 1.0)");
		GetActiveChunk().Append("float3 " + OwningNode + " = pow(max(" + C.Value + ".rgb, float3(0.0, 0.0, 0.0)), float3(1.0/2.2, 1.0/2.2, 1.0/2.2));\n");
		SetOwningOutputType(Color, EMaterialInputType::Float3);
	}

	void FMaterialCompiler::SRGBToLinear(CMaterialInput* Color)
	{
		FString OwningNode = Color->GetOwningNode()->GetNodeFullName();
		FInputValue C = GetTypedInputValue(Color, "float3(1.0, 1.0, 1.0)");
		GetActiveChunk().Append("float3 " + OwningNode + " = pow(max(" + C.Value + ".rgb, float3(0.0, 0.0, 0.0)), float3(2.2, 2.2, 2.2));\n");
		SetOwningOutputType(Color, EMaterialInputType::Float3);
	}

	// Noise / procedural

	void FMaterialCompiler::Hash11(CMaterialInput* X)
	{
		FString OwningNode = X->GetOwningNode()->GetNodeFullName();
		FInputValue V = GetTypedInputValue(X, 0.0f);
		GetActiveChunk().Append("float " + OwningNode + " = frac(sin((" + V.Value + ")) * 43758.5453);\n");
		SetOwningOutputType(X, EMaterialInputType::Float);
	}

	void FMaterialCompiler::Hash21(CMaterialInput* UV)
	{
		FString OwningNode = UV->GetOwningNode()->GetNodeFullName();
		FInputValue V = GetTypedInputValue(UV, "float2(0.0, 0.0)");
		GetActiveChunk().Append("float " + OwningNode + " = frac(sin(dot((" + V.Value + ").xy, float2(127.1, 311.7))) * 43758.5453);\n");
		SetOwningOutputType(UV, EMaterialInputType::Float);
	}

	void FMaterialCompiler::Hash22(CMaterialInput* UV)
	{
		FString OwningNode = UV->GetOwningNode()->GetNodeFullName();
		FInputValue V = GetTypedInputValue(UV, "float2(0.0, 0.0)");
		GetActiveChunk().Append("float2 " + OwningNode + " = frac(sin(float2(dot((" + V.Value + ").xy, float2(127.1, 311.7)), dot((" + V.Value + ").xy, float2(269.5, 183.3)))) * 43758.5453);\n");
		SetOwningOutputType(UV, EMaterialInputType::Float2);
	}

	void FMaterialCompiler::Hash33(CMaterialInput* P)
	{
		FString OwningNode = P->GetOwningNode()->GetNodeFullName();
		FInputValue V = GetTypedInputValue(P, "float3(0.0, 0.0, 0.0)");
		GetActiveChunk().Append("float3 " + OwningNode + " = frac(sin(float3(dot((" + V.Value + ").xyz, float3(127.1, 311.7, 74.7)), dot((" + V.Value + ").xyz, float3(269.5, 183.3, 246.1)), dot((" + V.Value + ").xyz, float3(113.5, 271.9, 124.6)))) * 43758.5453);\n");
		SetOwningOutputType(P, EMaterialInputType::Float3);
	}

	void FMaterialCompiler::ValueNoise(CMaterialInput* UV)
	{
		FString N = UV->GetOwningNode()->GetNodeFullName();
		FInputValue V = GetTypedInputValue(UV, "float2(UV0)");
		FString In = "(" + V.Value + ").xy";
		GetActiveChunk().Append("float2 " + N + "_I = floor(" + In + ");\n");
		GetActiveChunk().Append("float2 " + N + "_F = frac(" + In + ");\n");
		GetActiveChunk().Append("float2 " + N + "_U = " + N + "_F * " + N + "_F * (3.0 - 2.0 * " + N + "_F);\n");
		GetActiveChunk().Append("float  " + N + "_A = frac(sin(dot(" + N + "_I + float2(0.0, 0.0), float2(127.1, 311.7))) * 43758.5453);\n");
		GetActiveChunk().Append("float  " + N + "_B = frac(sin(dot(" + N + "_I + float2(1.0, 0.0), float2(127.1, 311.7))) * 43758.5453);\n");
		GetActiveChunk().Append("float  " + N + "_C = frac(sin(dot(" + N + "_I + float2(0.0, 1.0), float2(127.1, 311.7))) * 43758.5453);\n");
		GetActiveChunk().Append("float  " + N + "_D = frac(sin(dot(" + N + "_I + float2(1.0, 1.0), float2(127.1, 311.7))) * 43758.5453);\n");
		GetActiveChunk().Append("float " + N + " = lerp(lerp(" + N + "_A, " + N + "_B, " + N + "_U.x), lerp(" + N + "_C, " + N + "_D, " + N + "_U.x), " + N + "_U.y);\n");
		SetOwningOutputType(UV, EMaterialInputType::Float);
	}

	void FMaterialCompiler::GradientNoise(CMaterialInput* UV)
	{
		FString N = UV->GetOwningNode()->GetNodeFullName();
		FInputValue V = GetTypedInputValue(UV, "float2(UV0)");
		FString In = "(" + V.Value + ").xy";
		GetActiveChunk().Append("float2 " + N + "_I = floor(" + In + ");\n");
		GetActiveChunk().Append("float2 " + N + "_F = frac(" + In + ");\n");
		GetActiveChunk().Append("float2 " + N + "_U = " + N + "_F * " + N + "_F * (3.0 - 2.0 * " + N + "_F);\n");
		GetActiveChunk().Append("float2 " + N + "_GA = -1.0 + 2.0 * frac(sin(float2(dot(" + N + "_I + float2(0.0, 0.0), float2(127.1, 311.7)), dot(" + N + "_I + float2(0.0, 0.0), float2(269.5, 183.3)))) * 43758.5453);\n");
		GetActiveChunk().Append("float2 " + N + "_GB = -1.0 + 2.0 * frac(sin(float2(dot(" + N + "_I + float2(1.0, 0.0), float2(127.1, 311.7)), dot(" + N + "_I + float2(1.0, 0.0), float2(269.5, 183.3)))) * 43758.5453);\n");
		GetActiveChunk().Append("float2 " + N + "_GC = -1.0 + 2.0 * frac(sin(float2(dot(" + N + "_I + float2(0.0, 1.0), float2(127.1, 311.7)), dot(" + N + "_I + float2(0.0, 1.0), float2(269.5, 183.3)))) * 43758.5453);\n");
		GetActiveChunk().Append("float2 " + N + "_GD = -1.0 + 2.0 * frac(sin(float2(dot(" + N + "_I + float2(1.0, 1.0), float2(127.1, 311.7)), dot(" + N + "_I + float2(1.0, 1.0), float2(269.5, 183.3)))) * 43758.5453);\n");
		GetActiveChunk().Append("float " + N + " = lerp(lerp(dot(" + N + "_GA, " + N + "_F - float2(0.0, 0.0)), dot(" + N + "_GB, " + N + "_F - float2(1.0, 0.0)), " + N + "_U.x), lerp(dot(" + N + "_GC, " + N + "_F - float2(0.0, 1.0)), dot(" + N + "_GD, " + N + "_F - float2(1.0, 1.0)), " + N + "_U.x), " + N + "_U.y) * 0.5 + 0.5;\n");
		SetOwningOutputType(UV, EMaterialInputType::Float);
	}

	void FMaterialCompiler::PerlinNoise(CMaterialInput* UV)
	{
		// Use the gradient-noise variant which is closer to classic Perlin output.
		GradientNoise(UV);
	}

	void FMaterialCompiler::VoronoiNoise(CMaterialInput* UV)
	{
		FString N = UV->GetOwningNode()->GetNodeFullName();
		FInputValue V = GetTypedInputValue(UV, "float2(UV0)");
		FString In = "(" + V.Value + ").xy";
		GetActiveChunk().Append("float2 " + N + "_I = floor(" + In + ");\n");
		GetActiveChunk().Append("float2 " + N + "_F = frac(" + In + ");\n");
		GetActiveChunk().Append("float  " + N + "_M = 8.0;\n");
		GetActiveChunk().Append("for (int " + N + "_y = -1; " + N + "_y <= 1; ++" + N + "_y)\n");
		GetActiveChunk().Append("for (int " + N + "_x = -1; " + N + "_x <= 1; ++" + N + "_x)\n");
		GetActiveChunk().Append("{\n");
		GetActiveChunk().Append("    float2 " + N + "_G = float2(float(" + N + "_x), float(" + N + "_y));\n");
		GetActiveChunk().Append("    float2 " + N + "_O = frac(sin(float2(dot(" + N + "_I + " + N + "_G, float2(127.1, 311.7)), dot(" + N + "_I + " + N + "_G, float2(269.5, 183.3)))) * 43758.5453);\n");
		GetActiveChunk().Append("    float2 " + N + "_R = " + N + "_G + " + N + "_O - " + N + "_F;\n");
		GetActiveChunk().Append("    float  " + N + "_DD = dot(" + N + "_R, " + N + "_R);\n");
		GetActiveChunk().Append("    " + N + "_M = min(" + N + "_M, " + N + "_DD);\n");
		GetActiveChunk().Append("}\n");
		GetActiveChunk().Append("float " + N + " = sqrt(" + N + "_M);\n");
		SetOwningOutputType(UV, EMaterialInputType::Float);
	}

	void FMaterialCompiler::SimpleNoise(CMaterialInput* UV)
	{
		FString N = UV->GetOwningNode()->GetNodeFullName();
		FInputValue V = GetTypedInputValue(UV, "float2(UV0)");
		GetActiveChunk().Append("float " + N + " = frac(sin(dot((" + V.Value + ").xy, float2(12.9898, 78.233))) * 43758.5453);\n");
		SetOwningOutputType(UV, EMaterialInputType::Float);
	}

	void FMaterialCompiler::Checkerboard(CMaterialInput* UV)
	{
		FString N = UV->GetOwningNode()->GetNodeFullName();
		FInputValue V = GetTypedInputValue(UV, "float2(UV0)");
		GetActiveChunk().Append("float2 " + N + "_C = floor((" + V.Value + ").xy);\n");
		GetActiveChunk().Append("float " + N + " = fmod(" + N + "_C.x + " + N + "_C.y, 2.0);\n");
		SetOwningOutputType(UV, EMaterialInputType::Float);
	}

	// Conditional

	void FMaterialCompiler::If(CMaterialInput* X, CMaterialInput* Y, CMaterialInput* GreaterThan, CMaterialInput* EqualTo, CMaterialInput* LessThan, float Threshold)
	{
		FString N = X->GetOwningNode()->GetNodeFullName();
		FInputValue XV = GetTypedInputValue(X, 0.0f);
		FInputValue YV = GetTypedInputValue(Y, 0.0f);
		FInputValue GV = GetTypedInputValue(GreaterThan, 1.0f);
		FInputValue EV = GetTypedInputValue(EqualTo, 0.5f);
		FInputValue LV = GetTypedInputValue(LessThan, 0.0f);

		EMaterialInputType ResultType = DetermineResultType(GV.Type, LV.Type, true);
		ResultType = DetermineResultType(ResultType, EV.Type, true);
		FString TypeStr = GetVectorType(ResultType);

		GetActiveChunk().Append("float " + N + "_Diff = (" + XV.Value + ") - (" + YV.Value + ");\n");
		GetActiveChunk().Append(TypeStr + " " + N + " = (abs(" + N + "_Diff) < " + Format("{}", Threshold) + ") ? (" + EV.Value + ") : ((" + N + "_Diff > 0.0) ? (" + GV.Value + ") : (" + LV.Value + "));\n");
		SetOwningOutputType(X, ResultType);
	}

	void FMaterialCompiler::Compare(const FString& Op, CMaterialInput* A, CMaterialInput* B)
	{
		FString N = A->GetOwningNode()->GetNodeFullName();
		FInputValue AV = GetTypedInputValue(A, 0.0f);
		FInputValue BV = GetTypedInputValue(B, 0.0f);
		GetActiveChunk().Append("float " + N + " = ((" + AV.Value + ") " + Op + " (" + BV.Value + ")) ? 1.0 : 0.0;\n");
		SetOwningOutputType(A, EMaterialInputType::Float);
	}

	// A bare 1 is an int in Slang, which would make 1 / 4 integer division.
	static FString FloatLiteral(float Value)
	{
		FString Text = Format("{}", Value);
		return Text.FindFirstOf(".en") == Constants::kIndexNone ? Text + ".0" : Text;
	}

	void FMaterialCompiler::EmitFormula(CMaterialGraphNode* Node, const FMaterialFormula& Formula, const TVector<float>& Values)
	{
		const FString Prefix = GetCurrentInlinePrefix() + Node->GetNodeFullName();
		const auto&   Pins   = Node->GetInputPins();

		TVector<TPair<FString, int32>> Reads;
		int32 SharedWidth = 1;
		for (int32 Index = 0; Index < Formula.Inputs.Num() && Index < Pins.Num(); ++Index)
		{
			const FMaterialFormulaPin& Pin = Formula.Inputs[Index];
			const FString Unwired = Pin.Fallback != nullptr ? FString(Pin.Fallback) : FloatLiteral(Index < Values.Num() ? Values[Index] : Pin.Default);
			const FInputValue Value = GetTypedInputValue(static_cast<CMaterialInput*>(Pins[Index].Get()), Unwired);

			int32 Width = Pin.Fallback != nullptr ? Math::Max(Pin.Width, 1) : 1;
			FString Expr = Unwired;
			if (Value.Value != Unwired)
			{
				const FString Swizzle = GetSwizzleForMask(Value.Mask);
				Expr  = Value.Value + Swizzle;
				Width = Math::Clamp(Swizzle.IsEmpty() ? Value.ComponentCount : GetComponentCount(Value.Mask), 1, 4);
			}
			if (Pin.Width == 0)
			{
				SharedWidth = Math::Max(SharedWidth, Width);
			}
			Reads.Emplace(Expr, Width);
		}

		const FString Expanded = ExpandFormula(Formula, Prefix, TSpan<const TPair<FString, int32>>(Reads.GetData(), Reads.Num()), SharedWidth);

		const bool bRejected = (Formula.Limit == EMaterialFormulaLimit::PixelOnly && !RequirePixelStage(Node, FString(Formula.Name.GetData())))
		                    || (Formula.Limit == EMaterialFormulaLimit::NoUI && RejectInUI(Node, Formula.Name.GetData()));

		auto Bind = [&](CEdNodeGraphPin* Pin, const FString& Var, int32 Width)
		{
			CMaterialOutput* Output = static_cast<CMaterialOutput*>(Pin);
			Output->ResolvedVar = Var;
			Output->SetInputType(GetTypeFromComponentCount(Width));
			Output->SetComponentMask(GetMaskFromComponentCount(Width));
			if (bRejected)
			{
				GetActiveChunk().Append(GetVectorType(Width) + " " + Var + " = " + GetVectorType(Width) + "(0.0);\n");
			}
		};

		const auto& Outputs = Node->GetOutputPins();
		if (Formula.Outputs.IsEmpty() && !Outputs.IsEmpty())
		{
			Bind(Outputs[0].Get(), Prefix, Formula.Width == 0 ? SharedWidth : Formula.Width);
		}
		for (int32 Index = 0; Index < Formula.Outputs.Num() && Index < Outputs.Num(); ++Index)
		{
			const FMaterialFormulaPin& Pin = Formula.Outputs[Index];
			Bind(Outputs[Index].Get(), Prefix + "_" + Pin.Name, Pin.Width == 0 ? SharedWidth : Pin.Width);
		}

		if (!bRejected)
		{
			GetActiveChunk().Append(Expanded + "\n");
		}
	}

	// Advanced shading helpers

	void FMaterialCompiler::Fresnel(CMaterialInput* Exponent, CMaterialInput* BaseReflect, CMaterialInput* Normal)
	{
		FString N = Exponent->GetOwningNode()->GetNodeFullName();
		FInputValue ExpV = GetTypedInputValue(Exponent, 5.0f);
		FInputValue BaseV = GetTypedInputValue(BaseReflect, 0.04f);
		FInputValue NV = GetTypedInputValue(Normal, "WorldNormal.xyz");

		GetActiveChunk().Append("float3 " + N + "_V = normalize(GetCameraPosition() - WorldPosition);\n");
		GetActiveChunk().Append("float  " + N + "_NoV = saturate(dot(normalize(" + NV.Value + ".xyz), " + N + "_V));\n");
		GetActiveChunk().Append("float " + N + " = saturate((" + BaseV.Value + ") + (1.0 - (" + BaseV.Value + ")) * pow(1.0 - " + N + "_NoV, " + ExpV.Value + "));\n");
		SetOwningOutputType(Exponent, EMaterialInputType::Float);
	}

	void FMaterialCompiler::DepthFade(CMaterialInput* FadeDistance)
	{
		FString N = FadeDistance->GetOwningNode()->GetNodeFullName();
		FInputValue F = GetTypedInputValue(FadeDistance, 100.0f);
		GetActiveChunk().Append("float " + N + " = saturate(abs(ViewPosition.z) / max((" + F.Value + "), 1e-4));\n");
		SetOwningOutputType(FadeDistance, EMaterialInputType::Float);
	}

	void FMaterialCompiler::NormalFromHeight(CMaterialInput* Height, CMaterialInput* Strength)
	{
		FString N = Height->GetOwningNode()->GetNodeFullName();
		FInputValue H = GetTypedInputValue(Height, 0.0f);
		FInputValue S = GetTypedInputValue(Strength, 1.0f);
		GetActiveChunk().Append("float " + N + "_Hx = ddx(" + H.Value + ");\n");
		GetActiveChunk().Append("float " + N + "_Hy = ddy(" + H.Value + ");\n");
		GetActiveChunk().Append("float3 " + N + " = normalize(float3(-" + N + "_Hx * (" + S.Value + "), -" + N + "_Hy * (" + S.Value + "), 1.0));\n");
		SetOwningOutputType(Height, EMaterialInputType::Float3);
	}

	void FMaterialCompiler::DeriveNormalZ(CMaterialInput* InputXY)
	{
		FString N = InputXY->GetOwningNode()->GetNodeFullName();
		FInputValue V = GetTypedInputValue(InputXY, "float2(0.0, 0.0)");
		GetActiveChunk().Append("float2 " + N + "_XY = (" + V.Value + ").xy * 2.0 - 1.0;\n");
		GetActiveChunk().Append("float3 " + N + " = float3(" + N + "_XY, sqrt(saturate(1.0 - dot(" + N + "_XY, " + N + "_XY))));\n");
		SetOwningOutputType(InputXY, EMaterialInputType::Float3);
	}

	void FMaterialCompiler::BlendNormals(CMaterialInput* A, CMaterialInput* B)
	{
		FString N = A->GetOwningNode()->GetNodeFullName();
		FInputValue AV = GetTypedInputValue(A, "float3(0.0, 0.0, 1.0)");
		FInputValue BV = GetTypedInputValue(B, "float3(0.0, 0.0, 1.0)");
		GetActiveChunk().Append("float3 " + N + "_A = (" + AV.Value + ").xyz * float3(2.0, 2.0, 2.0) + float3(-1.0, -1.0, 0.0);\n");
		GetActiveChunk().Append("float3 " + N + "_B = (" + BV.Value + ").xyz * float3(-2.0, -2.0, 2.0) + float3(1.0, 1.0, -1.0);\n");
		GetActiveChunk().Append("float3 " + N + " = normalize(" + N + "_A * dot(" + N + "_A, " + N + "_B) - " + N + "_B * " + N + "_A.z) * 0.5 + 0.5;\n");
		SetOwningOutputType(A, EMaterialInputType::Float3);
	}

	// Particle sprite

	void FMaterialCompiler::ParticleColor(const FString& ID, CMaterialGraphNode* Node)
	{
		if (RejectOutsideParticle(Node, "Particle Color"))
		{
			GetActiveChunk().Append("float4 " + ID + " = float4(1.0, 1.0, 1.0, 1.0);\n");
			return;
		}
		GetActiveChunk().Append("float4 " + ID + " = ParticleColor;\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	void FMaterialCompiler::ParticlePosition(const FString& ID, CMaterialGraphNode* Node)
	{
		if (RejectOutsideParticle(Node, "Particle Position"))
		{
			GetActiveChunk().Append("float3 " + ID + " = float3(0.0, 0.0, 0.0);\n");
			return;
		}
		GetActiveChunk().Append("float3 " + ID + " = RenderToWorld(ParticlePosition);\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	void FMaterialCompiler::ParticleVelocity(const FString& ID, CMaterialGraphNode* Node)
	{
		if (RejectOutsideParticle(Node, "Particle Velocity"))
		{
			GetActiveChunk().Append("float3 " + ID + " = float3(0.0, 0.0, 0.0);\n");
			return;
		}
		GetActiveChunk().Append("float3 " + ID + " = ParticleVelocity;\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	void FMaterialCompiler::ParticleSize(const FString& ID, CMaterialGraphNode* Node)
	{
		if (RejectOutsideParticle(Node, "Particle Size"))
		{
			GetActiveChunk().Append("float2 " + ID + " = float2(1.0, 1.0);\n");
			return;
		}
		GetActiveChunk().Append("float2 " + ID + " = ParticleSize;\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	void FMaterialCompiler::ParticleRelativeTime(const FString& ID, CMaterialGraphNode* Node)
	{
		if (RejectOutsideParticle(Node, "Particle Relative Time"))
		{
			GetActiveChunk().Append("float " + ID + " = 0.0;\n");
			return;
		}
		GetActiveChunk().Append("float " + ID + " = ParticleLife;\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	void FMaterialCompiler::ParticleRandom(const FString& ID, CMaterialGraphNode* Node)
	{
		if (RejectOutsideParticle(Node, "Particle Random"))
		{
			GetActiveChunk().Append("float " + ID + " = 0.0;\n");
			return;
		}
		GetActiveChunk().Append("float " + ID + " = ParticleSeedRandom;\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	void FMaterialCompiler::ParticleSpeed(const FString& ID, CMaterialGraphNode* Node)
	{
		if (RejectOutsideParticle(Node, "Particle Speed"))
		{
			GetActiveChunk().Append("float " + ID + " = 0.0;\n");
			return;
		}
		GetActiveChunk().Append("float " + ID + " = length(ParticleVelocity);\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	void FMaterialCompiler::ParticleDirection(const FString& ID, CMaterialGraphNode* Node)
	{
		if (RejectOutsideParticle(Node, "Particle Direction"))
		{
			GetActiveChunk().Append("float3 " + ID + " = float3(0.0, 1.0, 0.0);\n");
			return;
		}
		// A particle that has not moved has no direction, and normalizing it would be a NaN.
		GetActiveChunk().Append("float3 " + ID + " = (dot(ParticleVelocity, ParticleVelocity) > 1e-8) ? "
		                        "normalize(ParticleVelocity) : float3(0.0, 1.0, 0.0);\n");
		RegisterDeriv(ID, EDerivState::Zero);
		}

	// Terrain

	void FMaterialCompiler::TerrainLayerWeight(const FString& ID, uint32 LayerIndex, CMaterialGraphNode* Node)
	{
		if (CurrentMaterialType != EMaterialType::Terrain)
		{
			EdNodeGraph::FError Error;
			Error.Node = Node;
			Error.Name = "Invalid Material Type";
			Error.Description = "TerrainLayerWeight is only usable in Terrain materials.";
			AddError(Error);
			GetActiveChunk().Append("float " + ID + " = 0.0;\n");
			return;
		}

		LayerIndex = Math::Min(LayerIndex, 7u);
		constexpr const char* kSwizzles[4] = { "x", "y", "z", "w" };
		const char* Half = LayerIndex < 4u ? "Low." : "High.";
		GetActiveChunk().Append("float " + ID + " = GetTerrainLayerWeights8(HeightUV)." + FString(Half) + FString(kSwizzles[LayerIndex % 4u]) + ";\n");
	}

	void FMaterialCompiler::TerrainLayerWeights(const FString& ID, CMaterialGraphNode* Node)
	{
		if (CurrentMaterialType != EMaterialType::Terrain)
		{
			EdNodeGraph::FError Error;
			Error.Node = Node;
			Error.Name = "Invalid Material Type";
			Error.Description = "TerrainLayerWeights is only usable in Terrain materials.";
			AddError(Error);
			GetActiveChunk().Append("float4 " + ID + " = float4(1.0, 0.0, 0.0, 0.0);\n");
			return;
		}

		GetActiveChunk().Append("float4 " + ID + " = GetTerrainLayerWeights4(HeightUV);\n");
	}

	void FMaterialCompiler::TerrainLayerBlend(CMaterialInput* const (&Layers)[8])
	{
		FString OwningNode = Layers[0]->GetOwningNode()->GetNodeFullName();

		if (CurrentMaterialType != EMaterialType::Terrain)
		{
			EdNodeGraph::FError Error;
			Error.Node = Layers[0]->GetOwningNode<CMaterialGraphNode>();
			Error.Name = "Invalid Material Type";
			Error.Description = "TerrainLayerBlend is only usable in Terrain materials.";
			AddError(Error);
			GetActiveChunk().Append("float3 " + OwningNode + " = float3(0.0);\n");
			return;
		}

		auto Coerce = [](const FInputValue& V) -> FString
		{
			if (V.ComponentCount >= 4)
			{
				return "float3(" + V.Value + GetSwizzleForMask(V.Mask) + ".xyz)";
			}
			if (V.ComponentCount == 3)
			{
				return V.Value + GetSwizzleForMask(V.Mask);
			}
			if (V.ComponentCount == 2)
			{
				return "float3(" + V.Value + GetSwizzleForMask(V.Mask) + ", 0.0)";
			}
			return "float3(" + V.Value + GetSwizzleForMask(V.Mask) + ")";
		};

		// The blend formula lives once, in BlendTerrainLayers8 of TerrainData.slang, shared with the default terrain material.
		FString Call = "float3 " + OwningNode + " = BlendTerrainLayers8(";
		for (CMaterialInput* Layer : Layers)
		{
			Call += Coerce(GetTypedInputValue(Layer, "float3(0.0)")) + ", ";
		}
		GetActiveChunk().Append(Call + "HeightUV);\n");
	}

	void FMaterialCompiler::GetBoundTextures(TVector<TStrongObjectPtr<CTexture>>& Images)
	{
		Images = BoundImages;
	}

	void FMaterialCompiler::AddRaw(const FString& Raw)
	{
		GetActiveChunk().Append(Raw);
	}
}
