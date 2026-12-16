#include "MCPServer.h"

#include "Agent/AgentToolCall.h"
#include "Agent/AgentToolRegistry.h"
#include "Agent/AgentToolSchema.h"
#include "Asset/AssetOps.h"
#include "Core/Plugin/MountRoots.h"
#include "Containers/Algorithm.h"
#include "Core/Delegates/CoreDelegates.h"
#include "Core/Object/Package/Package.h"
#include "FileSystem/FileSystem.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Log/Log.h"
#include "LuminaEditor.h"
#include "MCPEditorModule.h"
#include "MCPEditorSessionTools.h"
#include "MCPToolsetTools.h"
#include "Paths/Paths.h"
#include "Platform/Time/PlatformTime.h"

namespace Lumina::MCP
{
    namespace MCPServerInternal
    {
        // Bump when the protocol revision this speaks changes, and recheck tools against the new one.
        constexpr const char* GProtocolVersion = "2025-06-18";

        constexpr const char* GServerName    = "Lumina";
        constexpr const char* GServerVersion = "0.1.0";

        constexpr const char* GOwner = "MCPEditor";

        constexpr FStringView GSessionHeader = "Mcp-Session-Id";

        // Read up front by clients that defer tools, so it says where ids come from and how results are shaped.
        constexpr const char* GServerInstructions =
            "Tools that inspect and edit the open Lumina editor, grouped in toolsets: scene and entities (scene, entity), assets, "
            "materials, particles, anim graphs, state trees, sequences, data tables, terrain, prefabs, profiling (engine, profiler) "
            "and editor control (editor). list_toolsets names every tool, describe_toolset gives one toolset's argument schemas, "
            "and call_tool runs a tool by its full name, such as scene.find. Entity ids come from scene.find and asset paths or GUIDs "
            "from assets.search; never build either by hand. Results leave out empty strings, false and empty lists, so a missing "
            "field is empty. An unknown argument is refused with the tool's field names.";

        constexpr const char* GCallToolDescription =
            "Run any tool from list_toolsets by its full name, passing Arguments shaped by its schema from describe_toolset. "
            "The reply is that tool's own result.";

        // Spec clients that read only text get the result as JSON text, while ones that read structuredContent drop it.
        FJsonValue MakeContent(FStringView Text)
        {
            FJsonValue Block = FJsonValue::MakeObject();
            Block.Set("type", "text");
            Block.Set("text", Text);

            FJsonValue Content = FJsonValue::MakeArray();
            Content.Add(Move(Block));
            return Content;
        }

        FJsonValue MakeToolEntry(const Agent::FTool& Tool)
        {
            FJsonValue Entry = FJsonValue::MakeObject();
            Entry.Set("name", Tool.Name);
            Entry.Set("description", Tool.Description);
            Entry.Set("inputSchema", Agent::GenerateArgumentsSchema(Tool).Schema);
            if (Tool.Effect == Agent::EToolEffect::ReadOnly)
            {
                // Lets a client run these side by side and retry them after a dropped connection.
                Entry.Set("annotations", FJsonValue::MakeObject({ { "readOnlyHint", true } }));
            }
            return Entry;
        }

        FJsonValue MakeErrorPayload(FStringView Message)
        {
            FJsonValue Payload = FJsonValue::MakeObject();
            Payload.Set("content", MakeContent(Message));
            Payload.Set("isError", true);
            return Payload;
        }

        // A failure here never reached the tool, so it is a protocol error rather than a tool that ran and failed.
        JsonRpc::FResponse CallTool(FStringView ToolName, FJsonValue Given)
        {
            Agent::FTool Tool;
            if (!Agent::FToolRegistry::Get().TryGetTool(ToolName, Tool))
            {
                return JsonRpc::FResponse::Failure(JsonRpc::EErrorCode::MethodNotFound,
                    FStringView(Lumina::Format("No tool is named '{}'. list_toolsets names them.", ToolName)));
            }

            const Agent::FToolCallResult Call = Agent::CallTool(Tool, Move(Given));
            if (!Call.ArgumentError.IsEmpty())
            {
                return JsonRpc::FResponse::Failure(JsonRpc::EErrorCode::InvalidParams, FStringView(Call.ArgumentError));
            }

            // A tool that ran and failed says so in its result rather than as a transport error.
            if (Call.Failed())
            {
                return JsonRpc::FResponse::Success(MakeErrorPayload(FStringView(Call.Failure)));
            }

            FJsonValue Payload = FJsonValue::MakeObject();
            Payload.Set("content", MakeContent(FStringView(Call.Structured.ToString())));
            Payload.Set("isError", false);
            Payload.Set("structuredContent", Call.Structured);
            return JsonRpc::FResponse::Success(Payload);
        }

