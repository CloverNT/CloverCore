#include <CloverNT/API/Command/Command.hpp>
#include <CloverNT/API/Utils/String.hpp>
#include <CloverNT/Core/Bindings/CommandBinding.hpp>
#include <CloverNT/Core/JsHost/JsRuntimeState.hpp>
#include <CloverNT/Core/JsHost/ReflectBridge.hpp>
#include <CloverNT/Core/JsHost/Support.hpp>

#include <Alka/Alka.hpp>

#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace CloverNT::Core::Bindings {

namespace {

    template <class T>
    auto UnwrapOrThrow(Expected<T> res) -> T {
        if (!res) {
            throw Alka::JsException(res.error().message);
        }
        if constexpr (!std::is_void_v<T>) {
            return std::move(*res);
        }
    }

    [[nodiscard]] auto ParseOutputLevel(const std::optional<std::string>& raw) -> Command::CommandOutputLevel {
        if (!raw.has_value()) {
            return Command::CommandOutputLevel::Info;
        }
        if (Utils::IequalsAscii(*raw, "success")) {
            return Command::CommandOutputLevel::Success;
        }
        if (Utils::IequalsAscii(*raw, "warn") || Utils::IequalsAscii(*raw, "warning")) {
            return Command::CommandOutputLevel::Warn;
        }
        if (Utils::IequalsAscii(*raw, "error")) {
            return Command::CommandOutputLevel::Error;
        }
        return Command::CommandOutputLevel::Info;
    }

    [[nodiscard]] auto FromParamSchemaDto(const CommandParamSchemaDto& dto) -> Command::CommandParamSchema {
        Command::CommandParamSchema s;
        s.name = dto.name;
        if (dto.description.has_value()) {
            s.description = *dto.description;
        }
        s.kind           = Command::ParseCommandParamKind(dto.kind).value_or(Command::CommandParamKind::String);
        s.typeName       = dto.typeName.has_value() && !dto.typeName->empty()
                                   ? *dto.typeName
                                   : std::string(Command::CommandParamKindName(s.kind));
        s.optional       = dto.optional.value_or(false);
        s.hasDefault     = dto.hasDefault.value_or(false);
        s.defaultDisplay = dto.defaultDisplay.value_or("");
        s.fallbackQuote  = dto.fallbackQuote.value_or(false);
        s.minValue       = dto.minValue;
        s.maxValue       = dto.maxValue;
        if (dto.minLength.has_value()) {
            s.minLength = static_cast<std::size_t>(*dto.minLength);
        }
        if (dto.maxLength.has_value()) {
            s.maxLength = static_cast<std::size_t>(*dto.maxLength);
        }
        if (dto.pattern.has_value()) {
            s.pattern = *dto.pattern;
        }
        if (dto.enumValues.has_value()) {
            s.enumValues = *dto.enumValues;
        }
        if (dto.softEnumName.has_value()) {
            s.softEnumName = *dto.softEnumName;
        }
        return s;
    }

    [[nodiscard]] auto ToParamSchemaDto(const Command::CommandParamSchema& s) -> CommandParamSchemaDto {
        CommandParamSchemaDto dto;
        dto.name           = s.name;
        dto.description    = s.description;
        dto.kind           = std::string(Command::CommandParamKindName(s.kind));
        dto.typeName       = s.typeName;
        dto.optional       = s.optional;
        dto.hasDefault     = s.hasDefault;
        dto.defaultDisplay = s.defaultDisplay;
        dto.fallbackQuote  = s.fallbackQuote;
        dto.minValue       = s.minValue;
        dto.maxValue       = s.maxValue;
        if (s.minLength.has_value()) {
            dto.minLength = static_cast<std::uint32_t>(*s.minLength);
        }
        if (s.maxLength.has_value()) {
            dto.maxLength = static_cast<std::uint32_t>(*s.maxLength);
        }
        if (!s.pattern.empty()) {
            dto.pattern = s.pattern;
        }
        if (!s.enumValues.empty()) {
            dto.enumValues = s.enumValues;
        }
        if (!s.softEnumName.empty()) {
            dto.softEnumName = s.softEnumName;
        }
        return dto;
    }

    [[nodiscard]] auto FromFlagSchemaDto(const CommandFlagSchemaDto& dto) -> Command::CommandFlagSchema {
        Command::CommandFlagSchema f;
        f.name = dto.name;
        if (dto.shortName.has_value() && !dto.shortName->empty()) {
            f.shortName = (*dto.shortName)[0];
        }
        if (dto.description.has_value()) {
            f.description = *dto.description;
        }
        if (dto.kind.has_value()) {
            f.kind = Command::ParseCommandParamKind(*dto.kind).value_or(Command::CommandParamKind::Bool);
        } else {
            f.kind = Command::CommandParamKind::Bool;
        }
        f.typeName = dto.typeName.has_value() && !dto.typeName->empty()
                             ? *dto.typeName
                             : std::string(Command::CommandParamKindName(f.kind));
        if (dto.enumValues.has_value()) {
            f.enumValues = *dto.enumValues;
        }
        if (dto.softEnumName.has_value()) {
            f.softEnumName = *dto.softEnumName;
        }
        return f;
    }

    [[nodiscard]] auto ToFlagSchemaDto(const Command::CommandFlagSchema& f) -> CommandFlagSchemaDto {
        CommandFlagSchemaDto dto;
        dto.name = f.name;
        if (f.shortName != '\0') {
            dto.shortName = std::string(1u, f.shortName);
        }
        dto.description = f.description;
        dto.kind        = std::string(Command::CommandParamKindName(f.kind));
        dto.typeName    = f.typeName;
        if (!f.enumValues.empty()) {
            dto.enumValues = f.enumValues;
        }
        if (!f.softEnumName.empty()) {
            dto.softEnumName = f.softEnumName;
        }
        return dto;
    }

    [[nodiscard]] auto ToMetaDto(Alka::ConvertCtx& cx, const Command::CommandMeta& meta) -> CommandMetaDto {
        CommandMetaDto dto;
        dto.name           = meta.name;
        dto.pluginName     = meta.pluginName;
        dto.qualifiedName  = meta.qualifiedName;
        dto.description    = meta.description;
        dto.aliases        = meta.aliases;
        dto.scopes         = Command::FormatCommandScopes(meta.scopes);
        dto.minRole        = std::string(Command::CommandRoleName(meta.minRole));
        dto.permission     = meta.permission;
        dto.prefixMode     = std::string(Command::CommandPrefixModeName(meta.prefixMode));
        dto.customPrefixes = meta.customPrefixes;
        dto.priority       = meta.priority;
        dto.hidden         = meta.hidden;
        dto.requireMention = meta.requireMention;
        dto.replyOnError   = meta.replyOnError;

        dto.overloads.reserve(meta.overloads.size());
        for (const auto& [params, flags, description, usage]: meta.overloads) {
            CommandOverloadMetaDto ovDto;
            ovDto.description = description;
            ovDto.usage       = usage;
            ovDto.params.reserve(params.size());
            for (const auto& p: params) {
                ovDto.params.push_back(ToParamSchemaDto(p));
            }
            ovDto.flags.reserve(flags.size());
            for (const auto& f: flags) {
                ovDto.flags.push_back(ToFlagSchemaDto(f));
            }
            dto.overloads.push_back(std::move(ovDto));
        }

        const auto subsArr = v8::Array::New(cx.mIsolate, static_cast<int>(meta.subcommands.size()));
        for (std::size_t i = 0; i < meta.subcommands.size(); ++i) {
            auto subDto = ToMetaDto(cx, meta.subcommands[i]);
            (void) subsArr->Set(cx.mContext, static_cast<std::uint32_t>(i), Alka::toJs(cx, subDto));
        }
        dto.subcommands = JsAny(cx, subsArr);
        return dto;
    }

