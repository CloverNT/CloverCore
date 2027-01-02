#include "TestHarness.hpp"

#include <CloverNT/API/Command/Command.hpp>
#include <CloverNT/API/Events/CommandEvents.hpp>
#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Future.hpp>
#include <CloverNT/API/HostEnv.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/Core/Subsystems/CommandRuntime.hpp>
#include <CloverNT/Core/Subsystems/EventRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
thread_local std::shared_ptr<CloverNT::Plugin::Plugin> gCurrentTestPlugin;
} // namespace

namespace CloverNT::Plugin {
auto PluginManager::currentPlugin() -> std::shared_ptr<Plugin> {
    return gCurrentTestPlugin;
}
} // namespace CloverNT::Plugin

namespace {

using namespace CloverNT;
using namespace CloverNT::Command;

enum class ColorChoice : std::int32_t {
    Red   = 0,
    Green = 1,
    Blue  = 2,
};

struct MuteParams {
    UserTarget                target;
    Duration                  duration{std::chrono::minutes(10)};
    std::optional<GreedyText> reason;
    bool                      silent{false};
};

struct AutoReflectedParams {
    std::int32_t               count{1};
    ColorChoice                color{ColorChoice::Red};
    std::optional<std::string> label;
};

struct RecordedSend {
    Nt::Peer                        peer;
    std::vector<Nt::MessageSegment> segments;
    std::string                     msgId;
};

void TestTokenizerAndBuiltins() {
    // Quotes, escapes, full-width space, leading ReplySeg, mixed segments.
    std::vector<Nt::MessageSegment> segs;
    segs.push_back(Nt::ToSegment(Nt::ReplySeg{.msgId = "m1", .msgSeq = 10, .senderUin = 123456}));
    segs.push_back(Nt::ToSegment(Nt::TextSeg{.text = "/mute \"hello world\" 'a\\'b'\xE3\x80\x80"
                                                     "30m"}));
    segs.push_back(Nt::ToSegment(Nt::AtSeg{.uin = 987654, .uid = "u_987", .name = "Bob"}));
    segs.push_back(
            Nt::ToSegment(Nt::ImageSeg{.file = "pic.png", .url = "https://img/pic.png", .width = 128, .height = 64}));

    auto toks = TokenizeSegments(segs);
    CHECK(toks.has_value());
    CHECK(toks->size() == 6u);
    CHECK((*toks)[0].text == "/mute");
    CHECK((*toks)[1].text == "hello world");
    CHECK((*toks)[1].quoted);
    CHECK((*toks)[2].text == "a'b");
    CHECK((*toks)[3].text == "30m");
    CHECK((*toks)[4].kind == CommandTokenKind::Segment);
    CHECK((*toks)[4].segment->is<Nt::AtSeg>());
    CHECK((*toks)[5].kind == CommandTokenKind::Segment);
    CHECK((*toks)[5].segment->is<Nt::ImageSeg>());

    // Unterminated quote produces ParseFailed.
    auto badQuote = TokenizeText("/echo \"unclosed");
    CHECK(!badQuote.has_value());
    CHECK(badQuote.error().category == ErrorCategory::Command);

    // Duration parsing (English, compound, Chinese, bare seconds, formatting).
    auto d1 = ParseDurationString("1h30m");
    CHECK(d1.has_value());
    CHECK(d1->seconds() == 5400);
    CHECK(d1->format() == "1h30m");

    auto d2 = ParseDurationString("500ms");
    CHECK(d2.has_value());
    CHECK(d2->ms() == 500);
    CHECK(d2->format() == "500ms");

    auto d3 = ParseDurationString("2小时15分钟");
    CHECK(d3.has_value());
    CHECK(d3->seconds() == 2 * 3600 + 15 * 60);

    auto d4 = ParseDurationString("45");
    CHECK(d4.has_value());
    CHECK(d4->seconds() == 45);

    CHECK(!ParseDurationString("10lightyears").has_value());
    CHECK(!ParseDurationString("").has_value());

    // Bool parsing.
    CHECK(ParseBoolString("true").value() == true);
    CHECK(ParseBoolString("ON").value() == true);
    CHECK(ParseBoolString("开启").value() == true);
    CHECK(ParseBoolString("false").value() == false);
    CHECK(ParseBoolString("关").value() == false);
    CHECK(!ParseBoolString("maybe").has_value());

    // CommandChatMode parsing & naming.
    CHECK(ParseCommandChatMode("auto").value() == CommandChatMode::Auto);
    CHECK(ParseCommandChatMode("off").value() == CommandChatMode::Off);
    CHECK(ParseCommandChatMode("selfOnly").value() == CommandChatMode::SelfOnly);
    CHECK(ParseCommandChatMode("self-only").value() == CommandChatMode::SelfOnly);
    CHECK(ParseCommandChatMode("all").value() == CommandChatMode::All);
    CHECK(!ParseCommandChatMode("invalid").has_value());
    CHECK(CommandChatModeName(CommandChatMode::Auto) == "auto");
    CHECK(CommandChatModeName(CommandChatMode::Off) == "off");
    CHECK(CommandChatModeName(CommandChatMode::SelfOnly) == "selfOnly");
    CHECK(CommandChatModeName(CommandChatMode::All) == "all");
}

void RunCommandRuntimeSuite() {
    Test::TempDir tempDir("clover-command-tests");

    auto& mgr = Core::Subsystems::SubsystemManager::getInstance();
    CHECK(mgr.initialize().has_value());
    CHECK(mgr.registerSubsystem<Core::Subsystems::EventRuntime>("EventRuntime", "Event bus").has_value());
    CHECK(mgr.registerSubsystem<Core::Subsystems::CommandRuntime>(
                     "CommandRuntime",
                     "Command subsystem",
                     Core::Subsystems::SubsystemDeps<Core::Subsystems::EventRuntime>())
                  .has_value());
    CHECK(mgr.loadAll().has_value());

    auto cmdRuntime = mgr.getSubsystem<Core::Subsystems::CommandRuntime>();
    CHECK(cmdRuntime != nullptr);
    cmdRuntime->setConfigPathOverride(tempDir.path / "CloverCore" / "commands.json");

    std::vector<RecordedSend> sentMessages;
    std::atomic               nextMsgSeq{100};
    cmdRuntime->setChatSender(
            [&](Nt::Peer peer, const Nt::SendableMessage& msg) -> Async::Future<Nt::SendMessageResult> {
                const std::string id = "sent_" + std::to_string(nextMsgSeq.fetch_add(1));
                sentMessages.push_back(RecordedSend{.peer = std::move(peer), .segments = msg.segments(), .msgId = id});
                return Async::Future<Nt::SendMessageResult>::resolved(Nt::SendMessageResult{.msgId = id, .msgSeq = 1});
            });

    cmdRuntime->setQuotedMessageFetcher(
            [](Nt::Peer, const std::string& msgId) -> Async::Future<std::optional<Nt::MessageRecord>> {
                if (msgId == "quoted_img_msg") {
                    Nt::MessageRecord rec;
                    rec.msgId = msgId;
                    rec.segments.push_back(Nt::ToSegment(Nt::ImageSeg{
                            .file   = "quoted.jpg",
                            .url    = "https://example.com/quoted.jpg",
                            .width  = 640,
                            .height = 480,
                    }));
                    return Async::Future<std::optional<Nt::MessageRecord>>::resolved(std::move(rec));
                }
                return Async::Future<std::optional<Nt::MessageRecord>>::resolved(std::nullopt);
            });

    CHECK(mgr.enableAll().has_value());

    CHECK(CommandRegistry::config().chatMode == CommandChatMode::Auto);
    const auto expectedInitialMode = Host::IsHeadless() ? CommandChatMode::All : CommandChatMode::Off;
    CHECK(CommandRegistry::effectiveChatMode() == expectedInitialMode);
    CHECK(CommandRegistry::isChatEnabled() == Host::IsHeadless());
    if (Host::IsHeadless()) {
        CHECK(Event::EventBus::listenerCount("clovernt:message") == 1u);
        CHECK(Event::EventBus::listenerCount("clovernt:message-sent") == 1u);
    } else {
        CHECK(Event::EventBus::listenerCount("clovernt:message") == 0u);
        CHECK(Event::EventBus::listenerCount("clovernt:message-sent") == 0u);
    }

    auto statusCmd = CommandRegistry::command("status", "Check system status", "PluginA");
    CHECK(statusCmd.valid());
    statusCmd.aliases({"stat", "状态"}).scopes(CommandScope::All).execute([](CommandContext& ctx) {
        ctx.output().success("status-ok-A");
        Reflect::BridgeValue::Object data;
        data.emplace_back("plugin", Reflect::BridgeValue{std::string{"PluginA"}});
        ctx.output().setData(Reflect::BridgeValue{std::move(data)});
    });

    auto res1 = CommandRegistry::execute("status", CommandOrigin::Programmatic("Test")).get();
    CHECK(res1.has_value());
    CHECK(res1->ok());
    CHECK(res1->plainText == "status-ok-A");
    CHECK(res1->qualifiedName == "PluginA:status");
    CHECK(res1->data.has_value());

    auto resAlias = CommandRegistry::execute("/状态", CommandOrigin::Console()).get();
    CHECK(resAlias.has_value() && resAlias->ok() && resAlias->plainText == "status-ok-A");

    auto calcCmd = CommandRegistry::command("calc", "Overloaded command", "PluginA");
    calcCmd.overload()
            .param<std::int32_t>("value", "Number", {.minValue = -100.0, .maxValue = 100.0})
            .flag("double", 'd', "Double the value")
            .execute([](CommandContext& ctx, const std::int32_t val) {
                const std::int32_t out = ctx.hasFlag("double") ? val * 2 : val;
                ctx.output().success("int:{}", out);
            });
    calcCmd.overload().param<std::string>("text").execute(
            [](CommandContext& ctx, const std::string& text) { ctx.output().success("str:{}", text); });

    auto calcNeg = CommandRegistry::execute("/calc -5", CommandOrigin::Console()).get();
    CHECK(calcNeg.has_value() && calcNeg->ok() && calcNeg->plainText == "int:-5");

    auto calcFlag = CommandRegistry::execute("/calc 21 -d", CommandOrigin::Console()).get();
    CHECK(calcFlag.has_value() && calcFlag->ok() && calcFlag->plainText == "int:42");

    auto calcStr = CommandRegistry::execute("/calc hello", CommandOrigin::Console()).get();
    CHECK(calcStr.has_value() && calcStr->ok() && calcStr->plainText == "str:hello");

    auto calcOob = CommandRegistry::execute("/calc 500", CommandOrigin::Console()).get();
    CHECK(calcOob.has_value() && calcOob->ok() && calcOob->plainText == "str:500");

    auto groupCmd = CommandRegistry::command("group", "Group moderation", "ModPlugin");
    groupCmd.scopes(CommandScope::Group | CommandScope::System)
            .role(CommandRole::GroupAdmin)
            .permission("mod.group.manage");

    MuteParams lastMute{};
    groupCmd.subcommand("mute", "Mute a member")
            .overload<MuteParams>()
            .required(&MuteParams::target, "target", "Target user", {.fallbackQuote = true})
            .optional(&MuteParams::duration, "duration", "Duration")
            .optional(&MuteParams::reason, "reason", "Reason")
            .flag(&MuteParams::silent, "silent", 's', "Silent mode")
            .execute([&](CommandContext& ctx, const MuteParams& p) {
                lastMute = p;
                ctx.output().success("muted {} for {} (silent={})", p.target.display(), p.duration.format(), p.silent);
            });

    auto deniedRes =
            CommandRegistry::execute("/group mute 123456 5m", CommandOrigin::Group(888, 10001, "member")).get();
    CHECK(deniedRes.has_value() && deniedRes->status == CommandStatus::PermissionDenied);

    auto scopeRes = CommandRegistry::execute("/group mute 123456 5m", CommandOrigin::Private(10001)).get();
    CHECK(scopeRes.has_value() && scopeRes->status == CommandStatus::ScopeMismatch);

    {
        std::vector segs{
                Nt::ToSegment(Nt::TextSeg{.text = "/group mute "}),
                Nt::ToSegment(Nt::AtSeg{.uin = 555666, .uid = "u_555", .name = "Alice"}),
                Nt::ToSegment(Nt::TextSeg{.text = " 1h30m --silent spam links here"}),
        };
        auto okMute = CommandRegistry::executeSegments(segs, CommandOrigin::Group(888, 20001, "admin")).get();
        CHECK(okMute.has_value() && okMute->ok());
        CHECK(lastMute.target.uin == 555666);
        CHECK(lastMute.target.fromMention);
        CHECK(lastMute.duration.seconds() == 5400);
        CHECK(lastMute.silent);
        CHECK(lastMute.reason.has_value() && lastMute.reason->value == "spam links here");
    }

    {
        auto origin  = CommandOrigin::Group(888, 20001, "owner");
        origin.quote = Nt::QuotedMessage{.msgId = "q1", .senderUin = 777888, .senderUid = "u_777", .senderName = "Bob"};
        auto res     = CommandRegistry::execute("/group mute 2m spamming", origin).get();
        CHECK(res.has_value() && res->ok());
        CHECK(lastMute.target.uin == 777888);
        CHECK(lastMute.target.fromQuote);
        CHECK(lastMute.duration.seconds() == 120);
        CHECK(lastMute.reason.has_value() && lastMute.reason->value == "spamming");
    }

    auto subTypo = CommandRegistry::execute("/group mut", CommandOrigin::Console()).get();
    CHECK(subTypo.has_value() && subTypo->status == CommandStatus::ParseError);
    CHECK(subTypo->plainText.contains("mute"));

    AutoReflectedParams lastAuto{};
    CommandRegistry::command("paint", "Auto-reflected params", "PluginA")
            .overload<AutoReflectedParams>()
            .execute([&](CommandContext& ctx, const AutoReflectedParams& p) {
                lastAuto = p;
                ctx.output().success("painted");
            });

    auto autoRes = CommandRegistry::execute("/paint 7 green banner", CommandOrigin::Console()).get();
    CHECK(autoRes.has_value() && autoRes->ok());
    CHECK(lastAuto.count == 7);
    CHECK(lastAuto.color == ColorChoice::Green);
    CHECK(lastAuto.label.has_value() && *lastAuto.label == "banner");

    auto enumTypo = CommandRegistry::execute("/paint 7 grene", CommandOrigin::Console()).get();
    CHECK(enumTypo.has_value() && enumTypo->status == CommandStatus::ParseError);
    CHECK(enumTypo->plainText.contains("Green"));

    std::string fetchedImageUrl;
    CommandRegistry::command("ocr", "OCR image", "PluginA")
            .overload()
            .param<ImageArg>("image", "Target image", {.fallbackQuote = true})
            .execute([&](CommandContext& ctx, const ImageArg& img) {
                fetchedImageUrl = img.url();
                ctx.output().success("ocr:{}", img.url());
            });

    {
        auto origin  = CommandOrigin::Group(888, 10001, "member");
        origin.quote = Nt::QuotedMessage{.msgId = "quoted_img_msg", .senderUin = 999};
        auto res     = CommandRegistry::execute("/ocr", origin).get();
        CHECK(res.has_value() && res->ok());
        CHECK(fetchedImageUrl == "https://example.com/quoted.jpg");
    }

    auto targetsEnum = CommandRegistry::softEnum("deploy_targets", {"alpha", "beta"}, "PluginA");
    CHECK(targetsEnum.valid());
    CHECK(targetsEnum.add("gamma").has_value());
    CHECK(targetsEnum.values().size() == 3u);

    CommandRegistry::command("deploy", "Deploy target", "PluginA")
            .overload()
            .param<SoftEnum<"deploy_targets">>("target")
            .execute([](CommandContext& ctx, const SoftEnum<"deploy_targets">& t) {
                ctx.output().success("deployed:{}", t.value);
            });

    auto depOk = CommandRegistry::execute("/deploy gamma", CommandOrigin::Console()).get();
    CHECK(depOk.has_value() && depOk->ok() && depOk->plainText == "deployed:gamma");

    auto depTypo = CommandRegistry::execute("/deploy gamm", CommandOrigin::Console()).get();
    CHECK(depTypo.has_value() && depTypo->status == CommandStatus::ParseError);
    CHECK(depTypo->plainText.contains("gamma"));

    auto completions = CommandRegistry::complete("/deploy g", std::nullopt, CommandOrigin::Console());
    CHECK(completions.size() == 1u && completions[0].value == "gamma" && completions[0].kind == "softEnum");

    CommandRegistry::command("status", "PluginB status", "PluginB").execute([](CommandContext& ctx) {
        ctx.output().success("status-ok-B");
    });

    auto conflict = CommandRegistry::execute("/status", CommandOrigin::Console()).get();
    CHECK(conflict.has_value() && conflict->status == CommandStatus::Conflict);
    CHECK(conflict->plainText.contains("PluginA:status"));
    CHECK(conflict->plainText.contains("PluginB:status"));

    auto qualA = CommandRegistry::execute("/PluginA:status", CommandOrigin::Console()).get();
    CHECK(qualA.has_value() && qualA->ok() && qualA->plainText == "status-ok-A");
    auto qualB = CommandRegistry::execute("/PluginB:status", CommandOrigin::Console()).get();
    CHECK(qualB.has_value() && qualB->ok() && qualB->plainText == "status-ok-B");

    auto permId = CommandRegistry::setPermissionResolver(
            10,
            [](const CommandOrigin& origin, const CommandMeta&, const std::string_view node) -> Expected<bool> {
                if (node == "mod.group.manage" && origin.senderUin == 424242) {
                    return true;
                }
                return false;
            },
            "PermPlugin");
    CHECK(permId.has_value());

    auto grantedByExt =
            CommandRegistry::execute("/group mute 123456 1m", CommandOrigin::Group(888, 424242, "member")).get();
    CHECK(grantedByExt.has_value() && grantedByExt->ok());

    auto deniedByExt =
            CommandRegistry::execute("/group mute 123456 1m", CommandOrigin::Group(888, 20001, "admin")).get();
    CHECK(deniedByExt.has_value() && deniedByExt->status == CommandStatus::PermissionDenied);
    CHECK(CommandRegistry::removePermissionResolver(*permId));

    CommandRegistry::command("guarded", "Guarded command", "PluginA")
            .guard([](const CommandOrigin& origin) -> Expected<void> {
                if (origin.groupId != 777) {
                    return Unexpected(ErrorCategory::Command, CommonErrorCode::PermissionDenied, "only group 777");
                }
                return {};
            })
            .execute([](CommandContext& ctx) { ctx.output().success("passed"); });
    CHECK(CommandRegistry::execute("/guarded", CommandOrigin::Group(888, 1)).get()->status ==
          CommandStatus::GuardRejected);
    CHECK(CommandRegistry::execute("/guarded", CommandOrigin::Group(777, 1)).get()->ok());

    std::vector<std::string> mwTrace;
    auto                     mw1 = CommandRegistry::use(
            20,
            [&](CommandMiddlewareContext& mw, const CommandNextFn next) -> Async::Future<> {
                mwTrace.emplace_back("mw1:before");
                if (mw.context.origin().senderUin == 999999) {
                    mw.cancel("blocked by middleware");
                    co_return {};
                }
                (void) co_await next();
                mwTrace.emplace_back("mw1:after");
                co_return {};
            },
            "MwPlugin");
    auto mw2 = CommandRegistry::use(
            10,
            [&](CommandMiddlewareContext&, const CommandNextFn next) -> Async::Future<> {
                mwTrace.emplace_back("mw2:before");
                (void) co_await next();
                mwTrace.emplace_back("mw2:after");
                co_return {};
            },
            "MwPlugin");
    CHECK(mw1.has_value() && mw2.has_value());

    std::atomic executedEvents{0};
    auto        evSub = Event::EventBus::on<Event::Events::CommandExecuted>(
            [&](const Event::CommandExecutedEvent& ev) {
                if (ev.qualifiedName == "PluginA:status") {
                    executedEvents.fetch_add(1);
                }
            },
            Event::EventPriority::Monitor,
            "TestObserver");
    CHECK(evSub.has_value());

    mwTrace.clear();
    auto mwOk = CommandRegistry::execute("/PluginA:status", CommandOrigin::Console()).get();
    CHECK(mwOk.has_value() && mwOk->ok());
    CHECK(mwTrace.size() == 4u);
    CHECK(mwTrace[0] == "mw1:before" && mwTrace[1] == "mw2:before" && mwTrace[2] == "mw2:after" &&
          mwTrace[3] == "mw1:after");
    CHECK(executedEvents.load() == 1);

    auto mwCancelled = CommandRegistry::execute("/PluginA:status", CommandOrigin::Group(888, 999999)).get();
    CHECK(mwCancelled.has_value() && mwCancelled->status == CommandStatus::Cancelled);
    CHECK(mwCancelled->plainText == "blocked by middleware");

    CHECK(CommandRegistry::removeMiddleware(*mw1));
    CHECK(CommandRegistry::removeMiddleware(*mw2));

    CommandRegistry::command("slow", "Async command", "PluginA").execute([](CommandContext& ctx) -> Async::Future<> {
        auto [fut, prom] = Async::MakePromise<void>();
        std::thread([p = std::move(prom)]() mutable {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            p.resolve();
        }).detach();
        (void) co_await ctx.reply("working...");
        (void) co_await fut;
        ctx.output().success("done!");
        co_return {};
    });

    Event::MessageEvent chatMsg;
    chatMsg.msgId     = "incoming_1";
    chatMsg.msgSeq    = 55;
    chatMsg.chatType  = 2;
    chatMsg.subType   = "group";
    chatMsg.peerUid   = "group_888";
    chatMsg.groupId   = 888;
    chatMsg.senderUin = 10001;
    chatMsg.selfUin   = 10000;
    chatMsg.rawText   = "/slow";
    chatMsg.segments  = {Nt::ToSegment(Nt::TextSeg{.text = "/slow"})};

    {
        auto offCfg     = CommandRegistry::config();
        offCfg.chatMode = CommandChatMode::Off;
        CHECK(CommandRegistry::setConfig(offCfg, false).has_value());
        CHECK(CommandRegistry::effectiveChatMode() == CommandChatMode::Off);
        CHECK(!CommandRegistry::isChatEnabled());
        CHECK(Event::EventBus::listenerCount("clovernt:message") == 0u);
        CHECK(Event::EventBus::listenerCount("clovernt:message-sent") == 0u);

        sentMessages.clear();
        CHECK(cmdRuntime->handleChatMessage(chatMsg, false).get()->status == CommandStatus::NotMatched);
        CHECK(cmdRuntime->handleChatMessage(chatMsg, true).get()->status == CommandStatus::NotMatched);
        CHECK(sentMessages.empty());
        CHECK(CommandRegistry::execute("/PluginA:status", CommandOrigin::Console()).get()->ok());
    }

    {
        auto selfCfg              = CommandRegistry::config();
        selfCfg.chatMode          = CommandChatMode::SelfOnly;
        selfCfg.allowSelfMessages = false;
        CHECK(CommandRegistry::setConfig(selfCfg, false).has_value());
        CHECK(CommandRegistry::effectiveChatMode() == CommandChatMode::SelfOnly);
        CHECK(CommandRegistry::isChatEnabled());
        CHECK(Event::EventBus::listenerCount("clovernt:message") == 0u);
        CHECK(Event::EventBus::listenerCount("clovernt:message-sent") == 1u);

        sentMessages.clear();
        Event::MessageEvent selfCmdMsg = chatMsg;
        selfCmdMsg.msgId               = "self_cmd_1";
        selfCmdMsg.rawText             = "/PluginA:status";
        selfCmdMsg.segments            = {Nt::ToSegment(Nt::TextSeg{.text = "/PluginA:status"})};

        CHECK(cmdRuntime->handleChatMessage(selfCmdMsg, false).get()->status == CommandStatus::NotMatched);
        CHECK(sentMessages.empty());

        selfCmdMsg.subType = "self";
        auto selfRes       = cmdRuntime->handleChatMessage(selfCmdMsg, true).get();
        CHECK(selfRes.has_value() && selfRes->ok());
        CHECK(sentMessages.size() == 1u);

        Event::MessageEvent selfEcho = selfCmdMsg;
        selfEcho.msgId               = sentMessages[0].msgId;
        selfEcho.rawText             = "status-ok-A";
        selfEcho.segments            = {Nt::ToSegment(Nt::TextSeg{.text = "status-ok-A"})};
        CHECK(cmdRuntime->handleChatMessage(selfEcho, true).get()->status == CommandStatus::NotMatched);
    }

    {
        auto allNoSelf              = CommandRegistry::config();
        allNoSelf.chatMode          = CommandChatMode::All;
        allNoSelf.allowSelfMessages = false;
        CHECK(CommandRegistry::setConfig(allNoSelf, false).has_value());
        CHECK(Event::EventBus::listenerCount("clovernt:message") == 1u);
        CHECK(Event::EventBus::listenerCount("clovernt:message-sent") == 0u);
        CHECK(cmdRuntime->handleChatMessage(chatMsg, true).get()->status == CommandStatus::NotMatched);
    }

    {
        auto allCfg              = CommandRegistry::config();
        allCfg.chatMode          = CommandChatMode::All;
        allCfg.allowSelfMessages = true;
        CHECK(CommandRegistry::setConfig(allCfg, false).has_value());
        CHECK(CommandRegistry::effectiveChatMode() == CommandChatMode::All);
        CHECK(CommandRegistry::isChatEnabled());
        CHECK(Event::EventBus::listenerCount("clovernt:message") == 1u);
        CHECK(Event::EventBus::listenerCount("clovernt:message-sent") == 1u);
    }

    sentMessages.clear();
    auto chatRes = cmdRuntime->handleChatMessage(chatMsg, false).get();
    CHECK(chatRes.has_value() && chatRes->ok());
    CHECK(sentMessages.size() == 2u);

    CHECK(sentMessages[0].segments.size() == 2u && sentMessages[0].segments[0].is<Nt::ReplySeg>());
    CHECK(sentMessages[1].segments.size() == 2u && sentMessages[1].segments[1].as<Nt::TextSeg>().text == "done!");

    Event::MessageEvent echoSelf = chatMsg;
    echoSelf.msgId               = sentMessages[1].msgId;
    echoSelf.subType             = "self";
    echoSelf.rawText             = "done!";
    echoSelf.segments            = {Nt::ToSegment(Nt::TextSeg{.text = "done!"})};
    auto echoRes                 = cmdRuntime->handleChatMessage(echoSelf, true).get();
    CHECK(echoRes.has_value() && echoRes->status == CommandStatus::NotMatched);

    sentMessages.clear();
    Event::MessageEvent normalChat = chatMsg;
    normalChat.msgId               = "normal_1";
    normalChat.rawText             = "I'm happy today";
    normalChat.segments            = {Nt::ToSegment(Nt::TextSeg{.text = "I'm happy today"})};
    auto normalRes                 = cmdRuntime->handleChatMessage(normalChat, false).get();
    CHECK(normalRes.has_value() && normalRes->status == CommandStatus::NotMatched);
    CHECK(sentMessages.empty());

    sentMessages.clear();
    Event::MessageEvent mentionMsg = chatMsg;
    mentionMsg.msgId               = "mention_1";
    mentionMsg.segments            = {
            Nt::ToSegment(Nt::AtSeg{.uin = 10000, .uid = "bot_uid", .name = "Bot"}),
            Nt::ToSegment(Nt::TextSeg{.text = " PluginA:status"}),
    };
    auto mentionRes = cmdRuntime->handleChatMessage(mentionMsg, false).get();
    CHECK(mentionRes.has_value() && mentionRes->ok());
    CHECK(sentMessages.size() == 1u);

    CommandRegistry::command("ping", "No-prefix command", "PluginA").noPrefix().execute([](CommandContext& ctx) {
        ctx.output().success("pong");
    });
    CommandRegistry::command("bang", "Custom prefix command", "PluginA")
            .prefixes({"!!"})
            .execute([](CommandContext& ctx) { ctx.output().success("boom"); });

    Event::MessageEvent noPfxMsg = chatMsg;
    noPfxMsg.rawText             = "ping";
    noPfxMsg.segments            = {Nt::ToSegment(Nt::TextSeg{.text = "ping"})};
    CHECK(cmdRuntime->handleChatMessage(noPfxMsg, false).get()->ok());

    Event::MessageEvent customPfxMsg = chatMsg;
    customPfxMsg.rawText             = "!!bang";
    customPfxMsg.segments            = {Nt::ToSegment(Nt::TextSeg{.text = "!!bang"})};
    CHECK(cmdRuntime->handleChatMessage(customPfxMsg, false).get()->ok());

    auto helpMember = CommandRegistry::execute("/help", CommandOrigin::Group(888, 10001, "member")).get();
    CHECK(helpMember.has_value() && helpMember->ok());
    CHECK(!helpMember->plainText.contains("/group")); // Member cannot see GroupAdmin command!
    CHECK(helpMember->plainText.contains("/calc"));

    auto helpAdmin = CommandRegistry::execute("/help group mute", CommandOrigin::Group(888, 20001, "admin")).get();
    CHECK(helpAdmin.has_value() && helpAdmin->ok());
    CHECK(helpAdmin->plainText.contains("<target: user>"));
    CHECK(helpAdmin->plainText.contains("--silent/-s"));

    auto cfg      = CommandRegistry::config();
    cfg.chatMode  = CommandChatMode::SelfOnly;
    cfg.prefixes  = {"/", "!"};
    cfg.botAdmins = {314159};
    CHECK(CommandRegistry::setConfig(cfg, true).has_value());
    auto reloaded = CommandRegistry::reloadConfig();
    CHECK(reloaded.has_value());
    CHECK(reloaded->chatMode == CommandChatMode::SelfOnly);
    CHECK(CommandRegistry::effectiveChatMode() == CommandChatMode::SelfOnly);
    CHECK(Event::EventBus::listenerCount("clovernt:message") == 0u);
    CHECK(Event::EventBus::listenerCount("clovernt:message-sent") == 1u);
    CHECK(reloaded->prefixes.size() == 2u && reloaded->prefixes[1] == "!");
    CHECK(reloaded->botAdmins.size() == 1u && reloaded->botAdmins[0] == 314159);

    CHECK(CommandRegistry::clearPlugin("PluginA").has_value());
    CHECK(CommandRegistry::waitPluginIdle("PluginA").has_value());
    CHECK(CommandRegistry::getSoftEnumValues("deploy_targets").empty());
    CHECK(CommandRegistry::execute("/PluginA:status", CommandOrigin::Console()).get()->status ==
          CommandStatus::UnknownCommand);

    auto nowUnambiguous = CommandRegistry::execute("/status", CommandOrigin::Console()).get();
    CHECK(nowUnambiguous.has_value() && nowUnambiguous->ok() && nowUnambiguous->plainText == "status-ok-B");

    {
        auto allCfg                        = CommandRegistry::config();
        allCfg.chatMode                    = CommandChatMode::All;
        allCfg.prefixes                    = {"/"};
        allCfg.replyOnError.parseError     = true;
        allCfg.replyOnError.unknownCommand = false;
        CHECK(CommandRegistry::setConfig(allCfg, false).has_value());

        int          appidCalls   = 0;
        std::int64_t quotedSender = 0;
        auto         appidScoped  = CommandRegistry::command("appid", "Check sender AppID", "BotUtils")
                                            .scopes(CommandScope::ChatWithSelf)
                                            .execute([&](CommandContext& ctx) {
                                       ++appidCalls;
                                       quotedSender = ctx.origin().quote ? ctx.origin().quote->senderUin : 0;
                                       ctx.output().info("ok");
                                            })
                                            .scoped();
        CHECK(appidScoped.valid());
        CHECK(appidScoped.handle().meta().has_value());
        CHECK(CommandRegistry::find("appid").has_value());
        CHECK(CommandRegistry::find("BotUtils:appid").has_value());

        sentMessages.clear();
        Event::MessageEvent quotedGroup = chatMsg;
        quotedGroup.msgId               = "quoted_group_1";
        quotedGroup.quote =
                Nt::QuotedMessage{.msgId = "q_bob", .msgSeq = 9527, .senderUin = 30003, .senderUid = "u_bob"};
        quotedGroup.segments = {
                Nt::ToSegment(Nt::ReplySeg{.msgId = "q_bob", .msgSeq = 9527, .senderUin = 30003, .senderUid = "u_bob"}),
                Nt::ToSegment(Nt::AtSeg{.uin = 30003, .uid = "u_bob", .name = "@Bob"}),
                Nt::ToSegment(Nt::TextSeg{.text = "\xC2\xA0/appid"}),
        };
        auto qRes = cmdRuntime->handleChatMessage(quotedGroup, false).get();
        CHECK(qRes.has_value() && qRes->ok());
        CHECK(appidCalls == 1 && quotedSender == 30003);

        Event::MessageEvent quotedMentionBoth = quotedGroup;
        quotedMentionBoth.msgId               = "quoted_group_2";
        quotedMentionBoth.segments            = {
                Nt::ToSegment(Nt::ReplySeg{.msgId = "q_bob", .msgSeq = 9527, .senderUin = 30003, .senderUid = "u_bob"}),
                Nt::ToSegment(Nt::TextSeg{.text = " "}),
                Nt::ToSegment(Nt::AtSeg{.uin = 30003, .uid = "u_bob", .name = "@Bob"}),
                Nt::ToSegment(Nt::TextSeg{.text = "\xE3\x80\x80"}),
                Nt::ToSegment(Nt::AtSeg{.uin = 10000, .uid = "bot_uid", .name = "@Bot"}),
                Nt::ToSegment(Nt::TextSeg{.text = "\xC2\xA0\xE2\x80\x8B/appid"}),
        };
        auto qBothRes = cmdRuntime->handleChatMessage(quotedMentionBoth, false).get();
        CHECK(qBothRes.has_value() && qBothRes->ok());
        CHECK(appidCalls == 2);

        Event::MessageEvent atThirdParty = quotedGroup;
        atThirdParty.msgId               = "quoted_group_3";
        atThirdParty.segments            = {
                Nt::ToSegment(Nt::ReplySeg{.msgId = "q_bob", .msgSeq = 9527, .senderUin = 30003, .senderUid = "u_bob"}),
                Nt::ToSegment(Nt::AtSeg{.uin = 99999, .uid = "u_third", .name = "@Third"}),
                Nt::ToSegment(Nt::TextSeg{.text = " /appid"}),
        };
        CHECK(cmdRuntime->handleChatMessage(atThirdParty, false).get()->status == CommandStatus::NotMatched);

        Event::MessageEvent nbspMention = chatMsg;
        nbspMention.msgId               = "nbsp_mention_1";
        nbspMention.segments            = {
                Nt::ToSegment(Nt::AtSeg{.uin = 10000, .uid = "bot_uid", .name = "Bot"}),
                Nt::ToSegment(Nt::TextSeg{.text = "\xC2\xA0/appid\xC2\xA0"}),
        };
        CHECK(cmdRuntime->handleChatMessage(nbspMention, false).get()->ok());
        CHECK(appidCalls == 3);

        auto bangScoped = CommandRegistry::command("bang2", "Custom prefix test", "BotUtils")
                                  .prefixes({"!!"})
                                  .execute([](CommandContext& ctx) { ctx.output().success("bang2-ok"); })
                                  .scoped();

        Event::MessageEvent leakAttempt = chatMsg;
        leakAttempt.msgId               = "custom_leak_1";
        leakAttempt.rawText             = "!!appid";
        leakAttempt.segments            = {Nt::ToSegment(Nt::TextSeg{.text = "!!appid"})};
        CHECK(cmdRuntime->handleChatMessage(leakAttempt, false).get()->status == CommandStatus::NotMatched);

        auto customComp = CommandRegistry::complete("!!ba", std::nullopt, CommandOrigin::Console());
        CHECK(customComp.size() == 1u && customComp[0].value == "bang2");

        auto flagComp = CommandRegistry::complete("/calc -d ", std::nullopt, CommandOrigin::Console());
        (void) flagComp;

        sentMessages.clear();
        Event::MessageEvent unclosedNonCmd = chatMsg;
        unclosedNonCmd.msgId               = "unclosed_1";
        unclosedNonCmd.rawText             = "/notacmd \"unclosed";
        unclosedNonCmd.segments            = {Nt::ToSegment(Nt::TextSeg{.text = "/notacmd \"unclosed"})};
        CHECK(cmdRuntime->handleChatMessage(unclosedNonCmd, false).get()->status == CommandStatus::NotMatched);
        CHECK(sentMessages.empty());

        auto noPfxArgs = CommandRegistry::command("roll", "Roll dice", "BotUtils")
                                 .noPrefix()
                                 .overload()
                                 .param<std::int32_t>("max", "Max value", {.minValue = 1.0})
                                 .execute([](CommandContext& ctx, const std::int32_t max) {
                                     ctx.output().success("rolled {}", max);
                                 })
                                 .scoped();

        sentMessages.clear();
        Event::MessageEvent normalRollSentence = chatMsg;
        normalRollSentence.msgId               = "roll_sentence_1";
        normalRollSentence.rawText             = "roll a dice";
        normalRollSentence.segments            = {Nt::ToSegment(Nt::TextSeg{.text = "roll a dice"})};
        auto rollFail                          = cmdRuntime->handleChatMessage(normalRollSentence, false).get();
        CHECK(rollFail.has_value() && rollFail->status == CommandStatus::ParseError);
        CHECK(sentMessages.empty());

        auto boundErr = CommandRegistry::execute("/roll 0", CommandOrigin::Console()).get();
        CHECK(boundErr.has_value() && boundErr->status == CommandStatus::ParseError);
        CHECK(boundErr->plainText.contains(">= 1"));
        CHECK(!boundErr->plainText.contains("1.000000"));

        auto mentionOnly = CommandRegistry::command("pingm", "Mention required in group", "BotUtils")
                                   .requireMention()
                                   .execute([](CommandContext& ctx) { ctx.output().success("pongm"); })
                                   .scoped();
        CHECK(mentionOnly.handle().meta()->requireMention);

        sentMessages.clear();
        Event::MessageEvent grpNoMention = chatMsg;
        grpNoMention.msgId               = "mention_req_1";
        grpNoMention.rawText             = "/pingm";
        grpNoMention.segments            = {Nt::ToSegment(Nt::TextSeg{.text = "/pingm"})};
        CHECK(cmdRuntime->handleChatMessage(grpNoMention, false).get()->status == CommandStatus::NotMatched);
        CHECK(sentMessages.empty());

        Event::MessageEvent grpWithMention = chatMsg;
        grpWithMention.msgId               = "mention_req_2";
        grpWithMention.segments            = {
                Nt::ToSegment(Nt::AtSeg{.uin = 10000, .uid = "bot_uid", .name = "Bot"}),
                Nt::ToSegment(Nt::TextSeg{.text = " /pingm"}),
        };
        CHECK(cmdRuntime->handleChatMessage(grpWithMention, false).get()->ok());

        Event::MessageEvent privNoMention = chatMsg;
        privNoMention.msgId               = "mention_req_3";
        privNoMention.chatType            = 1;
        privNoMention.subType             = "friend";
        privNoMention.groupId             = 0;
        privNoMention.peerUid             = "u_10001";
        privNoMention.rawText             = "/pingm";
        privNoMention.segments            = {Nt::ToSegment(Nt::TextSeg{.text = "/pingm"})};
        CHECK(cmdRuntime->handleChatMessage(privNoMention, false).get()->ok());

        auto silentCmd = CommandRegistry::command("silentcmd", "Silent on parse error", "BotUtils")
                                 .silentOnError()
                                 .overload()
                                 .param<std::int32_t>("num")
                                 .execute([](CommandContext& ctx, const std::int32_t n) { ctx.output().info("{}", n); })
                                 .scoped();
        CHECK(silentCmd.handle().meta()->replyOnError == std::optional{false});

        sentMessages.clear();
        Event::MessageEvent badSilent = chatMsg;
        badSilent.msgId               = "silent_bad_1";
        badSilent.rawText             = "/silentcmd nope";
        badSilent.segments            = {Nt::ToSegment(Nt::TextSeg{.text = "/silentcmd nope"})};
        CHECK(cmdRuntime->handleChatMessage(badSilent, false).get()->status == CommandStatus::ParseError);
        CHECK(sentMessages.empty());

        std::vector<std::vector<Nt::ForwardNode>> sentForwards;
        cmdRuntime->setForwardSender([&](Nt::Peer,
                                         std::vector<Nt::ForwardNode> nodes,
                                         std::string,
                                         std::string,
                                         std::string) -> Async::Future<Nt::SendMessageResult> {
            sentForwards.push_back(std::move(nodes));
            return Async::Future<Nt::SendMessageResult>::resolved(Nt::SendMessageResult{.msgId = "fwd_1", .msgSeq = 2});
        });
        std::vector<std::pair<std::string, std::string>> sentReactions;
        cmdRuntime->setReactionSender([&](Nt::Peer, std::string msgId, std::string emojiId, bool) -> Async::Future<> {
            sentReactions.emplace_back(std::move(msgId), std::move(emojiId));
            return Async::Future<>::resolved();
        });
        cmdRuntime->setQuotedMessageBySeqFetcher(
                [](Nt::Peer, const std::int64_t msgSeq) -> Async::Future<std::optional<Nt::MessageRecord>> {
                    if (msgSeq == 7777) {
                        Nt::MessageRecord rec;
                        rec.msgId   = "resolved_by_seq_7777";
                        rec.msgSeq  = 7777;
                        rec.rawText = "quoted body";
                        return Async::Future<std::optional<Nt::MessageRecord>>::resolved(std::move(rec));
                    }
                    return Async::Future<std::optional<Nt::MessageRecord>>::resolved(std::nullopt);
                });

        auto fwdScoped = CommandRegistry::command("fwdtest", "Forward test", "BotUtils")
                                 .execute([](CommandContext& ctx) -> Async::Future<> {
                                     std::vector<Nt::ForwardNode> nodes;
                                     nodes.push_back(Nt::ForwardNode{
                                             .segments = {Nt::ToSegment(Nt::TextSeg{.text = "[Meta]\nOK"})},
                                     });
                                     (void) co_await ctx.replyForward(std::move(nodes), "[Card]");
                                     co_return {};
                                 })
                                 .scoped();

        auto fwdConsole = CommandRegistry::execute("/fwdtest", CommandOrigin::Console()).get();
        CHECK(fwdConsole.has_value() && fwdConsole->ok());
        CHECK(fwdConsole->plainText == "[Meta]\nOK");
        CHECK(sentForwards.empty());

        Event::MessageEvent fwdChat = chatMsg;
        fwdChat.msgId               = "fwd_chat_1";
        fwdChat.rawText             = "/fwdtest";
        fwdChat.segments            = {Nt::ToSegment(Nt::TextSeg{.text = "/fwdtest"})};
        sentMessages.clear();
        auto fwdChatRes = cmdRuntime->handleChatMessage(fwdChat, false).get();
        CHECK(fwdChatRes.has_value() && fwdChatRes->ok());
        CHECK(sentForwards.size() == 1u && sentMessages.empty());

        std::string fetchedQuotedText;
        auto        reactScoped = CommandRegistry::command("reacttest", "React and quote fetch", "BotUtils")
                                          .execute([&](CommandContext& ctx) -> Async::Future<> {
                                       if (auto q = co_await ctx.fetchQuotedMessage(); q && q->has_value()) {
                                           fetchedQuotedText = (*q)->rawText;
                                       }
                                       (void) co_await ctx.react("128077", true);
                                       co_return {};
                                          })
                                          .scoped();

        Event::MessageEvent reactMsg = chatMsg;
        reactMsg.msgId               = "react_chat_1";
        reactMsg.quote               = Nt::QuotedMessage{.msgId = {}, .msgSeq = 7777, .senderUin = 30003};
        reactMsg.segments            = {
                Nt::ToSegment(Nt::ReplySeg{.msgId = {}, .msgSeq = 7777, .senderUin = 30003}),
                Nt::ToSegment(Nt::AtSeg{.uin = 30003}),
                Nt::ToSegment(Nt::TextSeg{.text = " /reacttest"}),
        };
        auto reactRes = cmdRuntime->handleChatMessage(reactMsg, false).get();
        CHECK(reactRes.has_value() && reactRes->ok());
        CHECK(fetchedQuotedText == "quoted body");
        CHECK(sentReactions.size() == 1u && sentReactions[0].first == "resolved_by_seq_7777" &&
              sentReactions[0].second == "128077");

        // Group member role resolution for incoming chat commands (QQNT rawMsg.roleType is typically 0 -> "member")
        std::atomic<int> roleResolveCalls{0};
        cmdRuntime->setGroupMemberRoleResolver(
                [&](const std::int64_t groupId,
                    const std::int64_t senderUin,
                    const std::string& senderUid) -> Async::Future<std::optional<std::string>> {
                    roleResolveCalls.fetch_add(1, std::memory_order_relaxed);
                    if (groupId == 888) {
                        if (senderUin == 20001 || senderUid == "u_admin") {
                            return Async::Future<std::optional<std::string>>::resolved(std::string{"admin"});
                        }
                        if (senderUin == 20002 || senderUid == "u_owner") {
                            return Async::Future<std::optional<std::string>>::resolved(std::string{"owner"});
                        }
                        return Async::Future<std::optional<std::string>>::resolved(std::string{"member"});
                    }
                    return Async::Future<std::optional<std::string>>::resolved(std::nullopt);
                });

        std::string observedRole;
        std::string observedEventRole;
        auto        adminOnlyScoped =
                CommandRegistry::command("signadmin", "Admin-only test command", "BotUtils")
                        .scopes(CommandScope::All)
                        .role(CommandRole::GroupAdmin)
                        .execute([&](CommandContext& ctx) {
                            observedRole      = ctx.origin().senderRole;
                            observedEventRole = ctx.origin().messageEvent ? ctx.origin().messageEvent->senderRole : "";
                            ctx.output().success("decoded");
                        })
                        .scoped();

        auto ownerOnlyScoped = CommandRegistry::command("signowner", "Owner-only test command", "BotUtils")
                                       .scopes(CommandScope::All)
                                       .role(CommandRole::GroupOwner)
                                       .execute([](CommandContext& ctx) { ctx.output().success("owner-ok"); })
                                       .scoped();

        Event::MessageEvent roleMsg = chatMsg;
        roleMsg.groupId             = 888;
        roleMsg.peerUid             = "888";
        roleMsg.peerUin             = 888;
        roleMsg.senderRole          = "member"; // Simulates QQNT group rawMsg.roleType == 0
        roleMsg.rawText             = "/signadmin";
        roleMsg.segments            = {Nt::ToSegment(Nt::TextSeg{.text = "/signadmin"})};

        // Real admin with stale "member" on incoming MessageEvent succeeds
        roleMsg.msgId     = "role_admin_1";
        roleMsg.senderUin = 20001;
        roleMsg.senderUid = "u_admin";
        auto adminChatRes = cmdRuntime->handleChatMessage(roleMsg, false).get();
        CHECK(adminChatRes.has_value() && adminChatRes->ok());
        CHECK(observedRole == "admin");
        CHECK(observedEventRole == "admin");

        // Admin cannot run GroupOwner command
        roleMsg.msgId        = "role_admin_owner_cmd";
        roleMsg.rawText      = "/signowner";
        roleMsg.segments     = {Nt::ToSegment(Nt::TextSeg{.text = "/signowner"})};
        auto adminOnOwnerRes = cmdRuntime->handleChatMessage(roleMsg, false).get();
        CHECK(adminOnOwnerRes.has_value() && adminOnOwnerRes->status == CommandStatus::PermissionDenied);

        // Real owner with stale "member" on incoming MessageEvent succeeds on both GroupAdmin and GroupOwner
        roleMsg.msgId     = "role_owner_1";
        roleMsg.senderUin = 20002;
        roleMsg.senderUid = "u_owner";
        auto ownerChatRes = cmdRuntime->handleChatMessage(roleMsg, false).get();
        CHECK(ownerChatRes.has_value() && ownerChatRes->ok());

        // Real regular member stays denied
        roleMsg.msgId      = "role_member_1";
        roleMsg.senderUin  = 20003;
        roleMsg.senderUid  = "u_member";
        roleMsg.rawText    = "/signadmin";
        roleMsg.segments   = {Nt::ToSegment(Nt::TextSeg{.text = "/signadmin"})};
        auto memberChatRes = cmdRuntime->handleChatMessage(roleMsg, false).get();
        CHECK(memberChatRes.has_value() && memberChatRes->status == CommandStatus::PermissionDenied);

        // /help from real admin with stale "member" sees /signadmin; real member does not
        Event::MessageEvent helpChatMsg = roleMsg;
        helpChatMsg.msgId               = "role_help_admin";
        helpChatMsg.senderUin           = 20001;
        helpChatMsg.senderUid           = "u_admin";
        helpChatMsg.rawText             = "/help signadmin";
        helpChatMsg.segments            = {Nt::ToSegment(Nt::TextSeg{.text = "/help signadmin"})};
        auto helpAdminChatRes           = cmdRuntime->handleChatMessage(helpChatMsg, false).get();
        CHECK(helpAdminChatRes.has_value() && helpAdminChatRes->ok());
        CHECK(helpAdminChatRes->plainText.contains("/signadmin"));

        helpChatMsg.msgId      = "role_help_member";
        helpChatMsg.senderUin  = 20003;
        helpChatMsg.senderUid  = "u_member";
        auto helpMemberChatRes = cmdRuntime->handleChatMessage(helpChatMsg, false).get();
        CHECK(helpMemberChatRes.has_value() && !helpMemberChatRes->plainText.contains("BotUtils:signadmin"));

        // Programmatic Group origin with empty senderRole invokes resolver; explicit "member" does not override
        auto progEmpty = CommandRegistry::execute("/signadmin", CommandOrigin::Group(888, 20001, "")).get();
        CHECK(progEmpty.has_value() && progEmpty->ok());
        const int callsBeforeExplicit = roleResolveCalls.load();
        auto progExplicit = CommandRegistry::execute("/signadmin", CommandOrigin::Group(888, 20001, "member")).get();
        CHECK(progExplicit.has_value() && progExplicit->status == CommandStatus::PermissionDenied);
        CHECK(roleResolveCalls.load() == callsBeforeExplicit);

        cmdRuntime->setGroupMemberRoleResolver({});

        auto sysPlugins = CommandRegistry::command("plugins", "Manage plugins", "CloverCore")
                                  .scopes(CommandScope::System)
                                  .role(CommandRole::System)
                                  .scoped();
        sysPlugins.handle()
                .subcommand("reload", "Reload plugin")
                .overload()
                .param<SoftEnum<"test:plugins">>("name")
                .flag("force", 'f', "Force reload")
                .execute([](CommandContext& ctx, const SoftEnum<"test:plugins">& name) {
                    ctx.output().success("reloaded {}", name.value);
                });
        (void) CommandRegistry::registerSoftEnum("test:plugins", {"AlphaBot", "BetaMod"}, "CloverCore");

        auto sysOk = CommandRegistry::execute("plugins reload AlphaBot", CommandOrigin::Console()).get();
        CHECK(sysOk.has_value() && sysOk->ok());
        CHECK(sysOk->plainText == "reloaded AlphaBot");

        auto sysGroup = CommandRegistry::execute("plugins reload AlphaBot", CommandOrigin::Group(100, 200)).get();
        CHECK(sysGroup.has_value() && sysGroup->status == CommandStatus::ScopeMismatch);

        auto helpConsole = CommandRegistry::execute("help", CommandOrigin::Console()).get();
        CHECK(helpConsole.has_value() && helpConsole->ok());
        CHECK(helpConsole->plainText.contains("  plugins - Manage plugins"));

        const auto a1 = CommandRegistry::analyzeLine("plug", 4u, CommandOrigin::Console());
        CHECK(a1.spans.size() == 1u && a1.spans[0].kind == CommandHighlightKind::InvalidCommand);
        CHECK(a1.ghostHint == "ins" && a1.ghostAcceptsOnRight);

        const auto a2 = CommandRegistry::analyzeLine("plugins ", 8u, CommandOrigin::Console());
        CHECK(a2.spans.size() == 1u && a2.spans[0].kind == CommandHighlightKind::ValidCommand);
        CHECK(a2.ghostHint == "<reload>" && !a2.ghostAcceptsOnRight);

        const auto a3 = CommandRegistry::analyzeLine("plugins reload --force AlphaBot", 31u, CommandOrigin::Console());
        CHECK(a3.spans.size() == 4u);
        CHECK(a3.spans[0].kind == CommandHighlightKind::ValidCommand);
        CHECK(a3.spans[1].kind == CommandHighlightKind::Subcommand);
        CHECK(a3.spans[2].kind == CommandHighlightKind::Flag);
        CHECK(a3.spans[3].kind == CommandHighlightKind::Enum);

        const auto a4 = CommandRegistry::analyzeLine("plugins reload \"unterminated", 28u, CommandOrigin::Console());
        CHECK(a4.spans.size() == 3u && a4.spans[2].kind == CommandHighlightKind::Error);

        const auto a5 =
                CommandRegistry::analyzeLine("/group mute @12345 10m", 22u, CommandOrigin::Group(100, 200, "admin"));
        CHECK(a5.spans.size() == 4u);
        CHECK(a5.spans[0].kind == CommandHighlightKind::ValidCommand);
        CHECK(a5.spans[1].kind == CommandHighlightKind::Subcommand);
        CHECK(a5.spans[2].kind == CommandHighlightKind::Mention);
        CHECK(a5.spans[3].kind == CommandHighlightKind::Duration);
        CHECK(!a5.ghostHint.empty() && !a5.ghostAcceptsOnRight);
    }

    CHECK(!CommandRegistry::find("appid").has_value());
    CHECK(!CommandRegistry::find("bang2").has_value());
    CHECK(!CommandRegistry::find("pingm").has_value());

    CHECK(mgr.destroy().has_value());
}

} // namespace

int main() {
    return CloverNT::Test::RunSuite("CloverCommandTests", [] {
        TestTokenizerAndBuiltins();
        RunCommandRuntimeSuite();
    });
}