        // Every failure comes back as a tool error, since a client that reaches tools only through here reads nothing else.
        JsonRpc::FResponse CallThroughCallTool(const FJsonValue& Given)
        {
            const FJsonValue& ToolName = Given["Tool"];
            if (!ToolName.IsString())
            {
                return JsonRpc::FResponse::Success(MakeErrorPayload("call_tool needs Tool, the full name of a tool from list_toolsets."));
            }

            if (ToolName.AsString() == GCallToolName)
            {
                return JsonRpc::FResponse::Success(MakeErrorPayload("call_tool cannot run itself."));
            }

            // Arguments may arrive as JSON text, since its schema takes any value.
            FJsonValue Arguments = Given["Arguments"];
            if (Arguments.IsString() && !FJsonValue::Parse(Arguments.AsString(), Arguments))
            {
                Arguments = FJsonValue();
            }
            if (Arguments.IsNull())
            {
                Arguments = FJsonValue::MakeObject();
            }
            if (!Arguments.IsObject())
            {
                return JsonRpc::FResponse::Success(MakeErrorPayload("Arguments has to be a JSON object."));
            }

            JsonRpc::FResponse Response = CallTool(ToolName.AsString(), Move(Arguments));
            if (Response.Error)
            {
                return JsonRpc::FResponse::Success(MakeErrorPayload(FStringView(Response.Error->Message)));
            }
            return Response;
        }

        // The host without its port, so 127.0.0.1:8787 and localhost both read as loopback.
        bool IsLoopbackHost(FStringView Authority)
        {
            FStringView Host = Authority;
            if (Host.StartsWith('['))
            {
                const int32 Close = Host.Find(']');
                Host = Close == Constants::kIndexNone ? Host : Host.Left(Close + 1);
            }
            else if (const int32 Colon = Host.Find(':'); Colon != Constants::kIndexNone)
            {
                Host = Host.Left(Colon);
            }
            return Host == "127.0.0.1" || Host == "[::1]" || EqualsIgnoreCase(Host, FStringView("localhost"));
        }

        // A web page can reach loopback, and DNS rebinding can make it look same origin, so both headers have to name this machine.
        bool IsLoopbackRequest(const Http::FRequest& Request)
        {
            const FStringView Host = Request.FindHeader("Host");
            if (!Host.IsEmpty() && !IsLoopbackHost(Host))
            {
                return false;
            }

            const FStringView Origin = Request.FindHeader("Origin");
            if (Origin.IsEmpty())
            {
                return true;
            }
            for (const FStringView Scheme : { FStringView("http://"), FStringView("https://") })
            {
                if (Origin.StartsWith(Scheme))
                {
                    return IsLoopbackHost(Origin.RightChop(Scheme.Len()));
                }
            }
            return false;
        }
    }

    using namespace MCPServerInternal;

    FServer::FServer()
    {
        RegisterProtocolMethods();
    }

    FServer::~FServer()
    {
        Stop();
    }

    bool FServer::Start(const FServerSettings& InSettings)
    {
        if (IsRunning())
        {
            LOG_WARN("[MCP] The server is already listening on port {}.", GetBoundPort());
            return false;
        }

        Settings = InSettings;

        Agent::FToolRegistry::Get().RegisterAllToolsets(GOwner);
        BindEditorInputPump();
        PostEngineInitHandle = FCoreDelegates::OnPostEngineInit.AddLambda([this]()
        {
            if (IsRunning())
            {
                Agent::FToolRegistry::Get().RegisterAllToolsets(GOwner);
            }
        });

        Http::FServerParams Params;
        Params.Port = Settings.Port;

        // Loopback only, since anything that reaches this endpoint can drive the editor.
        Params.bLoopbackOnly = true;

        const auto Handler = [this](const Http::FRequest& Request)
        {
            return Route(Request);
        };
        bool bStarted = Transport.Start(Params, Handler);

        // A second editor on another project keeps its endpoint on a free port, which its service record names.
        if (!bStarted && Params.Port != 0)
        {
            LOG_WARN("[MCP] Port {} is taken, so the endpoint listens on a free one.", Params.Port);
            Params.Port = 0;
            bStarted = Transport.Start(Params, Handler);
        }

        if (!bStarted)
        {
            LOG_ERROR("[MCP] Failed to listen on port {}.", Settings.Port);
            return false;
        }

        if (Global::GEditorEngine != nullptr)
        {
            Global::GEditorEngine->GetService().Publish(GetBoundPort(), Settings.Endpoint.View());
        }

        LOG_INFO("[MCP] Listening on loopback port {} at endpoint {}.", GetBoundPort(), Settings.Endpoint);
        return true;
    }