    [[nodiscard]] auto FromOriginInput(const std::optional<CommandOriginInputDto>& input,
                                       const std::string& defaultPlugin) -> Command::CommandOrigin {
        Command::CommandOrigin origin = Command::CommandOrigin::Programmatic(defaultPlugin);
        if (!input.has_value()) {
            return origin;
        }
        if (input->kind.has_value()) {
            if (const auto parsed = Command::ParseCommandOriginKind(*input->kind); parsed.has_value()) {
                origin.kind = *parsed;
            } else {
                throw Alka::JsException("invalid command origin kind: " + *input->kind);
            }
        }
        if (input->senderUin.has_value()) {
            origin.senderUin = *input->senderUin;
        }
        if (input->senderUid.has_value()) {
            origin.senderUid = *input->senderUid;
        }
        if (input->senderName.has_value()) {
            origin.senderName = *input->senderName;
        }
        if (input->senderCard.has_value()) {
            origin.senderCard = *input->senderCard;
        }
        if (input->senderRole.has_value()) {
            origin.senderRole = *input->senderRole;
        }
        if (input->groupId.has_value()) {
            origin.groupId = *input->groupId;
        }
        if (input->groupName.has_value()) {
            origin.groupName = *input->groupName;
        }
        if (input->chatType.has_value()) {
            origin.chatType = *input->chatType;
        }
        if (input->peerUid.has_value()) {
            origin.peerUid = *input->peerUid;
        }
        if (input->peerUin.has_value()) {
            origin.peerUin = *input->peerUin;
        }
        if (input->selfUin.has_value()) {
            origin.selfUin = *input->selfUin;
        }
        if (input->selfUid.has_value()) {
            origin.selfUid = *input->selfUid;
        }
        if (input->msgId.has_value()) {
            origin.msgId = *input->msgId;
        }
        if (input->msgSeq.has_value()) {
            origin.msgSeq = *input->msgSeq;
        }
        if (input->timestamp.has_value()) {
            origin.timestamp = *input->timestamp;
        }
        if (input->sourcePlugin.has_value()) {
            origin.sourcePlugin = *input->sourcePlugin;
        }
        if (input->quote.has_value()) {
            origin.quote = *input->quote;
        }
        if (input->quotedSegments.has_value()) {
            origin.quotedSegments = *input->quotedSegments;
        }
        return origin;
    }

    [[nodiscard]] auto OriginToJsObject(v8::Isolate*                  isolate,
                                        const v8::Local<v8::Context>  context,
                                        const Command::CommandOrigin& origin) -> v8::Local<v8::Object> {
        Alka::ConvertCtx cx{isolate, context};
        const auto       obj = v8::Object::New(isolate);
        JsHost::SetProperty(context, obj, "kind", JsHost::V8Str(isolate, Command::CommandOriginKindName(origin.kind)));
        JsHost::SetProperty(context, obj, "senderUin", v8::Number::New(isolate, static_cast<double>(origin.senderUin)));
        JsHost::SetProperty(context, obj, "senderUid", JsHost::V8Str(isolate, origin.senderUid));
        JsHost::SetProperty(context, obj, "senderName", JsHost::V8Str(isolate, origin.senderName));
        JsHost::SetProperty(context, obj, "senderCard", JsHost::V8Str(isolate, origin.senderCard));
        JsHost::SetProperty(context, obj, "senderRole", JsHost::V8Str(isolate, origin.senderRole));
        JsHost::SetProperty(context, obj, "groupId", v8::Number::New(isolate, static_cast<double>(origin.groupId)));
        JsHost::SetProperty(context, obj, "groupName", JsHost::V8Str(isolate, origin.groupName));
        JsHost::SetProperty(context, obj, "chatType", v8::Integer::New(isolate, origin.chatType));
        JsHost::SetProperty(context, obj, "peerUid", JsHost::V8Str(isolate, origin.peerUid));
        JsHost::SetProperty(context, obj, "peerUin", v8::Number::New(isolate, static_cast<double>(origin.peerUin)));
        JsHost::SetProperty(context, obj, "selfUin", v8::Number::New(isolate, static_cast<double>(origin.selfUin)));
        JsHost::SetProperty(context, obj, "selfUid", JsHost::V8Str(isolate, origin.selfUid));
        JsHost::SetProperty(context, obj, "msgId", JsHost::V8Str(isolate, origin.msgId));
        JsHost::SetProperty(context, obj, "msgSeq", v8::Number::New(isolate, static_cast<double>(origin.msgSeq)));
        JsHost::SetProperty(context, obj, "timestamp", v8::Number::New(isolate, static_cast<double>(origin.timestamp)));
        JsHost::SetProperty(context, obj, "rawLine", JsHost::V8Str(isolate, origin.rawLine));
        JsHost::SetProperty(context, obj, "prefix", JsHost::V8Str(isolate, origin.prefix));
        JsHost::SetProperty(context, obj, "commandName", JsHost::V8Str(isolate, origin.commandName));
        JsHost::SetProperty(context, obj, "sourcePlugin", JsHost::V8Str(isolate, origin.sourcePlugin));
        JsHost::SetProperty(context, obj, "triggeredByMention", v8::Boolean::New(isolate, origin.triggeredByMention));
        JsHost::SetProperty(context, obj, "hasQuote", v8::Boolean::New(isolate, origin.hasQuote()));
        JsHost::SetProperty(context, obj, "isChat", v8::Boolean::New(isolate, origin.isChat()));
        JsHost::SetProperty(context, obj, "isGroup", v8::Boolean::New(isolate, origin.isGroup()));
        JsHost::SetProperty(context, obj, "isPrivate", v8::Boolean::New(isolate, origin.isPrivate()));
        JsHost::SetProperty(context, obj, "isSelf", v8::Boolean::New(isolate, origin.isSelf()));
        JsHost::SetProperty(context, obj, "isSystem", v8::Boolean::New(isolate, origin.isSystem()));
        JsHost::SetProperty(context, obj, "peer", Alka::toJs(cx, origin.peer()));
        JsHost::SetProperty(context, obj, "rawSegments", Alka::toJs(cx, origin.rawSegments));
        if (origin.quote.has_value()) {
            JsHost::SetProperty(context, obj, "quote", Alka::toJs(cx, *origin.quote));
        } else {
            JsHost::SetProperty(context, obj, "quote", v8::Undefined(isolate));
        }
        JsHost::SetProperty(context, obj, "quotedSegments", Alka::toJs(cx, origin.quotedSegments));
        return obj;
    }

    struct ReplyHolder {
        Command::CommandContext* ctx{nullptr};
    };

