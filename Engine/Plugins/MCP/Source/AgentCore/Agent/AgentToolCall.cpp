#include "AgentCorePCH.h"
#include "Agent/AgentToolCall.h"

#include "Agent/AgentGameThread.h"
#include "Agent/AgentToolMarshal.h"
#include "Containers/Function.h"
#include "Containers/StringFormat.h"
#include "Core/Reflection/Type/Function.h"
#include "Core/Reflection/Type/LuminaTypes.h"

#include <exception>

namespace Lumina::Agent
{
    namespace AgentToolCallInternal
    {
        // A RawJson string field takes any JSON value, re-encoded as text so a model need not double-quote it.
        void EncodeRawJsonArguments(CStruct* ParamsType, FJsonValue& Arguments)
        {
            if (ParamsType == nullptr || !Arguments.IsObject())
            {
                return;
            }

            ParamsType->ForEachProperty<FProperty>([&Arguments](FProperty* Property)
            {
                if (Property == nullptr || Property->GetType() != EPropertyTypeFlags::String
                    || !Property->HasEditorFlag(EPropertyEditorFlags::RawJson))
                {
                    return;
                }

                FJsonValue* Found = Arguments.Find(FStringView(Property->GetPropertyName().ToString()));
                if (Found == nullptr)
                {
                    return;
                }

                if (!Found->IsString())
                {
                    *Found = FJsonValue(Found->ToString());
                    return;
                }

                // A string that is not itself JSON is a plain string, so it is quoted rather than refused.
                FJsonValue Parsed;
                if (!FJsonValue::Parse(Found->AsString(), Parsed))
                {
                    *Found = FJsonValue(Found->ToString());
                }
            });
        }

        // The lone struct parameter on one side of the call, which registration found when it set ParamsType or ResultType.
        FProperty* FindStructParam(const FFunction& Function, bool bOutput)
        {
            for (FProperty* Property : Function.GetArguments())
            {
                if (Property->IsOutParam() == bOutput)
                {
                    return Property;
                }
            }
            return nullptr;
        }

        // A tool that throws reports the failure instead of ending the editor, and a busy editor times out rather than hangs.
        FString RunOnToolThread(const FTool& Tool, const TFunction<FString()>& Body)
        {
            FString Failure;
            const auto Invoke = [&Body, &Failure]()
            {
                try
                {
                    Failure = Body();
                }
                catch (const std::exception& Exception)
                {
                    Failure = FString("The tool failed: ") + Exception.what();
                }
            };

            if (Tool.Thread != EToolThread::GameThread)
            {
                Invoke();
            }
            else if (FGameThreadGate::Run(Invoke, FGameThreadGate::GetDefaultTimeoutMilliseconds()) == EGameThreadResult::TimedOut)
            {
                Failure = "The editor did not run this in time. It may be busy.";
            }
            return Failure;
        }
    }

    using namespace AgentToolCallInternal;

    FToolCallResult CallTool(const FTool& Tool, FJsonValue Arguments)
    {
        FToolCallResult Call;
        if (Tool.Function == nullptr)
        {
            Call.Failure = "The tool has no function to run.";
            return Call;
        }

        EncodeRawJsonArguments(Tool.ParamsType, Arguments);

        const FFunction& Function = *Tool.Function;
        FFunctionFrame Frame(Function);

        FProperty* ParamsSlot = Tool.ParamsType != nullptr ? FindStructParam(Function, false) : nullptr;
        const FMarshalResult Read = ParamsSlot != nullptr
            ? ReadStruct(Arguments, Tool.ParamsType, ParamsSlot->GetValuePtr<void>(Frame.GetMemory()))
            : ReadFunctionArguments(Arguments, Function, Frame.GetMemory());
        if (!Read.IsValid())
        {
            Call.ArgumentError = Lumina::Format("{}: {}", Tool.Name, Read.Error);
            return Call;
        }

        Call.Failure = RunOnToolThread(Tool, [&Frame]()
        {
            Frame.Invoke(nullptr);
            return Frame.Return<FString>();
        });
        if (Call.Failed())
        {
            return Call;
        }

        FProperty* ResultSlot = Tool.ResultType != nullptr ? FindStructParam(Function, true) : nullptr;
        const FMarshalResult Written = ResultSlot != nullptr
            ? WriteStruct(Tool.ResultType, ResultSlot->GetValuePtr<void>(Frame.GetMemory()), Call.Structured)
            : WriteFunctionOutputs(Function, Frame.GetMemory(), Call.Structured);
        if (!Written.IsValid())
        {
            Call.Structured = FJsonValue();
            Call.Failure    = Written.Error;
        }
        else if (ResultSlot != nullptr)
        {
            CompactResult(Tool.ResultType, Call.Structured);
        }
        return Call;
    }

    FSchemaResult GenerateArgumentsSchema(const FTool& Tool)
    {
        if (Tool.ParamsType != nullptr)
        {
            return GenerateSchema(Tool.ParamsType);
        }

        FSchemaResult Result;
        if (Tool.Function == nullptr)
        {
            Result.Error = "The tool has no function to describe.";
            return Result;
        }

        FJsonValue Properties = FJsonValue::MakeObject();
        for (FProperty* Property : Tool.Function->GetArguments())
        {
            if (Property->IsOutParam())
            {
                continue;
            }

            FSchemaResult Field = GeneratePropertySchema(Property);
            if (!Field.IsValid())
            {
                Result.Error = Field.Error;
                return Result;
            }

            // A null schema is a field kept out of view on purpose.
            if (!Field.Schema.IsNull())
            {
                if (FJsonValue Default = GetArgumentDefault(*Property); !Default.IsNull())
                {
                    Field.Schema.Set("default", Move(Default));
                }
                Properties.Set(FStringView(FString(*Property->GetPropertyName().ToString())), Move(Field.Schema));
            }
        }

        Result.Schema = FJsonValue::MakeObject({ { "type", "object" }, { "properties", Move(Properties) } });
        return Result;
    }
}