    void FServer::Stop()
    {
        if (Transport.IsRunning())
        {
            LOG_INFO("[MCP] Shutting down.");
            if (Global::GEditorEngine != nullptr)
            {
                Global::GEditorEngine->GetService().Retract();
            }
        }

        Transport.Stop();
        KeptLoaded.Reset();

        FCoreDelegates::OnPostEngineInit.Remove(PostEngineInitHandle);
        UnbindEditorInputPump();
        Agent::FToolRegistry::Get().UnregisterOwner(GOwner);
    }

    void FServer::KeepLoaded(CObject* Object)
    {
        if (Object != nullptr && !Algo::AnyOf(KeptLoaded, [Object](const TStrongObjectPtr<CObject>& Kept) { return Kept.Get() == Object; }))
        {
            KeptLoaded.Emplace(Object);
        }
    }

    void KeepAssetLoaded(CObject* Asset)
    {
        if (FServer* Server = FMCPEditorModule::GetServer())
        {
            Server->KeepLoaded(Asset);
        }
    }

    void MarkAssetDirty(const CObject* Asset)
    {
        if (CPackage* Package = Asset != nullptr ? Asset->GetPackage() : nullptr)
        {
            Package->MarkDirty();
        }
    }

    bool IsWellFormedAssetPath(const FString& Path, FString& OutError)
    {
        if (Path.IsEmpty() || Path[0] != '/')
        {
            OutError = "A path has to start at a mount root, such as /Game/Content.";
            return false;
        }

        if (Path.Find("..") != Constants::kIndexNone || Path.Find("//") != Constants::kIndexNone)
        {
            OutError = "A path cannot contain .. or an empty step.";
            return false;
        }

        return true;
    }

    bool MakeNewAssetPath(const FString& Folder, const FString& Name, FFixedString& OutPath, FString& OutError)
    {
        if (!IsWellFormedAssetPath(Folder, OutError))
        {
            return false;
        }

        if (!MountRoots::IsInFolder(FStringView(Folder), MountRoots::kContent))
        {
            OutError = "Assets belong under a Content folder such as /Game/Content, since nothing scans for assets elsewhere.";
            return false;
        }

        if (!VFS::IsDirectory(Folder))
        {
            OutError = Lumina::Format("{} is not a folder. Use assets.create_folder first.", Folder);
            return false;
        }

        FString LeafReason;
        if (!AssetOps::IsValidLeafName(FStringView(Name), &LeafReason))
        {
            OutError = Lumina::Format("'{}' is not a valid asset name. {}", Name, LeafReason);
            return false;
        }

        OutPath = Paths::Combine(FStringView(Folder), FStringView(Name));
        CPackage::AddPackageExt(OutPath);

        if (VFS::Exists(OutPath))
        {
            OutError = Lumina::Format("{} already exists.", OutPath);
            return false;
        }

        return true;
    }