    void JsCommandReplyCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        JsHost::GuardedCallback(args, [&] {
            v8::Isolate* const isolate = args.GetIsolate();
            const auto         context = isolate->GetCurrentContext();
            if (!args.Data()->IsExternal()) {
                return;
            }
            const auto* holder = static_cast<ReplyHolder*>(args.Data().As<v8::External>()->Value());
            if (holder == nullptr || holder->ctx == nullptr) {
                isolate->ThrowException(
                        v8::Exception::Error(JsHost::V8Str(isolate, "command context is no longer active")));
                return;
            }
            if (args.Length() < 1) {
                isolate->ThrowException(v8::Exception::TypeError(JsHost::V8Str(isolate, "reply requires content")));
                return;
            }
            Alka::ConvertCtx cx{isolate, context};
            auto             parsed = ParseJsSendable(cx, args[0]);
            if (!parsed) {
                isolate->ThrowException(v8::Exception::TypeError(JsHost::V8Str(isolate, parsed.error().mMessage)));
                return;
            }
            std::optional<bool> quote;
            if (args.Length() >= 2 && args[1]->IsBoolean()) {
                quote = args[1]->BooleanValue(isolate);
            }
            const auto jsPromise = FutureToJsPromise(holder->ctx->reply(std::move(parsed->segments), quote));
            args.GetReturnValue().Set(Alka::toJs(cx, jsPromise));
        });
    }

    void JsCommandReplyForwardCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        JsHost::GuardedCallback(args, [&] {
            v8::Isolate* const isolate = args.GetIsolate();
            const auto         context = isolate->GetCurrentContext();
            if (!args.Data()->IsExternal()) {
                return;
            }
            const auto* holder = static_cast<ReplyHolder*>(args.Data().As<v8::External>()->Value());
            if (holder == nullptr || holder->ctx == nullptr) {
                isolate->ThrowException(
                        v8::Exception::Error(JsHost::V8Str(isolate, "command context is no longer active")));
                return;
            }
            if (args.Length() < 1 || !args[0]->IsArray()) {
                isolate->ThrowException(
                        v8::Exception::TypeError(JsHost::V8Str(isolate, "replyForward requires an array of nodes")));
                return;
            }
            Alka::ConvertCtx             cx{isolate, context};
            const auto                   arr = args[0].As<v8::Array>();
            std::vector<Nt::ForwardNode> nodes;
            nodes.reserve(arr->Length());
            for (std::uint32_t i = 0; i < arr->Length(); ++i) {
                v8::Local<v8::Value> elem;
                if (!arr->Get(context, i).ToLocal(&elem)) {
                    continue;
                }
                auto parsed = ParseJsForwardNode(cx, elem);
                if (!parsed) {
                    isolate->ThrowException(v8::Exception::TypeError(JsHost::V8Str(isolate, parsed.error().mMessage)));
                    return;
                }
                nodes.push_back(std::move(*parsed));
            }
            const std::string prompt =
                    args.Length() >= 2 && args[1]->IsString() ? JsHost::ToUtf8(isolate, args[1]) : std::string{};
            const std::string summary =
                    args.Length() >= 3 && args[2]->IsString() ? JsHost::ToUtf8(isolate, args[2]) : std::string{};
            const std::string source =
                    args.Length() >= 4 && args[3]->IsString() ? JsHost::ToUtf8(isolate, args[3]) : std::string{};
            const auto jsPromise =
                    FutureToJsPromise(holder->ctx->replyForward(std::move(nodes), prompt, summary, source));
            args.GetReturnValue().Set(Alka::toJs(cx, jsPromise));
        });
    }

    void JsCommandReactCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        JsHost::GuardedCallback(args, [&] {
            v8::Isolate* const isolate = args.GetIsolate();
            const auto         context = isolate->GetCurrentContext();
            if (!args.Data()->IsExternal()) {
                return;
            }
            const auto* holder = static_cast<ReplyHolder*>(args.Data().As<v8::External>()->Value());
            if (holder == nullptr || holder->ctx == nullptr) {
                isolate->ThrowException(
                        v8::Exception::Error(JsHost::V8Str(isolate, "command context is no longer active")));
                return;
            }
            if (args.Length() < 1 || (!args[0]->IsString() && !args[0]->IsNumber())) {
                isolate->ThrowException(v8::Exception::TypeError(JsHost::V8Str(isolate, "react requires emojiId")));
                return;
            }
            const std::string emojiId =
                    args[0]->IsString()
                            ? JsHost::ToUtf8(isolate, args[0])
                            : std::to_string(static_cast<std::int64_t>(args[0]->NumberValue(context).FromMaybe(0.0)));
            const bool preferQuote =
                    args.Length() >= 2 && args[1]->IsBoolean() ? args[1]->BooleanValue(isolate) : false;
            const bool       set = args.Length() >= 3 && args[2]->IsBoolean() ? args[2]->BooleanValue(isolate) : true;
            Alka::ConvertCtx cx{isolate, context};
            const auto       jsPromise = FutureToJsPromise(holder->ctx->react(emojiId, preferQuote, set));
            args.GetReturnValue().Set(Alka::toJs(cx, jsPromise));
        });
    }

    void JsCommandFetchQuotedCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        JsHost::GuardedCallback(args, [&] {
            v8::Isolate* const isolate = args.GetIsolate();
            const auto         context = isolate->GetCurrentContext();
            if (!args.Data()->IsExternal()) {
                return;
            }
            const auto* holder = static_cast<ReplyHolder*>(args.Data().As<v8::External>()->Value());
            if (holder == nullptr || holder->ctx == nullptr) {
                isolate->ThrowException(
                        v8::Exception::Error(JsHost::V8Str(isolate, "command context is no longer active")));
                return;
            }
            Alka::ConvertCtx cx{isolate, context};
            const auto       jsPromise = FutureToJsPromise(holder->ctx->fetchQuotedMessage());
            args.GetReturnValue().Set(Alka::toJs(cx, jsPromise));
        });
    }

    struct MiddlewareNextHolder {
        Command::CommandNextFn next;
    };

    struct MiddlewareCancelHolder {
        Command::CommandMiddlewareContext* mw{nullptr};
    };

    struct ActiveJsCmdHandles {
        std::shared_ptr<JsCommandOutput>        output;
        std::shared_ptr<ReplyHolder>            replyHolder;
        std::shared_ptr<MiddlewareCancelHolder> cancelHolder;
        std::shared_ptr<MiddlewareNextHolder>   nextHolder;

        void detach() const noexcept {
            if (output) {
                output->detach();
            }
            if (replyHolder) {
                replyHolder->ctx = nullptr;
            }
            if (cancelHolder) {
                cancelHolder->mw = nullptr;
            }
            if (nextHolder) {
                nextHolder->next = {};
            }
        }
    };

    [[nodiscard]] auto BuildJsCommandContextObject(v8::Isolate*                                  isolate,
                                                   const v8::Local<v8::Context>                  context,
                                                   JsHost::JsRuntimeState&                       state,
                                                   Command::CommandContext&                      ctx,
                                                   const Utils::StringMap<Reflect::BridgeValue>& flags,
                                                   ActiveJsCmdHandles& outHandles) -> v8::Local<v8::Object> {
        Alka::ConvertCtx cx{isolate, context};
        outHandles.output      = std::make_shared<JsCommandOutput>(&ctx.output());
        outHandles.replyHolder = std::make_shared<ReplyHolder>(ReplyHolder{.ctx = &ctx});

        const auto cmdObj = v8::Object::New(isolate);
        JsHost::SetProperty(context, cmdObj, "origin", OriginToJsObject(isolate, context, ctx.origin()));
        JsHost::SetProperty(context, cmdObj, "output", Alka::toJs(cx, outHandles.output.get()));
        JsHost::SetProperty(context, cmdObj, "commandName", JsHost::V8Str(isolate, ctx.commandName()));
        JsHost::SetProperty(context, cmdObj, "qualifiedName", JsHost::V8Str(isolate, ctx.qualifiedName()));
        JsHost::SetProperty(context, cmdObj, "pluginName", JsHost::V8Str(isolate, ctx.pluginName()));
        JsHost::SetProperty(context, cmdObj, "subcommandPath", JsHost::V8Str(isolate, ctx.subcommandPath()));

        const auto flagsObj = v8::Object::New(isolate);
        for (const auto& [k, v]: flags) {
            if (auto jsVal = JsHost::BridgeValueToV8(isolate, context, v); jsVal) {
                JsHost::SetProperty(context, flagsObj, k.c_str(), *jsVal);
            }
        }
        JsHost::SetProperty(context, cmdObj, "flags", flagsObj);

        const auto replyExt = state.trackManagedExternal(isolate, outHandles.replyHolder);
        JsHost::SetProperty(context, cmdObj, "reply", JsHost::MakeFn(context, &JsCommandReplyCallback, replyExt));
        JsHost::SetProperty(
                context, cmdObj, "replyForward", JsHost::MakeFn(context, &JsCommandReplyForwardCallback, replyExt));
        JsHost::SetProperty(context, cmdObj, "react", JsHost::MakeFn(context, &JsCommandReactCallback, replyExt));
        JsHost::SetProperty(context,
                            cmdObj,
                            "fetchQuotedMessage",
                            JsHost::MakeFn(context, &JsCommandFetchQuotedCallback, replyExt));
        return cmdObj;
    }

    struct PromiseBridgeState {
        Async::Promise<>                    promise;
        std::shared_ptr<ActiveJsCmdHandles> handles;
        bool                                settled{false};

        ~PromiseBridgeState() noexcept {
            if (handles) {
                handles->detach();
            }
            if (!settled) {
                try {
                    promise.reject(MakeError(ErrorCategory::Command,
                                             CommonErrorCode::CallbackFailed,
                                             "command handler promise was garbage-collected before settling"));
                } catch (...) {}
            }
        }
    };

    void OnJsPromiseFulfilled(const v8::FunctionCallbackInfo<v8::Value>& args) {
        if (!args.Data()->IsExternal()) {
            return;
        }
        if (auto* st = static_cast<PromiseBridgeState*>(args.Data().As<v8::External>()->Value()); st != nullptr) {
            if (st->settled) {
                return;
            }
            st->settled = true;
            if (st->handles) {
                st->handles->detach();
            }
            st->promise.resolve();
        }
    }

    void OnJsPromiseRejected(const v8::FunctionCallbackInfo<v8::Value>& args) {
        if (!args.Data()->IsExternal()) {
            return;
        }
        v8::Isolate* const isolate = args.GetIsolate();
        const auto         context = isolate->GetCurrentContext();
        if (auto* st = static_cast<PromiseBridgeState*>(args.Data().As<v8::External>()->Value()); st != nullptr) {
            if (st->settled) {
                return;
            }
            st->settled = true;
            if (st->handles) {
                st->handles->detach();
            }
            const std::string msg = args.Length() > 0 ? JsHost::ExtractValueErrorMessage(isolate, context, args[0])
                                                      : std::string("command handler promise rejected");
            st->promise.reject(MakeError(ErrorCategory::Command, CommonErrorCode::CallbackFailed, msg));
        }
    }

    void SettleFromJsCallResult(v8::Isolate*                        isolate,
                                const v8::Local<v8::Context>        context,
                                JsHost::JsRuntimeState&             state,
                                const v8::TryCatch&                 tryCatch,
                                const v8::MaybeLocal<v8::Value>     maybeResult,
                                const Async::Promise<>&             prom,
                                std::shared_ptr<ActiveJsCmdHandles> handles) {
        if (tryCatch.HasCaught()) {
            if (handles) {
                handles->detach();
            }
            prom.reject(MakeError(ErrorCategory::Command,
                                  CommonErrorCode::CallbackFailed,
                                  JsHost::DescribeException(isolate, context, tryCatch)));
            return;
        }
        v8::Local<v8::Value> res;
        if (!maybeResult.ToLocal(&res) || res.IsEmpty() || !res->IsPromise()) {
            if (handles) {
                handles->detach();
            }
            prom.resolve();
            return;
        }
        const auto bridgeState = std::make_shared<PromiseBridgeState>(
                PromiseBridgeState{.promise = prom, .handles = std::move(handles)});
        const auto         ext         = state.trackManagedExternal(isolate, bridgeState);
        const auto         onFulfilled = JsHost::MakeFn(context, &OnJsPromiseFulfilled, ext);
        const auto         onRejected  = JsHost::MakeFn(context, &OnJsPromiseRejected, ext);
        const v8::TryCatch thenTryCatch(isolate);
        if (res.As<v8::Promise>()->Then(context, onFulfilled, onRejected).IsEmpty()) {
            bridgeState->settled = true;
            if (bridgeState->handles) {
                bridgeState->handles->detach();
            }
            const std::string errMsg = thenTryCatch.HasCaught()
                                               ? JsHost::DescribeException(isolate, context, thenTryCatch)
                                               : std::string("failed to attach command promise handlers");
            bridgeState->promise.reject(MakeError(ErrorCategory::Command, CommonErrorCode::CallbackFailed, errMsg));
        }
    }

    [[nodiscard]] auto ToExecutionResultDto(Alka::ConvertCtx& cx, const Command::CommandExecutionResult& res)
            -> CommandExecutionResultDto {
        CommandExecutionResultDto dto;
        dto.status         = std::string(Command::CommandStatusName(res.status));
        dto.ok             = res.ok();
        dto.matchedCommand = res.matchedCommand;
        dto.qualifiedName  = res.qualifiedName;
        dto.subcommandPath = res.subcommandPath;
        dto.plainText      = res.plainText;
        dto.segments       = res.segments;
        dto.durationMs     = res.durationMs;
        if (res.error.has_value()) {
            dto.error = res.error->message;
        }
        dto.entries.reserve(res.entries.size());
        for (const auto& [level, text, segments]: res.entries) {
            dto.entries.push_back(CommandOutputEntryDto{
                    .level    = std::string(Command::CommandOutputLevelName(level)),
                    .text     = text,
                    .segments = segments,
            });
        }
        if (res.data.has_value()) {
            if (const auto jsData = JsHost::BridgeValueToV8(cx.mIsolate, cx.mContext, *res.data); jsData) {
                dto.data = JsAny(cx, *jsData);
            }
        }
        return dto;
    }

    [[nodiscard]] auto ToConfigDto(const Command::CommandConfig& cfg) -> CommandConfigDto {
        return CommandConfigDto{
                .chatMode            = std::string(Command::CommandChatModeName(cfg.chatMode)),
                .prefixes            = cfg.prefixes,
                .triggerOnMention    = cfg.triggerOnMention,
                .allowSelfMessages   = cfg.allowSelfMessages,
                .botAdmins           = cfg.botAdmins,
                .enableBuiltinHelp   = cfg.enableBuiltinHelp,
                .quoteReplyInGroup   = cfg.quoteReplyInGroup,
                .quoteReplyInPrivate = cfg.quoteReplyInPrivate,
                .replyOnError =
                        CommandErrorReplyConfigDto{
                                .parseError       = cfg.replyOnError.parseError,
                                .permissionDenied = cfg.replyOnError.permissionDenied,
                                .unknownCommand   = cfg.replyOnError.unknownCommand,
                                .conflict         = cfg.replyOnError.conflict,
                        },
                .caseSensitive = cfg.caseSensitive,
        };
    }

    [[nodiscard]] auto FromConfigDto(const CommandConfigDto& dto) -> Command::CommandConfig {
        auto chatMode = Command::CommandChatMode::Auto;
        if (!dto.chatMode.empty()) {
            const auto parsed = Command::ParseCommandChatMode(dto.chatMode);
            if (!parsed.has_value()) {
                throw Alka::JsException("invalid command chatMode: " + dto.chatMode);
            }
            chatMode = *parsed;
        }
        return Command::CommandConfig{
                .chatMode            = chatMode,
                .prefixes            = dto.prefixes,
                .triggerOnMention    = dto.triggerOnMention,
                .allowSelfMessages   = dto.allowSelfMessages,
                .botAdmins           = dto.botAdmins,
                .enableBuiltinHelp   = dto.enableBuiltinHelp,
                .quoteReplyInGroup   = dto.quoteReplyInGroup,
                .quoteReplyInPrivate = dto.quoteReplyInPrivate,
                .replyOnError =
                        Command::CommandErrorReplyConfig{
                                .parseError       = dto.replyOnError.parseError,
                                .permissionDenied = dto.replyOnError.permissionDenied,
                                .unknownCommand   = dto.replyOnError.unknownCommand,
                                .conflict         = dto.replyOnError.conflict,
                        },
                .caseSensitive = dto.caseSensitive,
        };
    }

    template <class T>
    auto FutureResultToJsPromise(Async::Future<Command::CommandExecutionResult> fut, JsHost::JsRuntimeState* state)
            -> Alka::Promise<CommandExecutionResultDto> {
        auto  jsPromise  = Alka::Promise<CommandExecutionResultDto>::create();
        auto  settler    = jsPromise.settler();
        auto* cell       = state != nullptr ? state->selfCell() : nullptr;
        auto  dispatcher = state != nullptr ? state->mAlkaDispatcher : Alka::Dispatcher{};

        std::move(fut).then([settler, cell, dispatcher](Expected<Command::CommandExecutionResult> res) mutable {
            if (!res) {
                (void) settler.reject(res.error().message);
                return;
            }
            auto finish = [settler, cell, val = std::move(*res)]() mutable {
                const auto* live = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
                if (live == nullptr || !live->isAttached()) {
                    return;
                }
                v8::Isolate* const isolate = live->mIsolate;
                if (isolate == nullptr) {
                    return;
                }
                const v8::HandleScope    handleScope(isolate);
                const auto               context = live->mContext.Get(isolate);
                const v8::Context::Scope ctxScope(context);
                Alka::ConvertCtx         cx{isolate, context};
                auto                     dto = ToExecutionResultDto(cx, val);
                (void) settler.resolve(std::move(dto));
            };
            if (const auto* live = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
                live != nullptr && live->isOnMainThread()) {
                finish();
            } else {
                (void) dispatcher.post(std::move(finish));
            }
        });
        return jsPromise;
    }

    void JsMiddlewareNextCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        JsHost::GuardedCallback(args, [&] {
            v8::Isolate* const isolate = args.GetIsolate();
            const auto         context = isolate->GetCurrentContext();
            if (!args.Data()->IsExternal()) {
                return;
            }
            const auto*      holder = static_cast<MiddlewareNextHolder*>(args.Data().As<v8::External>()->Value());
            Alka::ConvertCtx cx{isolate, context};
            if (holder == nullptr || !holder->next) {
                const auto resolved = Alka::Promise<>::create();
                (void) resolved.settler().resolve();
                args.GetReturnValue().Set(Alka::toJs(cx, resolved));
                return;
            }
            const auto jsPromise = FutureToJsPromise(holder->next());
            args.GetReturnValue().Set(Alka::toJs(cx, jsPromise));
        });
    }

    void JsMiddlewareCancelCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        JsHost::GuardedCallback(args, [&] {
            if (!args.Data()->IsExternal()) {
                return;
            }
            if (const auto* holder = static_cast<MiddlewareCancelHolder*>(args.Data().As<v8::External>()->Value());
                holder != nullptr && holder->mw != nullptr) {
                const std::string reason =
                        args.Length() >= 1 && args[0]->IsString() ? JsHost::ToUtf8(args.GetIsolate(), args[0]) : "";
                holder->mw->cancel(reason);
            }
        });
    }

} // namespace

void JsCommandOutput::info(std::string text) {
    if (mOutput != nullptr) {
        mOutput->info(text);
    }
}

void JsCommandOutput::success(std::string text) {
    if (mOutput != nullptr) {
        mOutput->success(text);
    }
}

void JsCommandOutput::warn(std::string text) {
    if (mOutput != nullptr) {
        mOutput->warn(text);
    }
}

void JsCommandOutput::error(std::string text) {
    if (mOutput != nullptr) {
        mOutput->error(text);
    }
}

void JsCommandOutput::send(SendableParam content, const std::optional<std::string> level) {
    if (mOutput != nullptr) {
        mOutput->send(std::move(content.segments), ParseOutputLevel(level));
    }
}

void JsCommandOutput::setData(const Alka::CallInfo& call, JsAny data) {
    if (mOutput == nullptr) {
        return;
    }
    v8::Isolate* const    isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
    const v8::HandleScope handleScope(isolate);
    const auto            context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
    const auto            local =
            data.valid() && data.belongsTo(isolate) ? data.local(isolate) : v8::Undefined(isolate).As<v8::Value>();
    auto bv = JsHost::BridgeValueFromV8WithSchema(
            isolate, context, local, nullptr, nullptr, /*snapshotPlainObjects=*/true);
    if (!bv) {
        throw Alka::JsException(bv.error().message);
    }
    mOutput->setData(std::move(*bv));
}