    void FServer::RegisterProtocolMethods()
    {
        Dispatcher.RegisterMethod(GOwner, "initialize", [](const JsonRpc::FRequest&)
        {
            FJsonValue Result = FJsonValue::MakeObject();
            Result.Set("protocolVersion", GProtocolVersion);

            // Only tools are offered so far, so no resource or prompt capability is advertised.
            Result.Set("capabilities", FJsonValue::MakeObject({ { "tools", FJsonValue::MakeObject() } }));
            Result.Set("serverInfo", FJsonValue::MakeObject({ { "name", GServerName }, { "version", GServerVersion } }));
            Result.Set("instructions", GServerInstructions);

            return JsonRpc::FResponse::Success(Result);
        });

        Dispatcher.RegisterMethod(GOwner, "notifications/initialized", [](const JsonRpc::FRequest&)
        {
            return JsonRpc::FResponse::Success(FJsonValue::MakeObject());
        });

        Dispatcher.RegisterMethod(GOwner, "ping", [](const JsonRpc::FRequest&)
        {
            return JsonRpc::FResponse::Success(FJsonValue::MakeObject());
        });

        Dispatcher.RegisterMethod(GOwner, "tools/list", [](const JsonRpc::FRequest&)
        {
            FJsonValue Tools = FJsonValue::MakeArray();

            // Toolset tools run through call_tool instead, so a session pays for three schemas rather than every tool's.
            Agent::FToolRegistry::Get().ForEachTool([&Tools](const Agent::FTool& Tool)
            {
                if (GetToolsetName(Tool.Name).IsEmpty())
                {
                    Tools.Add(MakeToolEntry(Tool));
                }
            });
            Agent::FTool CallToolEntry;
            CallToolEntry.Name        = GCallToolName;
            CallToolEntry.Description = GCallToolDescription;
            CallToolEntry.ParamsType  = SCallToolParams::StaticStruct();
            CallToolEntry.Effect      = Agent::EToolEffect::Mutating;
            Tools.Add(MakeToolEntry(CallToolEntry));

            FJsonValue Result = FJsonValue::MakeObject();
            Result.Set("tools", Move(Tools));
            return JsonRpc::FResponse::Success(Result);
        });

        Dispatcher.RegisterMethod(GOwner, "tools/call", [](const JsonRpc::FRequest& Request)
        {
            const FJsonValue& Name = Request.Params["name"];
            if (!Name.IsString())
            {
                return JsonRpc::FResponse::Failure(JsonRpc::EErrorCode::InvalidParams,
                    "A tool call needs a string name.");
            }

            const FJsonValue& Arguments = Request.Params["arguments"];
            FJsonValue Given = Arguments.IsObject() ? Arguments : FJsonValue::MakeObject();

            // A toolset tool is still callable by its own name, for clients that speak JSON-RPC directly.
            return Name.AsString() == GCallToolName ? CallThroughCallTool(Move(Given)) : CallTool(Name.AsString(), Move(Given));
        });
    }

    Http::FResponse FServer::Route(const Http::FRequest& Request)
    {
        if (!IsLoopbackRequest(Request))
        {
            return Http::FResponse::Empty(403, "Forbidden");
        }

        if (Request.Target != Settings.Endpoint)
        {
            return Http::FResponse::Empty(404, "Not Found");
        }

        if (Global::GEditorEngine != nullptr)
        {
            Global::GEditorEngine->GetService().MarkActivity();
        }

        // A stream is what a GET would open, and nothing here pushes messages the client did not ask for.
        if (Request.Method == "GET")
        {
            return Http::FResponse::Empty(405, "Method Not Allowed");
        }

        const FStringView Session = Request.FindHeader(GSessionHeader);

        // The session only labels the client in the log, so ending one has nothing else to release.
        if (Request.Method == "DELETE")
        {
            Log.RecordDisconnect(Session);
            return Http::FResponse::Empty(204, "No Content");
        }

        if (Request.Method != "POST")
        {
            return Http::FResponse::Empty(405, "Method Not Allowed");
        }

        const FStringView ContentType = Request.FindHeader("Content-Type");
        if (!ContentType.IsEmpty() && ContentType.Find("application/json") == Constants::kIndexNone)
        {
            return Http::FResponse::Empty(415, "Unsupported Media Type");
        }

        FReply Reply = HandleMessage(FStringView(Request.Body), Session);

        // A notification produces nothing to send, which over HTTP is an accepted empty response.
        if (Reply.Body.IsEmpty())
        {
            return Http::FResponse::Empty(202, "Accepted");
        }

        Http::FResponse Response = Http::FResponse::Json(Move(Reply.Body));
        if (!Reply.OpenedSession.IsEmpty())
        {
            Response.ExtraHeaders.Add({ FString(GSessionHeader), Move(Reply.OpenedSession) });
        }
        return Response;
    }

    FServer::FReply FServer::HandleMessage(FStringView Message, FStringView Session)
    {
        const PlatformTime::FStopwatch Stopwatch;

        FReply Reply;
        Reply.Body = Dispatcher.HandleMessage(Message);
        Reply.OpenedSession = Log.Record(Session, Message, FStringView(Reply.Body), Stopwatch.ElapsedMilliseconds());
        return Reply;
    }
}