void JsCommandOutput::setQuoteReply(const bool quote) {
    if (mOutput != nullptr) {
        mOutput->setQuoteReply(quote);
    }
}

void JsCommandOutput::clear() {
    if (mOutput != nullptr) {
        mOutput->clear();
    }
}

auto JsCommandOutput::plainText() const -> std::string {
    return mOutput != nullptr ? mOutput->plainText() : std::string{};
}

bool JsCommandOutput::hasError() const noexcept {
    return mOutput != nullptr && mOutput->hasError();
}

bool JsCommandOutput::succeeded() const noexcept {
    return mOutput == nullptr || mOutput->succeeded();
}

bool JsCommandOutput::empty() const noexcept {
    return mOutput == nullptr || mOutput->empty();
}

auto CommandsApi::registerCommand(std::string name, const std::optional<std::string> description) -> double {
    const auto handle =
            UnwrapOrThrow(Command::CommandRegistry::registerCommand(name, description.value_or(""), mOwnerName));
    return static_cast<double>(handle.id());
}

bool CommandsApi::unregisterCommand(std::string nameOrQualified) {
    return Command::CommandRegistry::unregisterCommand(nameOrQualified, mOwnerName);
}

bool CommandsApi::unregisterCommandById(const double id) {
    if (!(id > 0.0)) {
        return false;
    }
    return Command::CommandRegistry::unregisterCommandById(static_cast<Command::CommandHandleId>(id));
}

void CommandsApi::addAlias(const double nodeId, std::string alias) {
    UnwrapOrThrow(Command::Detail::AddAliasToNode(static_cast<Command::CommandHandleId>(nodeId), alias));
}

void CommandsApi::setDescription(const double nodeId, std::string description) {
    UnwrapOrThrow(Command::Detail::SetNodeDescription(static_cast<Command::CommandHandleId>(nodeId), description));
}

void CommandsApi::setScopes(const double nodeId, std::vector<std::string> scopes) {
    auto mask = Command::CommandScope::None;
    for (const auto& s: scopes) {
        const auto parsed = Command::ParseCommandScopeName(s);
        if (!parsed.has_value()) {
            throw Alka::JsException("invalid command scope: " + s);
        }
        mask |= *parsed;
    }
    UnwrapOrThrow(Command::Detail::SetNodeScopes(static_cast<Command::CommandHandleId>(nodeId), mask));
}

void CommandsApi::setRole(const double nodeId, std::string role) {
    const auto parsed = Command::ParseCommandRole(role);
    if (!parsed.has_value()) {
        throw Alka::JsException("invalid command role: " + role);
    }
    UnwrapOrThrow(Command::Detail::SetNodeRole(static_cast<Command::CommandHandleId>(nodeId), *parsed));
}

void CommandsApi::setPermission(const double nodeId, std::string permission) {
    UnwrapOrThrow(Command::Detail::SetNodePermission(static_cast<Command::CommandHandleId>(nodeId), permission));
}

void CommandsApi::setPrefixMode(const double nodeId, std::string mode) {
    const auto parsed = Command::ParseCommandPrefixMode(mode);
    if (!parsed.has_value()) {
        throw Alka::JsException("invalid command prefixMode: " + mode);
    }
    UnwrapOrThrow(Command::Detail::SetNodePrefixMode(static_cast<Command::CommandHandleId>(nodeId), *parsed));
}

void CommandsApi::setCustomPrefixes(const double nodeId, std::vector<std::string> prefixes) {
    UnwrapOrThrow(
            Command::Detail::SetNodeCustomPrefixes(static_cast<Command::CommandHandleId>(nodeId), std::move(prefixes)));
}

void CommandsApi::setPriority(const double nodeId, const std::int32_t priority) {
    UnwrapOrThrow(Command::Detail::SetNodePriority(static_cast<Command::CommandHandleId>(nodeId), priority));
}

void CommandsApi::setHidden(const double nodeId, const bool hidden) {
    UnwrapOrThrow(Command::Detail::SetNodeHidden(static_cast<Command::CommandHandleId>(nodeId), hidden));
}

void CommandsApi::setRequireMention(const double nodeId, const bool requireMention) {
    UnwrapOrThrow(
            Command::Detail::SetNodeRequireMention(static_cast<Command::CommandHandleId>(nodeId), requireMention));
}

void CommandsApi::setReplyOnError(const double nodeId, const std::optional<bool> replyOnError) {
    UnwrapOrThrow(Command::Detail::SetNodeReplyOnError(static_cast<Command::CommandHandleId>(nodeId), replyOnError));
}

void CommandsApi::setGuard(const double nodeId, JsEventCallback guardFn) {
    if (mState == nullptr) {
        throw Alka::JsException("JS runtime state unavailable");
    }
    auto* cell       = mState->selfCell();
    auto  dispatcher = mState->mAlkaDispatcher;
    auto  fnHolder   = std::make_shared<JsEventCallback>(std::move(guardFn));

    Command::CommandGuardFn guard =
            [cell, dispatcher, fnHolder](const Command::CommandOrigin& origin) -> Expected<void> {
        auto run = [&]() -> Expected<void> {
            auto* live = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
            if (live == nullptr || !live->isAttached()) {
                return Unexpected(ErrorCategory::Command, CommonErrorCode::Inactive, "JS runtime detached");
            }
            v8::Isolate* const isolate = live->mIsolate;
            if (isolate == nullptr || !fnHolder->valid() || !fnHolder->belongsTo(isolate)) {
                return Unexpected(ErrorCategory::Command, CommonErrorCode::Inactive, "guard callback unavailable");
            }
            const v8::HandleScope    handleScope(isolate);
            const auto               context = live->mContext.Get(isolate);
            const v8::Context::Scope ctxScope(context);
            const v8::TryCatch       tryCatch(isolate);
            const auto               fnVal = fnHolder->local(isolate);
            if (!fnVal->IsFunction()) {
                return Unexpected(ErrorCategory::Command, CommonErrorCode::InvalidState, "guard is not a function");
            }
            v8::Local<v8::Value> argv[1]{OriginToJsObject(isolate, context, origin)};
            v8::Local<v8::Value> ret;
            if (!fnVal.As<v8::Function>()->Call(context, context->Global(), 1, argv).ToLocal(&ret) ||
                tryCatch.HasCaught()) {
                return Unexpected(ErrorCategory::Command,
                                  CommonErrorCode::PermissionDenied,
                                  JsHost::DescribeException(isolate, context, tryCatch));
            }
            if (ret->IsBoolean() && !ret->BooleanValue(isolate)) {
                return Unexpected(ErrorCategory::Command, CommonErrorCode::PermissionDenied, "rejected by guard");
            }
            if (ret->IsString()) {
                const auto msg = JsHost::ToUtf8(isolate, ret);
                if (!msg.empty()) {
                    return Unexpected(ErrorCategory::Command, CommonErrorCode::PermissionDenied, msg);
                }
            }
            return {};
        };

        if (const auto* live = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
            live != nullptr && live->isOnMainThread()) {
            return run();
        }
        auto prom = std::make_shared<std::promise<Expected<void>>>();
        auto fut  = prom->get_future();
        if (!dispatcher.post([prom, run = std::move(run)]() mutable { prom->set_value(run()); })) {
            return Unexpected(ErrorCategory::Command, CommonErrorCode::Inactive, "JS dispatcher unavailable");
        }
        return fut.get();
    };

    UnwrapOrThrow(Command::Detail::SetNodeGuard(static_cast<Command::CommandHandleId>(nodeId), std::move(guard)));
}

auto CommandsApi::createSubcommand(const double                     parentId,
                                   std::string                      name,
                                   const std::optional<std::string> description) -> double {
    const auto id = UnwrapOrThrow(Command::Detail::CreateSubcommandNode(
            static_cast<Command::CommandHandleId>(parentId), name, description.value_or("")));
    return static_cast<double>(id);
}

void CommandsApi::addOverload(const double nodeId, CommandOverloadInputDto spec) {
    if (mState == nullptr) {
        throw Alka::JsException("JS runtime state unavailable");
    }
    Command::Detail::DynamicOverloadSpec nativeSpec;
    nativeSpec.params.reserve(spec.params.size());
    for (const auto& p: spec.params) {
        nativeSpec.params.push_back(FromParamSchemaDto(p));
    }
    if (spec.flags.has_value()) {
        nativeSpec.flags.reserve(spec.flags->size());
        for (const auto& f: *spec.flags) {
            nativeSpec.flags.push_back(FromFlagSchemaDto(f));
        }
    }
    if (spec.description.has_value()) {
        nativeSpec.description = *spec.description;
    }

    auto* cell       = mState->selfCell();
    auto  dispatcher = mState->mAlkaDispatcher;
    auto  fnHolder   = std::make_shared<JsEventCallback>(std::move(spec.execute));

    nativeSpec.execute = [cell, dispatcher, fnHolder](Command::CommandContext&               ctx,
                                                      std::vector<Reflect::BridgeValue>      args,
                                                      Utils::StringMap<Reflect::BridgeValue> flags) -> Async::Future<> {
        auto [fut, prom] = Async::MakePromise<void>();
        auto invoke =
                [cell, fnHolder, ctxPtr = &ctx, args = std::move(args), flags = std::move(flags), prom]() mutable {
                    auto* live = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
                    if (live == nullptr || !live->isAttached()) {
                        prom.reject(
                                MakeError(ErrorCategory::Command, CommonErrorCode::Inactive, "JS runtime detached"));
                        return;
                    }
                    v8::Isolate* const isolate = live->mIsolate;
                    if (isolate == nullptr || !fnHolder->valid() || !fnHolder->belongsTo(isolate)) {
                        prom.reject(MakeError(
                                ErrorCategory::Command, CommonErrorCode::Inactive, "command handler unavailable"));
                        return;
                    }
                    const v8::HandleScope    handleScope(isolate);
                    const auto               context = live->mContext.Get(isolate);
                    const v8::Context::Scope ctxScope(context);
                    const v8::TryCatch       tryCatch(isolate);

                    auto       handles = std::make_shared<ActiveJsCmdHandles>();
                    const auto cmdObj  = BuildJsCommandContextObject(isolate, context, *live, *ctxPtr, flags, *handles);
                    const auto jsArgs  = v8::Array::New(isolate, static_cast<int>(args.size()));
                    for (std::size_t i = 0; i < args.size(); ++i) {
                        if (auto elem = JsHost::BridgeValueToV8(isolate, context, args[i]); elem) {
                            (void) jsArgs->Set(context, static_cast<std::uint32_t>(i), *elem);
                        } else {
                            (void) jsArgs->Set(context, static_cast<std::uint32_t>(i), v8::Undefined(isolate));
                        }
                    }
                    const auto flagsObj = JsHost::GetProperty(context, cmdObj, "flags");

                    const auto fnVal = fnHolder->local(isolate);
                    if (!fnVal->IsFunction()) {
                        handles->detach();
                        prom.reject(MakeError(
                                ErrorCategory::Command, CommonErrorCode::InvalidState, "handler is not a function"));
                        return;
                    }
                    v8::Local<v8::Value> argv[3]{cmdObj, jsArgs, flagsObj};
                    const auto           maybeRes = fnVal.As<v8::Function>()->Call(context, context->Global(), 3, argv);
                    SettleFromJsCallResult(isolate, context, *live, tryCatch, maybeRes, prom, std::move(handles));
                };

        auto* live = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
        if (live != nullptr && live->isOnMainThread()) {
            invoke();
        } else if (!dispatcher.post(std::move(invoke))) {
            prom.reject(MakeError(ErrorCategory::Command, CommonErrorCode::Inactive, "JS dispatcher unavailable"));
        }
        return std::move(fut);
    };

    UnwrapOrThrow(Command::Detail::AddDynamicOverloadToNode(static_cast<Command::CommandHandleId>(nodeId),
                                                            std::move(nativeSpec)));
}

auto CommandsApi::getQualifiedName(const double nodeId) const -> std::string {
    return Command::Detail::GetNodeQualifiedName(static_cast<Command::CommandHandleId>(nodeId));
}

auto CommandsApi::getMeta(const Alka::CallInfo& call, const double nodeId) const -> std::optional<CommandMetaDto> {
    const auto meta = Command::Detail::GetNodeMeta(static_cast<Command::CommandHandleId>(nodeId));
    if (!meta.has_value()) {
        return std::nullopt;
    }
    v8::Isolate* const    isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
    const v8::HandleScope handleScope(isolate);
    const auto            context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
    Alka::ConvertCtx      cx{isolate, context};
    return ToMetaDto(cx, *meta);
}

void CommandsApi::registerSoftEnum(std::string name, std::optional<std::vector<std::string>> initialValues) {
    UnwrapOrThrow(Command::CommandRegistry::registerSoftEnum(
            name, initialValues.value_or(std::vector<std::string>{}), mOwnerName));
}

void CommandsApi::setSoftEnum(std::string name, std::vector<std::string> values) {
    UnwrapOrThrow(Command::CommandRegistry::setSoftEnumValues(name, std::move(values)));
}

void CommandsApi::addSoftEnum(std::string name, std::vector<std::string> values) {
    UnwrapOrThrow(Command::CommandRegistry::addSoftEnumValues(name, std::move(values)));
}

void CommandsApi::removeSoftEnum(std::string name, std::vector<std::string> values) {
    UnwrapOrThrow(Command::CommandRegistry::removeSoftEnumValues(name, values));
}

auto CommandsApi::getSoftEnum(std::string name) const -> std::vector<std::string> {
    return Command::CommandRegistry::getSoftEnumValues(name);
}

auto CommandsApi::listSoftEnums(const Alka::CallInfo& call) const -> JsAny {
    v8::Isolate* const    isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
    const v8::HandleScope handleScope(isolate);
    const auto            context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
    Alka::ConvertCtx      cx{isolate, context};

    const auto all = Command::CommandRegistry::listSoftEnums();
    const auto obj = v8::Object::New(isolate);
    for (const auto& [name, values]: all) {
        JsHost::SetProperty(context, obj, name.c_str(), Alka::toJs(cx, values));
    }
    return JsAny(cx, obj);
}

auto CommandsApi::use(JsEventCallback middleware, const std::optional<std::int32_t> priority) -> double {
    if (mState == nullptr) {
        throw Alka::JsException("JS runtime state unavailable");
    }
    auto* cell       = mState->selfCell();
    auto  dispatcher = mState->mAlkaDispatcher;
    auto  fnHolder   = std::make_shared<JsEventCallback>(std::move(middleware));

    Command::CommandMiddlewareFn mwFn = [cell, dispatcher, fnHolder](Command::CommandMiddlewareContext& mwCtx,
                                                                     Command::CommandNextFn next) -> Async::Future<> {
        auto [fut, prom] = Async::MakePromise<void>();
        auto invoke      = [cell, fnHolder, mwPtr = &mwCtx, next = std::move(next), prom]() mutable {
            auto* live = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
            if (live == nullptr || !live->isAttached()) {
                prom.reject(MakeError(ErrorCategory::Command, CommonErrorCode::Inactive, "JS runtime detached"));
                return;
            }
            v8::Isolate* const isolate = live->mIsolate;
            if (isolate == nullptr || !fnHolder->valid() || !fnHolder->belongsTo(isolate)) {
                prom.reject(MakeError(ErrorCategory::Command, CommonErrorCode::Inactive, "middleware unavailable"));
                return;
            }
            const v8::HandleScope    handleScope(isolate);
            const auto               context = live->mContext.Get(isolate);
            const v8::Context::Scope ctxScope(context);
            const v8::TryCatch       tryCatch(isolate);
            Alka::ConvertCtx         cx{isolate, context};

            auto       handles = std::make_shared<ActiveJsCmdHandles>();
            const auto cmdObj  = BuildJsCommandContextObject(
                    isolate, context, *live, mwPtr->context, mwPtr->context.flags(), *handles);
            const auto mwObj = v8::Object::New(isolate);
            JsHost::SetProperty(context, mwObj, "context", cmdObj);
            JsHost::SetProperty(context, mwObj, "command", Alka::toJs(cx, ToMetaDto(cx, mwPtr->command)));

            auto cancelHolder     = std::make_shared<MiddlewareCancelHolder>(MiddlewareCancelHolder{.mw = mwPtr});
            handles->cancelHolder = cancelHolder;
            const auto cancelExt  = live->trackManagedExternal(isolate, cancelHolder);
            JsHost::SetProperty(
                    context, mwObj, "cancel", JsHost::MakeFn(context, &JsMiddlewareCancelCallback, cancelExt));

            const auto nextHolder =
                    std::make_shared<MiddlewareNextHolder>(MiddlewareNextHolder{.next = std::move(next)});
            handles->nextHolder = nextHolder;
            const auto nextExt  = live->trackManagedExternal(isolate, nextHolder);
            const auto nextFn   = JsHost::MakeFn(context, &JsMiddlewareNextCallback, nextExt);

            const auto fnVal = fnHolder->local(isolate);
            if (!fnVal->IsFunction()) {
                handles->detach();
                prom.reject(MakeError(
                        ErrorCategory::Command, CommonErrorCode::InvalidState, "middleware is not a function"));
                return;
            }
            v8::Local<v8::Value> argv[2]{mwObj, nextFn};
            const auto           maybeRes = fnVal.As<v8::Function>()->Call(context, context->Global(), 2, argv);
            SettleFromJsCallResult(isolate, context, *live, tryCatch, maybeRes, prom, std::move(handles));
        };

        auto* live = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
        if (live != nullptr && live->isOnMainThread()) {
            invoke();
        } else if (!dispatcher.post(std::move(invoke))) {
            prom.reject(MakeError(ErrorCategory::Command, CommonErrorCode::Inactive, "JS dispatcher unavailable"));
        }
        return std::move(fut);
    };

    const auto id = UnwrapOrThrow(Command::CommandRegistry::use(priority.value_or(0), std::move(mwFn), mOwnerName));
    return static_cast<double>(id);
}

bool CommandsApi::removeMiddleware(const double id) {
    if (!(id > 0.0)) {
        return false;
    }
    return Command::CommandRegistry::removeMiddleware(static_cast<Command::CommandHandleId>(id));
}

auto CommandsApi::setPermissionResolver(JsEventCallback resolver, const std::optional<std::int32_t> priority)
        -> double {
    if (mState == nullptr) {
        throw Alka::JsException("JS runtime state unavailable");
    }
    auto* cell       = mState->selfCell();
    auto  dispatcher = mState->mAlkaDispatcher;
    auto  fnHolder   = std::make_shared<JsEventCallback>(std::move(resolver));

    Command::CommandPermissionResolverFn fn =
            [cell, dispatcher, fnHolder](const Command::CommandOrigin& origin,
                                         const Command::CommandMeta&   meta,
                                         const std::string_view        node) -> Expected<bool> {
        auto run = [&]() -> Expected<bool> {
            auto* live = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
            if (live == nullptr || !live->isAttached()) {
                return Unexpected(ErrorCategory::Command, CommonErrorCode::Inactive, "JS runtime detached");
            }
            v8::Isolate* const isolate = live->mIsolate;
            if (isolate == nullptr || !fnHolder->valid() || !fnHolder->belongsTo(isolate)) {
                return Unexpected(ErrorCategory::Command, CommonErrorCode::Inactive, "permission resolver unavailable");
            }
            const v8::HandleScope    handleScope(isolate);
            const auto               context = live->mContext.Get(isolate);
            const v8::Context::Scope ctxScope(context);
            const v8::TryCatch       tryCatch(isolate);
            Alka::ConvertCtx         cx{isolate, context};

            const auto fnVal = fnHolder->local(isolate);
            if (!fnVal->IsFunction()) {
                return Unexpected(
                        ErrorCategory::Command, CommonErrorCode::InvalidState, "permission resolver is not a function");
            }
            v8::Local<v8::Value> argv[3]{
                    OriginToJsObject(isolate, context, origin),
                    Alka::toJs(cx, ToMetaDto(cx, meta)),
                    JsHost::V8Str(isolate, node),
            };
            v8::Local<v8::Value> ret;
            if (!fnVal.As<v8::Function>()->Call(context, context->Global(), 3, argv).ToLocal(&ret) ||
                tryCatch.HasCaught()) {
                return Unexpected(ErrorCategory::Command,
                                  CommonErrorCode::PermissionDenied,
                                  JsHost::DescribeException(isolate, context, tryCatch));
            }
            return ret->BooleanValue(isolate);
        };

        auto* live = cell != nullptr ? cell->state.load(std::memory_order_acquire) : nullptr;
        if (live != nullptr && live->isOnMainThread()) {
            return run();
        }
        auto prom = std::make_shared<std::promise<Expected<bool>>>();
        auto fut  = prom->get_future();
        if (!dispatcher.post([prom, run = std::move(run)]() mutable { prom->set_value(run()); })) {
            return Unexpected(ErrorCategory::Command, CommonErrorCode::Inactive, "JS dispatcher unavailable");
        }
        return fut.get();
    };

    const auto id = UnwrapOrThrow(
            Command::CommandRegistry::setPermissionResolver(priority.value_or(0), std::move(fn), mOwnerName));
    return static_cast<double>(id);
}

bool CommandsApi::removePermissionResolver(const double id) {
    if (!(id > 0.0)) {
        return false;
    }
    return Command::CommandRegistry::removePermissionResolver(static_cast<Command::CommandHandleId>(id));
}

auto CommandsApi::execute(std::string line, const std::optional<CommandOriginInputDto> origin)
        -> Alka::Promise<CommandExecutionResultDto> {
    auto resolvedOrigin = FromOriginInput(origin, mOwnerName);
    return FutureResultToJsPromise<CommandExecutionResultDto>(
            Command::CommandRegistry::execute(line, std::move(resolvedOrigin)), mState);
}

auto CommandsApi::executeSegments(std::vector<Nt::MessageSegment>            segments,
                                  const std::optional<CommandOriginInputDto> origin)
        -> Alka::Promise<CommandExecutionResultDto> {
    auto resolvedOrigin = FromOriginInput(origin, mOwnerName);
    return FutureResultToJsPromise<CommandExecutionResultDto>(
            Command::CommandRegistry::executeSegments(segments, std::move(resolvedOrigin)), mState);
}

auto CommandsApi::complete(std::string                                line,
                           const std::optional<std::uint32_t>         cursor,
                           const std::optional<CommandOriginInputDto> origin) const
        -> std::vector<CommandCompletionDto> {
    const auto resolvedOrigin =
            origin.has_value() ? FromOriginInput(origin, mOwnerName) : Command::CommandOrigin::Console();
    const std::optional<std::size_t> cursorPos =
            cursor.has_value() ? std::optional<std::size_t>{static_cast<std::size_t>(*cursor)} : std::nullopt;
    const auto                        items = Command::CommandRegistry::complete(line, cursorPos, resolvedOrigin);
    std::vector<CommandCompletionDto> out;
    out.reserve(items.size());
    for (const auto& [value, display, description, kind]: items) {
        out.push_back(CommandCompletionDto{
                .value       = value,
                .display     = display,
                .description = description,
                .kind        = kind,
        });
    }
    return out;
}

auto CommandsApi::list(const Alka::CallInfo& call, const std::optional<CommandOriginInputDto> filterOrigin) const
        -> std::vector<CommandMetaDto> {
    std::optional<Command::CommandOrigin> origin;
    if (filterOrigin.has_value()) {
        origin = FromOriginInput(filterOrigin, mOwnerName);
    }
    v8::Isolate* const    isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
    const v8::HandleScope handleScope(isolate);
    const auto            context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
    Alka::ConvertCtx      cx{isolate, context};

    const auto                  items = Command::CommandRegistry::list(origin);
    std::vector<CommandMetaDto> out;
    out.reserve(items.size());
    for (const auto& item: items) {
        out.push_back(ToMetaDto(cx, item));
    }
    return out;
}

auto CommandsApi::find(const Alka::CallInfo&                      call,
                       std::string                                nameOrQualified,
                       const std::optional<CommandOriginInputDto> filterOrigin) const -> std::optional<CommandMetaDto> {
    std::optional<Command::CommandOrigin> origin;
    if (filterOrigin.has_value()) {
        origin = FromOriginInput(filterOrigin, mOwnerName);
    }
    const auto found = Command::CommandRegistry::find(nameOrQualified, origin);
    if (!found.has_value()) {
        return std::nullopt;
    }
    v8::Isolate* const    isolate = call.mIsolate != nullptr ? call.mIsolate : v8::Isolate::GetCurrent();
    const v8::HandleScope handleScope(isolate);
    const auto            context = !call.mContext.IsEmpty() ? call.mContext : isolate->GetCurrentContext();
    Alka::ConvertCtx      cx{isolate, context};
    return ToMetaDto(cx, *found);
}

auto CommandsApi::config() const -> CommandConfigDto {
    return ToConfigDto(Command::CommandRegistry::config());
}

void CommandsApi::setConfig(CommandConfigDto cfg, const std::optional<bool> persist) {
    UnwrapOrThrow(Command::CommandRegistry::setConfig(FromConfigDto(cfg), persist.value_or(true)));
}

auto CommandsApi::reloadConfig() -> CommandConfigDto {
    return ToConfigDto(UnwrapOrThrow(Command::CommandRegistry::reloadConfig()));
}

auto CommandsApi::effectiveChatMode() const -> std::string {
    return std::string(Command::CommandChatModeName(Command::CommandRegistry::effectiveChatMode()));
}

bool CommandsApi::isChatEnabled() const {
    return Command::CommandRegistry::isChatEnabled();
}

} // namespace CloverNT::Core::Bindings
