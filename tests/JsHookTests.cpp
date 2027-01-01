#include "TestHarness.hpp"

#include <CloverNT/API/Bridge.hpp>
#include <CloverNT/API/JsHook/JsHook.hpp>
#include <CloverNT/API/Plugin/PluginActivity.hpp>
#include <CloverNT/API/Plugin/PluginManager.hpp>
#include <CloverNT/Core/Bridge/NativeBridgeIpc.hpp>
#include <CloverNT/Core/Bridge/NativeBridgeV8Binding.hpp>
#include <CloverNT/Core/JsHook/BytecodeRewriter.hpp>
#include <CloverNT/Core/JsHook/FunctionTrampoline.hpp>
#include <CloverNT/Core/JsHook/IgnitionIr.hpp>
#include <CloverNT/Core/JsHook/IgnitionTable.hpp>
#include <CloverNT/Core/JsHook/JsHookV8Binding.hpp>
#include <CloverNT/Core/JsHook/ScriptCapture.hpp>
#include <CloverNT/Core/JsHook/V8AbiProbe.hpp>
#include <CloverNT/Core/JsHook/V8Deoptimizer.hpp>
#include <CloverNT/Core/Subsystems/BridgeRuntime.hpp>
#include <CloverNT/Core/Subsystems/EventRuntime.hpp>
#include <CloverNT/Core/Subsystems/JsHookRuntime.hpp>
#include <CloverNT/Core/Subsystems/SubsystemManager.hpp>
#include <CloverNT/Runtime/Kernel.h>

#include <libplatform/libplatform.h>

#include <algorithm>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#if !defined(CloverNT_SYSTEM_WINDOWS)
extern "C" {
__attribute__((weak)) CloverHook CloverHookInline(CloverAddress, void*, std::int32_t, void**) {
    return 0;
}
__attribute__((weak)) CloverHook CloverHookImport(const char*, const char*, const char*, void*, std::int32_t, void**) {
    return 0;
}
__attribute__((weak)) CloverBool CloverHookRemove(CloverHook) {
    return 0;
}
}
#endif

namespace CloverNT::Plugin {
auto PluginManager::currentPlugin() -> std::shared_ptr<Plugin> {
    return nullptr;
}
} // namespace CloverNT::Plugin

namespace {

struct EmbeddedV8 {
    std::unique_ptr<v8::Platform> platform;
    v8::ArrayBuffer::Allocator*   allocator{};
    v8::Isolate*                  isolate{};

    explicit EmbeddedV8(const bool stressFlushCode = false) {
        if (stressFlushCode) {
            v8::V8::SetFlagsFromString("--expose-gc --flush-bytecode --flush-baseline-code --stress-flush-code");
        } else {
            v8::V8::SetFlagsFromString("--expose-gc --flush-bytecode --flush-baseline-code");
        }
        platform = v8::platform::NewDefaultPlatform();
        v8::V8::InitializePlatform(platform.get());
        v8::V8::Initialize();

        v8::Isolate::CreateParams params{};
        allocator                     = v8::ArrayBuffer::Allocator::NewDefaultAllocator();
        params.array_buffer_allocator = allocator;
        isolate                       = v8::Isolate::New(params);
    }

    ~EmbeddedV8() {
        if (isolate != nullptr) {
            isolate->Dispose();
            isolate = nullptr;
        }
        delete allocator;
        allocator = nullptr;
        v8::V8::Dispose();
        v8::V8::DisposePlatform();
    }
};

void TestV8AbiProbeAndIgnitionTable(v8::Isolate* isolate) {
    using namespace CloverNT::Core::JsHook;

    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               context = v8::Context::New(isolate);
    const v8::Context::Scope contextScope(context);

    const auto abiRes = V8AbiProbe::calibrate(isolate, context);
    if (!abiRes) {
        std::cerr << "V8AbiProbe failed: " << abiRes.error().message << "\n";
    }
    CHECK(abiRes.has_value());
    const auto& abi = *abiRes;
    std::cout << "[INFO] " << abi.summary() << "\n";

    CHECK(abi.valid);
    CHECK(abi.jsFunctionSharedOffset >= 0);
    CHECK(abi.jsFunctionContextOffset >= 0);
    CHECK(abi.sfiTrustedFunctionDataOffset >= 0);
    CHECK(abi.sfiScriptOffset >= 0);
    CHECK(abi.scriptInfosOffset >= 0);
    CHECK(abi.bytecodeLengthOffset >= 0);
    CHECK(abi.bytecodeBytesOffset >= 0);
    CHECK(abi.bytecodeConstantPoolOffset >= 0);
    CHECK(abi.bytecodeHandlerTableOffset >= 0);
    CHECK(abi.sfiFlagsOffset >= 0);
    CHECK(abi.bytecodeFrameSizeOffset >= 0);
    CHECK(abi.bytecodeParameterSizeOffset >= 0);
    CHECK(abi.jsDispatchTableValid);
    CHECK(abi.sfiOuterScopeOrFeedbackMetadataOffset >= 0);
    CHECK(abi.sfiNameOrScopeInfoOffset >= 0);
    CHECK(abi.feedbackCellValueOffset >= 0);

    const auto ignRes = IgnitionTable::calibrate(isolate, context, abi);
    if (!ignRes) {
        std::cerr << "IgnitionTable failed: " << ignRes.error().message << "\n";
    }
    CHECK(ignRes.has_value());
    const auto& ign = *ignRes;
    std::cout << "[INFO] IgnitionTable: valid=" << ign.isValid() << ", completeSizeTable=" << ign.hasCompleteSizeTable()
              << ", calibratedSemantics=" << ign.calibratedSemanticCount()
              << ", hasMov=" << ign.opcodeByte(SemanticOpcode::Mov).has_value()
              << ", recvReg=" << ign.receiverRegister() << ", local0Reg=" << ign.firstLocalRegister()
              << ", closureReg=" << ign.closureRegister() << "\n";

    CHECK(ign.isValid());
    CHECK(ign.calibratedSemanticCount() >= 45);
    CHECK(ign.hasCompleteSizeTable());
    CHECK(ign.opcodeByte(SemanticOpcode::Mov).has_value());

    auto compileAsPureJsc = [&](const char* jsSrc, const char* scriptName) -> v8::Local<v8::UnboundScript> {
        std::vector<std::uint8_t> cachedBytes;
        int                       srcLen = 0;
        {
            v8::Local<v8::String> src = v8::String::NewFromUtf8(isolate, jsSrc).ToLocalChecked();
            srcLen                    = src->Length();
            v8::ScriptOrigin           origin(v8::String::NewFromUtf8(isolate, scriptName).ToLocalChecked());
            v8::ScriptCompiler::Source compilerSrc(src, origin);
            auto                       unbound =
                    v8::ScriptCompiler::CompileUnboundScript(isolate, &compilerSrc, v8::ScriptCompiler::kEagerCompile)
                            .ToLocalChecked();
            std::unique_ptr<v8::ScriptCompiler::CachedData> cd(v8::ScriptCompiler::CreateCodeCache(unbound));
            CHECK(cd != nullptr && cd->length > 0);
            cachedBytes.assign(cd->data, cd->data + cd->length);
        }

        std::string dummySource(static_cast<std::size_t>(srcLen), ' ');
        auto*       cdCopy = new std::uint8_t[cachedBytes.size()];
        std::memcpy(cdCopy, cachedBytes.data(), cachedBytes.size());
        auto* cachedData = new v8::ScriptCompiler::CachedData(
                cdCopy, static_cast<int>(cachedBytes.size()), v8::ScriptCompiler::CachedData::BufferOwned);

        v8::ScriptOrigin           jscOrigin(v8::String::NewFromUtf8(isolate, scriptName).ToLocalChecked());
        v8::ScriptCompiler::Source jscSrc(
                v8::String::NewFromUtf8(isolate, dummySource.data(), v8::NewStringType::kNormal, srcLen)
                        .ToLocalChecked(),
                jscOrigin,
                cachedData);
        auto unboundJsc =
                v8::ScriptCompiler::CompileUnboundScript(isolate, &jscSrc, v8::ScriptCompiler::kConsumeCodeCache)
                        .ToLocalChecked();
        CHECK(!cachedData->rejected);
        return unboundJsc;
    };

    constexpr const char* kBundleV1 = R"JS(
(function() {
    function decoyFn(a, b) {
        return a.otherCall(b.x);
    }
    function hiddenHelper(peer, msg) {
        if (!msg || msg.sendType === 2) {
            return { blocked: true, reason: "self_msg", id: peer.uid };
        }
        return peer.sendMsg(msg.msgId, msg.elements);
    }
    return { decoyFn, hiddenHelper };
})()
)JS";

    constexpr const char* kBundleV2 = R"JS(
(function() {
    const _w0 = 999;
    function _m99(x, y) {
        const z = x.uid;
        return z ? y.foo() : null;
    }
    function _m42(_p, _m) {
        const _tmp = _w0 + 1;
        if (!_m || _m.sendType === 2) {
            const _res = { blocked: true, reason: "self_msg", id: _p.uid };
            return _tmp > 0 ? _res : null;
        }
        const _id = _m.msgId;
        const _el = _m.elements;
        return _p.sendMsg(_id, _el);
    }
    return { _m99, _m42 };
})()
)JS";

    auto unboundV1 = compileAsPureJsc(kBundleV1, "qqnt_v1.jsc");
    auto unboundV2 = compileAsPureJsc(kBundleV2, "qqnt_v2.jsc");

    auto bagV1 = unboundV1->BindToCurrentContext()->Run(context).ToLocalChecked().As<v8::Object>();
    auto bagV2 = unboundV2->BindToCurrentContext()->Run(context).ToLocalChecked().As<v8::Object>();

    auto fnV1 = bagV1->Get(context, v8::String::NewFromUtf8Literal(isolate, "hiddenHelper"))
                        .ToLocalChecked()
                        .As<v8::Function>();
    auto fnV2 =
            bagV2->Get(context, v8::String::NewFromUtf8Literal(isolate, "_m42")).ToLocalChecked().As<v8::Function>();

    const auto sfiV1 = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(fnV1));
    const auto sfiV2 = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(fnV2));
    CHECK(sfiV1 != 0 && sfiV2 != 0 && sfiV1 != sfiV2);

    const auto irV1Res = IgnitionIrLifter::lift(isolate, abi, ign, sfiV1);
    if (!irV1Res) {
        std::cerr << "IR lift V1 failed: " << irV1Res.error().message << "\n";
    }
    CHECK(irV1Res.has_value());
    const auto& irV1 = *irV1Res;
    std::cout << "[INFO] Lifted V1 .jsc IR:\n" << IgnitionIrLifter::formatText(irV1);

    CHECK(std::ranges::find(irV1.strings, "self_msg") != irV1.strings.end());
    CHECK(std::ranges::find(irV1.propReads, "sendType") != irV1.propReads.end());
    CHECK(std::ranges::find(irV1.propReads, "msgId") != irV1.propReads.end());
    CHECK(std::ranges::find(irV1.calls, "sendMsg") != irV1.calls.end());
    CHECK(!irV1.objectShapes.empty());

    ScriptCapture capture;
    capture.attachIsolate(isolate, &abi, {});
    CloverNT::Core::JsHook::ScriptCapture::trackUnboundScript(isolate, unboundV1);
    CloverNT::Core::JsHook::ScriptCapture::trackUnboundScript(isolate, unboundV2);

    const auto allSfis = CloverNT::Core::JsHook::ScriptCapture::collectAllSfis(isolate, abi);
    CHECK(allSfis.size() >= 6);
    std::vector<FunctionIr> corpus;
    for (const auto sfi: allSfis) {
        if (auto r = IgnitionIrLifter::lift(isolate, abi, ign, sfi)) {
            corpus.push_back(std::move(*r));
        }
    }
    CHECK(corpus.size() >= 4);

    TargetQuery antiRebundleQuery{};
    antiRebundleQuery.arity           = 2;
    antiRebundleQuery.hasStrings      = {"self_msg"};
    antiRebundleQuery.readsProps      = {"sendType", "msgId", "elements"};
    antiRebundleQuery.callsMethods    = {"sendMsg"};
    antiRebundleQuery.hasObjectShapes = {{"blocked", "reason", "id"}};
    antiRebundleQuery.irPattern       = {
            IrPatternStep{.kind = IrKind::GetProperty, .strArg = "sendType"},
            IrPatternStep::Wildcard(0, 6),
            IrPatternStep{.kind = IrKind::TestStrictEq},
            IrPatternStep::Wildcard(0, 20),
            IrPatternStep{.kind = IrKind::CallMethod, .strArg = "sendMsg", .arity = 2},
    };

    std::size_t matchCount = 0;
    bool        matchedV1  = false;
    bool        matchedV2  = false;
    for (const auto& fn: corpus) {
        if (SemanticMatcher::matchesQuery(fn, antiRebundleQuery, corpus)) {
            ++matchCount;
            if (fn.sfi == sfiV1)
                matchedV1 = true;
            if (fn.sfi == sfiV2)
                matchedV2 = true;
        }
    }
    CHECK(matchedV1);
    CHECK(matchedV2);
    CHECK(matchCount == 2);

    std::vector<FunctionIr> v1Corpus;
    for (const auto sfi: ScriptCapture::collectSfisFromScript(abi, abi.readSfiScript(sfiV1))) {
        if (auto r = IgnitionIrLifter::lift(isolate, abi, ign, sfi)) {
            v1Corpus.push_back(std::move(*r));
        }
    }
    const auto  suggested = SemanticMatcher::suggestUniqueSignature(irV1, v1Corpus);
    std::size_t v1Hits    = 0;
    for (const auto& fn: v1Corpus) {
        if (SemanticMatcher::matchesQuery(fn, suggested, v1Corpus)) {
            ++v1Hits;
        }
    }
    CHECK(v1Hits == 1);

    const auto irV2Res = IgnitionIrLifter::lift(isolate, abi, ign, sfiV2);
    CHECK(irV2Res.has_value());
    CHECK(SemanticMatcher::matchesQuery(*irV2Res, suggested));
    std::cout << "[INFO] Anti-rebundling semantic matching & unique signature generation PASSED!\n";
    CloverNT::Core::JsHook::ScriptCapture::detachIsolate(isolate);

    {
        ScriptCapture liveCapture;
        std::size_t   capturedCount    = 0;
        bool          sawPreExecTarget = false;
        liveCapture.attachIsolate(
                isolate,
                &abi,
                [&](v8::Isolate* iso, const v8::internal::Address scriptAddr, const v8::Local<v8::Context>) {
                    ++capturedCount;
                    const auto name = abi.readScriptName(iso, scriptAddr);
                    if (name == "preexec_live.jsc") {
                        for (const auto sfi: ScriptCapture::collectSfisFromScript(abi, scriptAddr)) {
                            if (const auto ir = IgnitionIrLifter::lift(iso, abi, ign, sfi)) {
                                if (std::ranges::find(ir->strings, "pre_exec_magic_token") != ir->strings.end()) {
                                    sawPreExecTarget = true;
                                }
                            }
                        }
                    }
                });
        const auto hookRes = liveCapture.installCompilerHooks();
        if (!hookRes) {
            std::cerr << "installCompilerHooks failed: " << hookRes.error().message << "\n";
        }
        CHECK(hookRes.has_value());

        constexpr const char* kPreExecSrc    = R"JS(
(function() {
    function innerSecret(x) {
        return x === "pre_exec_magic_token" ? 777 : 0;
    }
    return innerSecret;
})()
)JS";
        auto                  preExecUnbound = compileAsPureJsc(kPreExecSrc, "preexec_live.jsc");
        CHECK(!preExecUnbound.IsEmpty());
        CHECK(capturedCount >= 1);
        CHECK(sawPreExecTarget);
        std::cout << "[INFO] Live ScriptCapture intercepted pure .jsc BEFORE execution! (capturedCount="
                  << capturedCount << ")\n";
        liveCapture.uninstallCompilerHooks();
        CloverNT::Core::JsHook::ScriptCapture::detachIsolate(isolate);
    }
}

void TestFunctionTrampolineAndDeopt(v8::Isolate* isolate) {
    using namespace CloverNT::Core::JsHook;

    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               context = v8::Context::New(isolate);
    const v8::Context::Scope contextScope(context);

    const auto abiRes = V8AbiProbe::calibrate(isolate, context);
    CHECK(abiRes.has_value());
    const auto& abi = *abiRes;

    const auto ignRes = IgnitionTable::calibrate(isolate, context, abi);
    CHECK(ignRes.has_value());
    const auto& ign = *ignRes;

    V8Deoptimizer deoptimizer;
    deoptimizer.attach(isolate, &abi);

    FunctionTrampolineManager trampolineManager;
    const auto                initRes = trampolineManager.initialize(isolate, context, &abi, &deoptimizer, &ign);
    if (!initRes) {
        std::cerr << "FunctionTrampolineManager::initialize failed: " << initRes.error().message << "\n";
    }
    CHECK(initRes.has_value());

    auto evalJs = [&](const char* code) -> v8::Local<v8::Value> {
        v8::TryCatch tc(isolate);
        auto         src = v8::String::NewFromUtf8(isolate, code).ToLocalChecked();
        auto         sc  = v8::Script::Compile(context, src).ToLocalChecked();
        auto         val = sc->Run(context);
        if (val.IsEmpty()) {
            v8::String::Utf8Value err(isolate, tc.Exception());
            std::cerr << "JS eval error: " << (*err ? *err : "<unknown>") << "\n";
            CHECK(false);
        }
        return val.ToLocalChecked();
    };

    auto closureBag = evalJs(R"JS(
(function() {
    function makeCounter(init) {
        let count = init;
        return function inc(delta) {
            count += delta;
            return count;
        };
    }
    const c1 = makeCounter(10);
    const c2 = makeCounter(100);
    return { c1, c2 };
})()
)JS")
                              .As<v8::Object>();

    auto c1 =
            closureBag->Get(context, v8::String::NewFromUtf8Literal(isolate, "c1")).ToLocalChecked().As<v8::Function>();
    auto c2 =
            closureBag->Get(context, v8::String::NewFromUtf8Literal(isolate, "c2")).ToLocalChecked().As<v8::Function>();

    {
        v8::Local<v8::Value> arg = v8::Integer::New(isolate, 1);
        CHECK(c1->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked()->Int32Value(context).FromJust() ==
              11);
        CHECK(c2->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked()->Int32Value(context).FromJust() ==
              101);
    }

    const auto sfiInc = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(c1));
    CHECK(sfiInc == abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(c2)));

    auto hClosure = trampolineManager.addDetour(
            context,
            sfiInc,
            DetourSpec{
                    .owner        = "plugin.closure",
                    .priority     = 10,
                    .nativeDetour = [](const NativeCallContext& ctx) -> v8::MaybeLocal<v8::Value> {
                        const int delta = ctx.args.empty() ? 0 : ctx.args[0]->Int32Value(ctx.context).FromMaybe(0);
                        std::vector<v8::Local<v8::Value>> modArgs = {v8::Integer::New(ctx.isolate, delta * 2)};
                        return ctx.callOriginal(modArgs);
                    },
            },
            c1);
    if (!hClosure) {
        std::cerr << "addDetour(closure) failed: " << hClosure.error().message << "\n";
    }
    CHECK(hClosure.has_value());

    {
        v8::Local<v8::Value> arg = v8::Integer::New(isolate, 5);
        CHECK(c1->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked()->Int32Value(context).FromJust() ==
              21);
        CHECK(c2->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked()->Int32Value(context).FromJust() ==
              111);
        CHECK(c1->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked()->Int32Value(context).FromJust() ==
              31);
    }

    CHECK(trampolineManager.disableDetour(context, *hClosure).has_value());
    {
        v8::Local<v8::Value> arg = v8::Integer::New(isolate, 5);
        CHECK(c1->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked()->Int32Value(context).FromJust() ==
              36);
    }
    CHECK(trampolineManager.enableDetour(context, *hClosure).has_value());
    {
        v8::Local<v8::Value> arg = v8::Integer::New(isolate, 5);
        CHECK(c1->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked()->Int32Value(context).FromJust() ==
              46);
    }
    CHECK(trampolineManager.removeDetour(context, *hClosure).has_value());
    {
        v8::Local<v8::Value> arg = v8::Integer::New(isolate, 5);
        CHECK(c1->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked()->Int32Value(context).FromJust() ==
              51);
    }
    std::cout << "[INFO] Closure outer-let capture + hot enable/disable/remove PASSED!\n";

    auto kindBag = evalJs(R"JS(
(function() {
    const obj = {
        base: 50,
        add(x) { return this.base + x; }
    };
    function Box(w, h) {
        this.w = w;
        this.h = h;
        this.sawNewTarget = (new.target === Box);
    }
    const secret = 7;
    const arrow = (x) => x + secret;
    async function asyncMul(x) {
        return (await Promise.resolve(x)) * 3;
    }
    function* genSeq(start) {
        yield start;
        yield start + 1;
    }
    // Warm once so all have BytecodeArrays
    obj.add(1);
    new Box(1, 2);
    arrow(1);
    asyncMul(2);
    genSeq(1).next();
    return { obj, Box, arrow, asyncMul, genSeq };
})()
)JS")
                           .As<v8::Object>();

    auto obj = kindBag->Get(context, v8::String::NewFromUtf8Literal(isolate, "obj")).ToLocalChecked().As<v8::Object>();
    auto addFn = obj->Get(context, v8::String::NewFromUtf8Literal(isolate, "add")).ToLocalChecked().As<v8::Function>();
    auto boxFn =
            kindBag->Get(context, v8::String::NewFromUtf8Literal(isolate, "Box")).ToLocalChecked().As<v8::Function>();
    auto arrowFn =
            kindBag->Get(context, v8::String::NewFromUtf8Literal(isolate, "arrow")).ToLocalChecked().As<v8::Function>();
    auto asyncFn = kindBag->Get(context, v8::String::NewFromUtf8Literal(isolate, "asyncMul"))
                           .ToLocalChecked()
                           .As<v8::Function>();
    auto genFn   = kindBag->Get(context, v8::String::NewFromUtf8Literal(isolate, "genSeq"))
                           .ToLocalChecked()
                           .As<v8::Function>();

    const auto sfiAdd     = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(addFn));
    auto       jsDetourFn = evalJs("(function(orig, x) { return orig(x + 1) * 10; })").As<v8::Function>();
    auto       hAddHigh   = trampolineManager.addDetour(
            context,
            sfiAdd,
            DetourSpec{
                    .owner        = "plugin.a",
                    .priority     = 100,
                    .nativeDetour = [](const NativeCallContext& ctx) -> v8::MaybeLocal<v8::Value> {
                        auto                 r = ctx.callOriginal();
                        v8::Local<v8::Value> rv;
                        if (!r.ToLocal(&rv))
                            return {};
                        return v8::Integer::New(ctx.isolate, rv->Int32Value(ctx.context).FromJust() + 5);
                    },
            },
            addFn);
    auto hAddMid = trampolineManager.addDetour(context,
                                               sfiAdd,
                                               DetourSpec{
                                                       .owner    = "plugin.js",
                                                       .priority = 50,
                                                       .jsDetour = jsDetourFn,
                                               },
                                               addFn);
    CHECK(hAddHigh.has_value() && hAddMid.has_value());
    {
        v8::Local<v8::Value> arg = v8::Integer::New(isolate, 3);
        const int            res = addFn->Call(context, obj, 1, &arg).ToLocalChecked()->Int32Value(context).FromJust();
        CHECK(res == 545);
    }
    trampolineManager.removeAllForOwner(context, "plugin.js");
    {
        v8::Local<v8::Value> arg = v8::Integer::New(isolate, 3);
        const int            res = addFn->Call(context, obj, 1, &arg).ToLocalChecked()->Int32Value(context).FromJust();
        CHECK(res == 58);
    }

    const auto sfiBox = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(boxFn));
    auto       hBox   = trampolineManager.addDetour(
            context,
            sfiBox,
            DetourSpec{
                    .owner        = "plugin.ctor",
                    .nativeDetour = [](const NativeCallContext& ctx) -> v8::MaybeLocal<v8::Value> {
                        CHECK(ctx.isConstruct());
                        std::vector<v8::Local<v8::Value>> args = {
                                v8::Integer::New(ctx.isolate, ctx.args[0]->Int32Value(ctx.context).FromJust() + 10),
                                ctx.args[1],
                        };
                        return ctx.callOriginal(args);
                    },
            },
            boxFn);
    CHECK(hBox.has_value());
    {
        v8::Local<v8::Value> ctorArgs[2] = {v8::Integer::New(isolate, 4), v8::Integer::New(isolate, 9)};
        auto                 inst        = boxFn->NewInstance(context, 2, ctorArgs).ToLocalChecked();
        CHECK(inst->Get(context, v8::String::NewFromUtf8Literal(isolate, "w"))
                      .ToLocalChecked()
                      ->Int32Value(context)
                      .FromJust() == 14);
        CHECK(inst->Get(context, v8::String::NewFromUtf8Literal(isolate, "h"))
                      .ToLocalChecked()
                      ->Int32Value(context)
                      .FromJust() == 9);
        CHECK(inst->Get(context, v8::String::NewFromUtf8Literal(isolate, "sawNewTarget"))
                      .ToLocalChecked()
                      ->BooleanValue(isolate));
        CHECK(inst->InstanceOf(context, boxFn).FromJust());
    }

    const auto sfiArrow = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(arrowFn));
    auto       hArrow   = trampolineManager.addDetour(
            context,
            sfiArrow,
            DetourSpec{
                    .owner        = "plugin.arrow",
                    .nativeDetour = [](const NativeCallContext& ctx) -> v8::MaybeLocal<v8::Value> {
                        auto r = ctx.callOriginal().ToLocalChecked();
                        return v8::Integer::New(ctx.isolate, r->Int32Value(ctx.context).FromJust() * 2);
                    },
            },
            arrowFn);
    CHECK(hArrow.has_value());
    {
        v8::Local<v8::Value> arg = v8::Integer::New(isolate, 5);
        CHECK(arrowFn->Call(context, v8::Undefined(isolate), 1, &arg)
                      .ToLocalChecked()
                      ->Int32Value(context)
                      .FromJust() == 24);
    }

    const auto sfiAsync = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(asyncFn));
    auto       hAsync   = trampolineManager.addDetour(
            context,
            sfiAsync,
            DetourSpec{
                    .owner        = "plugin.async",
                    .nativeDetour = [](const NativeCallContext& ctx) -> v8::MaybeLocal<v8::Value> {
                        std::vector<v8::Local<v8::Value>> args = {
                                v8::Integer::New(ctx.isolate, ctx.args[0]->Int32Value(ctx.context).FromJust() + 100),
                        };
                        return ctx.callOriginal(args);
                    },
            },
            asyncFn);
    CHECK(hAsync.has_value());
    {
        v8::Local<v8::Value> arg     = v8::Integer::New(isolate, 4);
        auto                 promVal = asyncFn->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked();
        CHECK(promVal->IsPromise());
        isolate->PerformMicrotaskCheckpoint();
        auto prom = promVal.As<v8::Promise>();
        CHECK(prom->State() == v8::Promise::kFulfilled);
        CHECK(prom->Result()->Int32Value(context).FromJust() == 312);
    }

    const auto sfiGen = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(genFn));
    auto       hGen   = trampolineManager.addDetour(
            context,
            sfiGen,
            DetourSpec{
                    .owner        = "plugin.gen",
                    .nativeDetour = [](const NativeCallContext& ctx) -> v8::MaybeLocal<v8::Value> {
                        std::vector<v8::Local<v8::Value>> args = {
                                v8::Integer::New(ctx.isolate, ctx.args[0]->Int32Value(ctx.context).FromJust() + 50),
                        };
                        return ctx.callOriginal(args);
                    },
            },
            genFn);
    CHECK(hGen.has_value());
    {
        v8::Local<v8::Value> arg = v8::Integer::New(isolate, 10);
        auto genObj = genFn->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked().As<v8::Object>();
        auto nextFn = genObj->Get(context, v8::String::NewFromUtf8Literal(isolate, "next"))
                              .ToLocalChecked()
                              .As<v8::Function>();
        auto r1     = nextFn->Call(context, genObj, 0, nullptr).ToLocalChecked().As<v8::Object>();
        auto r2     = nextFn->Call(context, genObj, 0, nullptr).ToLocalChecked().As<v8::Object>();
        CHECK(r1->Get(context, v8::String::NewFromUtf8Literal(isolate, "value"))
                      .ToLocalChecked()
                      ->Int32Value(context)
                      .FromJust() == 60);
        CHECK(r2->Get(context, v8::String::NewFromUtf8Literal(isolate, "value"))
                      .ToLocalChecked()
                      ->Int32Value(context)
                      .FromJust() == 61);
    }
    std::cout << "[INFO] Method `this`, mixed C++/JS priority chain, `new` ctor, arrow, async, generator PASSED!\n";

    auto jitBag = evalJs(R"JS(
(function() {
    function hotCallee(x) {
        return x * 2 + 1;
    }
    function hotCaller(n) {
        let acc = 0;
        for (let i = 0; i < n; ++i) {
            acc += hotCallee(i & 15);
        }
        return acc;
    }
    // Tier up BOTH hotCallee AND hotCaller (inlining hotCallee inside hotCaller!) to TurboFan/Maglev!
    for (let k = 0; k < 2000; ++k) {
        hotCaller(100);
    }
    return { hotCallee, hotCaller };
})()
)JS")
                          .As<v8::Object>();

    auto hotCallee = jitBag->Get(context, v8::String::NewFromUtf8Literal(isolate, "hotCallee"))
                             .ToLocalChecked()
                             .As<v8::Function>();
    auto hotCaller = jitBag->Get(context, v8::String::NewFromUtf8Literal(isolate, "hotCaller"))
                             .ToLocalChecked()
                             .As<v8::Function>();
    {
        v8::Local<v8::Value> n = v8::Integer::New(isolate, 4);
        CHECK(hotCaller->Call(context, v8::Undefined(isolate), 1, &n)
                      .ToLocalChecked()
                      ->Int32Value(context)
                      .FromJust() == 16);
    }

    const auto sfiHot = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(hotCallee));
    auto       hHot   = trampolineManager.addDetour(
            context,
            sfiHot,
            DetourSpec{
                    .owner        = "plugin.hot",
                    .nativeDetour = [](const NativeCallContext& ctx) -> v8::MaybeLocal<v8::Value> {
                        auto r = ctx.callOriginal().ToLocalChecked();
                        return v8::Integer::New(ctx.isolate, r->Int32Value(ctx.context).FromJust() + 100);
                    },
            },
            {},
            true);
    CHECK(hHot.has_value());
    CHECK(trampolineManager.reusesOriginalFeedbackMetadata(sfiHot));

    {
        v8::Local<v8::Value> n   = v8::Integer::New(isolate, 4);
        const int            res = hotCaller->Call(context, v8::Undefined(isolate), 1, &n)
                                           .ToLocalChecked()
                                           ->Int32Value(context)
                                           .FromJust();
        CHECK(res == 416);
    }

    for (int gcRound = 0; gcRound < 5; ++gcRound) {
        isolate->LowMemoryNotification();
    }
    {
        v8::Local<v8::Value> n = v8::Integer::New(isolate, 4);
        CHECK(hotCaller->Call(context, v8::Undefined(isolate), 1, &n)
                      .ToLocalChecked()
                      ->Int32Value(context)
                      .FromJust() == 416);
    }

    CHECK(trampolineManager.removeDetour(context, *hHot).has_value());
    {
        v8::Local<v8::Value> n = v8::Integer::New(isolate, 4);
        CHECK(hotCaller->Call(context, v8::Undefined(isolate), 1, &n)
                      .ToLocalChecked()
                      ->Int32Value(context)
                      .FromJust() == 16);
    }
    std::cout << "[INFO] Hot-hook on 200k-iter TurboFan/Maglev inlined caller + 5x Full Mark-Compact GC PASSED!\n";

    auto reuseBag = evalJs(R"JS(
(function() {
    const store = { helper(v) { return v + 3; } };
    function coldCallTarget(x) {
        return store.helper(x * 2);
    }
    // Invoke 12 times so Ignition allocates a real FeedbackVector!
    for (let i = 0; i < 12; ++i) {
        coldCallTarget(i);
    }

    function zeroCallTarget(x) {
        return store.helper(x + 1);
    }
    // Invoke once so it has BytecodeArray but is STILL pure Ignition (not Sparkplug/JIT)!
    zeroCallTarget(1);

    function hotHelper(v) { return v + 1; }
    function hotCallCallee(x) { return hotHelper(x * 2); }
    function hotCallCaller(n) {
        let acc = 0;
        for (let i = 0; i < n; ++i) {
            acc += hotCallCallee(i & 15);
        }
        return acc;
    }
    for (let k = 0; k < 2000; ++k) {
        hotCallCaller(100);
    }
    return { coldCallTarget, zeroCallTarget, hotCallCallee, hotCallCaller };
})()
)JS")
                            .As<v8::Object>();

    auto coldCallTarget = reuseBag->Get(context, v8::String::NewFromUtf8Literal(isolate, "coldCallTarget"))
                                  .ToLocalChecked()
                                  .As<v8::Function>();
    auto zeroCallTarget = reuseBag->Get(context, v8::String::NewFromUtf8Literal(isolate, "zeroCallTarget"))
                                  .ToLocalChecked()
                                  .As<v8::Function>();
    auto hotCallCallee  = reuseBag->Get(context, v8::String::NewFromUtf8Literal(isolate, "hotCallCallee"))
                                  .ToLocalChecked()
                                  .As<v8::Function>();
    auto hotCallCaller  = reuseBag->Get(context, v8::String::NewFromUtf8Literal(isolate, "hotCallCaller"))
                                  .ToLocalChecked()
                                  .As<v8::Function>();

    const auto sfiZeroCall = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(zeroCallTarget));

    CHECK(trampolineManager.needsHeapDeoptForFunction(sfiZeroCall));

    const auto sfiColdCall    = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(coldCallTarget));
    const auto fmColdBefore   = abi.readSfiFeedbackMetadata(sfiColdCall);
    const bool coldNeedsDeopt = trampolineManager.needsHeapDeoptForFunction(sfiColdCall);
    auto       jsDetourVal    = evalJs("(function(orig, x) { return orig(x) + 10; })").As<v8::Function>();
    auto       hColdCall      = trampolineManager.addDetour(context,
                                                            sfiColdCall,
                                                            DetourSpec{
                                                                    .owner    = "plugin.reuse.cold",
                                                                    .jsDetour = jsDetourVal,
                                                            },
                                                            {},
                                                            true);
    CHECK(hColdCall.has_value());
    CHECK(trampolineManager.reusesOriginalFeedbackMetadata(sfiColdCall));
    CHECK(abi.readSfiFeedbackMetadata(sfiColdCall) == fmColdBefore);
    {
        for (int i = 0; i < 100000; ++i) {
            v8::Local<v8::Value> arg = v8::Integer::New(isolate, i & 7);
            const int            got = coldCallTarget->Call(context, v8::Undefined(isolate), 1, &arg)
                                               .ToLocalChecked()
                                               ->Int32Value(context)
                                               .FromJust();
            if (got != ((i & 7) * 2 + 3 + 10)) {
                CHECK(false);
            }
        }
    }
    CHECK(trampolineManager.removeDetour(context, *hColdCall).has_value());
    {
        v8::Local<v8::Value> arg = v8::Integer::New(isolate, 5);
        CHECK(coldCallTarget->Call(context, v8::Undefined(isolate), 1, &arg)
                      .ToLocalChecked()
                      ->Int32Value(context)
                      .FromJust() == 13);
    }

    const auto sfiHotCall  = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(hotCallCallee));
    const bool hotBaseline = abi.isSfiCompiledToBaselineOrJit(sfiHotCall);
    const bool hotFnJit    = abi.isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(hotCallCallee));
    std::cout << "[INFO] ReuseCallSlot check: coldNeedsDeopt=" << coldNeedsDeopt
              << ", hotCallCallee(sfiBaseline=" << hotBaseline << ", fnJit=" << hotFnJit << ")\n";
    auto hHotCall = trampolineManager.addDetour(
            context,
            sfiHotCall,
            DetourSpec{
                    .owner        = "plugin.reuse.hot",
                    .nativeDetour = [](const NativeCallContext& ctx) -> v8::MaybeLocal<v8::Value> {
                        auto r = ctx.callOriginal().ToLocalChecked();
                        return v8::Integer::New(ctx.isolate, r->Int32Value(ctx.context).FromJust() + 100);
                    },
            },
            {},
            true);
    CHECK(hHotCall.has_value());
    CHECK(trampolineManager.reusesOriginalFeedbackMetadata(
            abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(hotCallCallee))));
    {
        v8::Local<v8::Value> n   = v8::Integer::New(isolate, 4);
        const int            res = hotCallCaller->Call(context, v8::Undefined(isolate), 1, &n)
                                           .ToLocalChecked()
                                           ->Int32Value(context)
                                           .FromJust();
        CHECK(res == 416);
    }
    CHECK(trampolineManager.removeDetour(context, *hHotCall).has_value());
    std::cout << "[INFO] ReuseCallSlot (immutable feedback metadata + 100k JIT tier-up + 200k inlined hot-deopt) "
                 "PASSED!\n";

    trampolineManager.shutdown();
    deoptimizer.detach();
}

void TestBytecodeRewriterTierM1AndM2(v8::Isolate* isolate) {
    using namespace CloverNT::Core::JsHook;

    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               context = v8::Context::New(isolate);
    const v8::Context::Scope contextScope(context);

    const auto abiRes = V8AbiProbe::calibrate(isolate, context);
    CHECK(abiRes.has_value());
    const auto& abi = *abiRes;

    const auto ignRes = IgnitionTable::calibrate(isolate, context, abi);
    CHECK(ignRes.has_value());
    const auto& ign = *ignRes;

    V8Deoptimizer deoptimizer;
    deoptimizer.attach(isolate, &abi);

    FunctionTrampolineManager trampolineManager;
    CHECK(trampolineManager.initialize(isolate, context, &abi, &deoptimizer, &ign).has_value());

    BytecodeRewriter rewriter;
    const auto       rwInit = rewriter.initialize(isolate, context, &abi, &ign, &deoptimizer, &trampolineManager);
    if (!rwInit) {
        std::cerr << "BytecodeRewriter::initialize failed: " << rwInit.error().message << "\n";
    }
    CHECK(rwInit.has_value());

    auto compilePureJscValue = [&](const char* jsSrc, const char* name) -> v8::Local<v8::Value> {
        std::vector<std::uint8_t> cachedBytes;
        int                       srcLen = 0;
        {
            auto src = v8::String::NewFromUtf8(isolate, jsSrc).ToLocalChecked();
            srcLen   = src->Length();
            v8::ScriptOrigin           origin(v8::String::NewFromUtf8(isolate, name).ToLocalChecked());
            v8::ScriptCompiler::Source csrc(src, origin);
            auto ub = v8::ScriptCompiler::CompileUnboundScript(isolate, &csrc, v8::ScriptCompiler::kEagerCompile)
                              .ToLocalChecked();
            std::unique_ptr<v8::ScriptCompiler::CachedData> cd(v8::ScriptCompiler::CreateCodeCache(ub));
            cachedBytes.assign(cd->data, cd->data + cd->length);
        }
        std::string dummy(static_cast<std::size_t>(srcLen), ' ');
        auto*       copy = new std::uint8_t[cachedBytes.size()];
        std::memcpy(copy, cachedBytes.data(), cachedBytes.size());
        auto* cd = new v8::ScriptCompiler::CachedData(
                copy, static_cast<int>(cachedBytes.size()), v8::ScriptCompiler::CachedData::BufferOwned);
        v8::ScriptOrigin           origin(v8::String::NewFromUtf8(isolate, name).ToLocalChecked());
        v8::ScriptCompiler::Source jscSrc(
                v8::String::NewFromUtf8(isolate, dummy.data(), v8::NewStringType::kNormal, srcLen).ToLocalChecked(),
                origin,
                cd);
        auto ub = v8::ScriptCompiler::CompileUnboundScript(isolate, &jscSrc, v8::ScriptCompiler::kConsumeCodeCache)
                          .ToLocalChecked();
        CHECK(!cd->rejected);
        return ub->BindToCurrentContext()->Run(context).ToLocalChecked();
    };

    auto evalJs = [&](const char* code) -> v8::Local<v8::Value> {
        auto src = v8::String::NewFromUtf8(isolate, code).ToLocalChecked();
        return v8::Script::Compile(context, src).ToLocalChecked()->Run(context).ToLocalChecked();
    };

    auto m1Bag = compilePureJscValue(R"JS(
(function() {
    function getTier() { return "FREE_TIER"; }
    function getLimit(x) { return x + 10; }
    function checkLicense(valid) {
        if (valid) {
            return "ALLOWED";
        }
        return "DENIED";
    }
    function isPremium() { return false; }
    getTier(); getLimit(1); checkLicense(true); isPremium();
    return { getTier, getLimit, checkLicense, isPremium };
})()
)JS",
                                     "tier_m1.jsc")
                         .As<v8::Object>();

    auto getTier =
            m1Bag->Get(context, v8::String::NewFromUtf8Literal(isolate, "getTier")).ToLocalChecked().As<v8::Function>();
    auto getLimit     = m1Bag->Get(context, v8::String::NewFromUtf8Literal(isolate, "getLimit"))
                                .ToLocalChecked()
                                .As<v8::Function>();
    auto checkLicense = m1Bag->Get(context, v8::String::NewFromUtf8Literal(isolate, "checkLicense"))
                                .ToLocalChecked()
                                .As<v8::Function>();
    auto isPremium    = m1Bag->Get(context, v8::String::NewFromUtf8Literal(isolate, "isPremium"))
                                .ToLocalChecked()
                                .As<v8::Function>();

    const auto sfiTier = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(getTier));
    auto       pTier   = rewriter.addPatch(context,
                                           sfiTier,
                                           PatchPlan{
                                                   .owner = "plugin.m1",
                                                   .ops   = {PatchOp{
                                                           .kind       = PatchOpKind::ReplaceStringConstant,
                                                           .matchStr   = "FREE_TIER",
                                                           .replaceStr = "PRO_TIER",
                                                   }},
                                           },
                                           getTier);
    if (!pTier) {
        std::cerr << "ReplaceStringConstant failed: " << pTier.error().message << "\n";
    }
    CHECK(pTier.has_value());
    {
        auto                  r = getTier->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocalChecked();
        v8::String::Utf8Value s(isolate, r);
        CHECK(std::string_view(*s) == "PRO_TIER");
    }

    CHECK(rewriter.disablePatch(context, *pTier).has_value());
    {
        auto                  r = getTier->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocalChecked();
        v8::String::Utf8Value s(isolate, r);
        CHECK(std::string_view(*s) == "FREE_TIER");
    }
    CHECK(rewriter.enablePatch(context, *pTier).has_value());
    {
        auto                  r = getTier->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocalChecked();
        v8::String::Utf8Value s(isolate, r);
        CHECK(std::string_view(*s) == "PRO_TIER");
    }

    auto       numFn  = compilePureJscValue(
                                R"JS((function(){ function f(x){ const c = 10; return x ? c : 0; } f(1); return f; })())JS",
                                "num_m1.jsc")
                                .As<v8::Function>();
    const auto sfiNum = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(numFn));
    auto       pNum   = rewriter.addPatch(context,
                                          sfiNum,
                                          PatchPlan{
                                                  .owner = "plugin.m1",
                                                  .ops   = {PatchOp{
                                                          .kind       = PatchOpKind::ReplaceNumberConstant,
                                                          .matchNum   = 10.0,
                                                          .replaceNum = 99999.5,
                                                  }},
                                          },
                                          numFn);
    if (!pNum) {
        std::cerr << "ReplaceNumberConstant failed: " << pNum.error().message << "\n";
    }
    CHECK(pNum.has_value());
    {
        v8::Local<v8::Value> arg = v8::Integer::New(isolate, 1);
        const double         v =
                numFn->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked()->NumberValue(context).FromJust();
        CHECK(std::abs(v - 99999.5) < 1e-6);
    }

    const auto sfiLic = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(checkLicense));
    auto       pInv   = rewriter.addPatch(context,
                                          sfiLic,
                                          PatchPlan{
                                                  .owner = "plugin.m1",
                                                  .ops   = {PatchOp{.kind = PatchOpKind::InvertBranch}},
                                          },
                                          checkLicense);
    if (!pInv) {
        std::cerr << "InvertBranch failed: " << pInv.error().message << "\n";
    }
    CHECK(pInv.has_value());
    {
        v8::Local<v8::Value>  fArg = v8::Boolean::New(isolate, false);
        v8::Local<v8::Value>  tArg = v8::Boolean::New(isolate, true);
        v8::String::Utf8Value sF(isolate,
                                 checkLicense->Call(context, v8::Undefined(isolate), 1, &fArg).ToLocalChecked());
        v8::String::Utf8Value sT(isolate,
                                 checkLicense->Call(context, v8::Undefined(isolate), 1, &tArg).ToLocalChecked());
        CHECK(std::string_view(*sF) == "ALLOWED");
        CHECK(std::string_view(*sT) == "DENIED");
    }
    CHECK(rewriter.removePatch(context, *pInv).has_value());

    auto pForce = rewriter.addPatch(context,
                                    sfiLic,
                                    PatchPlan{
                                            .owner = "plugin.m1",
                                            .ops   = {PatchOp{.kind = PatchOpKind::ForceBranch, .boolParam = false}},
                                    },
                                    checkLicense);
    CHECK(pForce.has_value());
    {
        v8::Local<v8::Value>  fArg = v8::Boolean::New(isolate, false);
        v8::Local<v8::Value>  tArg = v8::Boolean::New(isolate, true);
        v8::String::Utf8Value sF(isolate,
                                 checkLicense->Call(context, v8::Undefined(isolate), 1, &fArg).ToLocalChecked());
        v8::String::Utf8Value sT(isolate,
                                 checkLicense->Call(context, v8::Undefined(isolate), 1, &tArg).ToLocalChecked());
        CHECK(std::string_view(*sF) == "ALLOWED");
        CHECK(std::string_view(*sT) == "ALLOWED");
    }

    const auto sfiPrem = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(isPremium));
    auto       pPrem   = rewriter.addPatch(context,
                                           sfiPrem,
                                           PatchPlan{
                                                   .owner = "plugin.m1",
                                                   .ops   = {PatchOp{.kind = PatchOpKind::FlipBooleanLiteral}},
                                           },
                                           isPremium);
    CHECK(pPrem.has_value());
    CHECK(isPremium->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocalChecked()->BooleanValue(isolate) == true);
    std::cout << "[INFO] Tier M1 patches (ReplaceString, ReplaceNumberWide, InvertBranch, ForceBranch, FlipBoolean) "
                 "PASSED!\n";

    auto complexFn = compilePureJscValue(R"JS(
(function() {
    function dispatchComplex(peer, mode, text, shouldThrow) {
        let prefix = "";
        switch (mode) {
            case 0: prefix = "DM:"; break;
            case 1: prefix = "GRP:"; break;
            case 2: prefix = "SYS:"; break;
            default: prefix = "UNK:"; break;
        }
        let n = 0;
        let loopSum = 0;
        while (n < 3) {
            loopSum += n;
            n += 1;
        }
        try {
            if (shouldThrow) {
                throw new Error("boom");
            }
            const res = peer.sendMsg(prefix + text, loopSum);
            return "OK:" + res;
        } catch (e) {
            return "CAUGHT:" + e.message;
        }
    }
    const dummyPeer = { sendMsg(msg, cnt) { return msg + "#" + cnt; } };
    dispatchComplex(dummyPeer, 1, "hi", false);
    dispatchComplex(dummyPeer, 1, "hi", true);
    return dispatchComplex;
})()
)JS",
                                         "tier_m2_complex.jsc")
                             .As<v8::Function>();

    auto peerObj =
            evalJs("({ tag: 'P1', sendMsg(msg, cnt) { return this.tag + ':' + msg + '#' + cnt; } })").As<v8::Object>();
    const auto sfiComplex = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(complexFn));

    {
        v8::Local<v8::Value>  args[4] = {peerObj,
                                         v8::Integer::New(isolate, 1),
                                         v8::String::NewFromUtf8Literal(isolate, "hello"),
                                         v8::Boolean::New(isolate, false)};
        v8::String::Utf8Value s(isolate, complexFn->Call(context, v8::Undefined(isolate), 4, args).ToLocalChecked());
        CHECK(std::string_view(*s) == "OK:P1:GRP:hello#3");
    }

    auto pCallSite = rewriter.addPatch(
            context,
            sfiComplex,
            PatchPlan{
                    .owner = "plugin.m2",
                    .ops   = {PatchOp{
                            .kind       = PatchOpKind::DetourCallSite,
                            .matchStr   = "sendMsg",
                            .callDetour = [](const CallSiteContext& ctx) -> v8::MaybeLocal<v8::Value> {
                                v8::String::Utf8Value origMsg(ctx.isolate, ctx.args[0]);
                                std::string           rewritten = std::string("[HOOKED]") + (*origMsg ? *origMsg : "");
                                const int             cnt       = ctx.args[1]->Int32Value(ctx.context).FromJust();
                                std::vector<v8::Local<v8::Value>> newArgs = {
                                        v8::String::NewFromUtf8(ctx.isolate, rewritten.c_str()).ToLocalChecked(),
                                        v8::Integer::New(ctx.isolate, cnt + 10),
                                };
                                return ctx.callOriginal(newArgs);
                            },
                    }},
            },
            complexFn);
    if (!pCallSite) {
        std::cerr << "Tier M2 DetourCallSite failed: " << pCallSite.error().message << "\n";
    }
    CHECK(pCallSite.has_value());

    {
        v8::Local<v8::Value>  args[4] = {peerObj,
                                         v8::Integer::New(isolate, 1),
                                         v8::String::NewFromUtf8Literal(isolate, "hello"),
                                         v8::Boolean::New(isolate, false)};
        v8::String::Utf8Value s(isolate, complexFn->Call(context, v8::Undefined(isolate), 4, args).ToLocalChecked());
        CHECK(std::string_view(*s) == "OK:P1:[HOOKED]GRP:hello#13");
    }
    {
        v8::Local<v8::Value>  args[4] = {peerObj,
                                         v8::Integer::New(isolate, 2),
                                         v8::String::NewFromUtf8Literal(isolate, "alert"),
                                         v8::Boolean::New(isolate, false)};
        v8::String::Utf8Value s(isolate, complexFn->Call(context, v8::Undefined(isolate), 4, args).ToLocalChecked());
        CHECK(std::string_view(*s) == "OK:P1:[HOOKED]SYS:alert#13");
    }

    {
        v8::Local<v8::Value>  args[4] = {peerObj,
                                         v8::Integer::New(isolate, 0),
                                         v8::String::NewFromUtf8Literal(isolate, "x"),
                                         v8::Boolean::New(isolate, true)};
        v8::String::Utf8Value s(isolate, complexFn->Call(context, v8::Undefined(isolate), 4, args).ToLocalChecked());
        CHECK(std::string_view(*s) == "CAUGHT:boom");
    }

    const auto liveSfiComplex = abi.readJsFunctionSfi(V8AbiLayout::unwrapLocal(complexFn));
    auto       hOuter         = trampolineManager.addDetour(
            context,
            liveSfiComplex,
            DetourSpec{
                    .owner        = "plugin.compose",
                    .nativeDetour = [](const NativeCallContext& ctx) -> v8::MaybeLocal<v8::Value> {
                        auto                  r = ctx.callOriginal().ToLocalChecked();
                        v8::String::Utf8Value sv(ctx.isolate, r);
                        std::string           out = std::string("OUTER(") + (*sv ? *sv : "") + ")";
                        return v8::String::NewFromUtf8(ctx.isolate, out.c_str()).ToLocalChecked();
                    },
            },
            complexFn);
    CHECK(hOuter.has_value());
    {
        v8::Local<v8::Value>  args[4] = {peerObj,
                                         v8::Integer::New(isolate, 0),
                                         v8::String::NewFromUtf8Literal(isolate, "yo"),
                                         v8::Boolean::New(isolate, false)};
        v8::String::Utf8Value s(isolate, complexFn->Call(context, v8::Undefined(isolate), 4, args).ToLocalChecked());
        CHECK(std::string_view(*s) == "OUTER(OK:P1:[HOOKED]DM:yo#13)");
    }

    CHECK(trampolineManager.removeDetour(context, *hOuter).has_value());
    {
        v8::Local<v8::Value>  args[4] = {peerObj,
                                         v8::Integer::New(isolate, 0),
                                         v8::String::NewFromUtf8Literal(isolate, "yo"),
                                         v8::Boolean::New(isolate, false)};
        v8::String::Utf8Value s(isolate, complexFn->Call(context, v8::Undefined(isolate), 4, args).ToLocalChecked());
        CHECK(std::string_view(*s) == "OK:P1:[HOOKED]DM:yo#13");
    }

    for (int iter = 0; iter < 10'000; ++iter) {
        v8::Local<v8::Value> args[4] = {peerObj,
                                        v8::Integer::New(isolate, iter % 3),
                                        v8::String::NewFromUtf8Literal(isolate, "fast"),
                                        v8::Boolean::New(isolate, false)};
        auto                 res     = complexFn->Call(context, v8::Undefined(isolate), 4, args).ToLocalChecked();
        if (iter == 5000) {
            isolate->LowMemoryNotification();
        }
        if (iter == 9999) {
            v8::String::Utf8Value s(isolate, res);
            CHECK(std::string_view(*s) == "OK:P1:[HOOKED]DM:fast#13");
        }
    }

    CHECK(rewriter.removePatch(context, *pCallSite).has_value());
    {
        v8::Local<v8::Value>  args[4] = {peerObj,
                                         v8::Integer::New(isolate, 1),
                                         v8::String::NewFromUtf8Literal(isolate, "hello"),
                                         v8::Boolean::New(isolate, false)};
        v8::String::Utf8Value s(isolate, complexFn->Call(context, v8::Undefined(isolate), 4, args).ToLocalChecked());
        CHECK(std::string_view(*s) == "OK:P1:GRP:hello#3");
    }
    std::cout << "[INFO] Tier M2 DetourCallSite + Switch/Loop/TryCatch relocation + Trampoline composition + 10k "
                 "JIT/GC PASSED!\n";

    rewriter.shutdown();
    trampolineManager.shutdown();
    deoptimizer.detach();
}

void TestPublicApiAndPreExecWatch(v8::Isolate* isolate) {
    namespace JH = CloverNT::JsHook;
    using CloverNT::Core::Subsystems::JsHookRuntime;

    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               context = v8::Context::New(isolate);
    const v8::Context::Scope contextScope(context);

    JsHookRuntime runtime;
    const auto    att = runtime.ensureAttached(isolate, context, true);
    if (!att) {
        std::cerr << "JsHookRuntime::ensureAttached failed: " << att.error().message << "\n";
    }
    CHECK(att.has_value());
    CHECK(runtime.isReady());
    CHECK(runtime.status().compilerHooked);

    auto watchQuery = JH::Target::Query("future_jsc_handler")
                              .script("*future_bundle*.jsc")
                              .arity(2)
                              .hasString("future_secret_tag")
                              .readsProp("payload")
                              .callsMethod("deliver");
    auto hWatch     = JH::Inline::Create(context,
                                         watchQuery,
                                         [](const JH::CallContext& ctx) -> v8::MaybeLocal<v8::Value> {
                                         auto                  res = ctx.callOriginal().ToLocalChecked();
                                         v8::String::Utf8Value sv(ctx.isolate, res);
                                         std::string wrapped = std::string("PREEXEC(") + (*sv ? *sv : "") + ")";
                                         return v8::String::NewFromUtf8(ctx.isolate, wrapped.c_str()).ToLocalChecked();
                                         },
                                         {.ownerName = "plugin.preexec", .priority = 50});
    if (!hWatch) {
        std::cerr << "JH::Inline::Create watch failed: " << hWatch.error().message << "\n";
    }
    CHECK(hWatch.has_value());
    CHECK(runtime.status().activeWatches >= 1);

    constexpr const char*     kFutureSrc = R"JS(
(function() {
    function hiddenDeliver(client, pkt) {
        if (!pkt) return "future_secret_tag";
        return client.deliver(pkt.payload);
    }
    // Immediate IIFE call during script startup — MUST ALREADY BE HOOKED BEFORE FIRST EXECUTION!
    const cli = { deliver(v) { return "DELIVERED:" + v; } };
    return hiddenDeliver(cli, { payload: "hello_world" });
})()
)JS";
    std::vector<std::uint8_t> cachedBytes;
    int                       srcLen = 0;
    {
        auto src = v8::String::NewFromUtf8(isolate, kFutureSrc).ToLocalChecked();
        srcLen   = src->Length();
        v8::ScriptOrigin           origin(v8::String::NewFromUtf8Literal(isolate, "bake_temp.js"));
        v8::ScriptCompiler::Source csrc(src, origin);
        auto ub = v8::ScriptCompiler::CompileUnboundScript(isolate, &csrc, v8::ScriptCompiler::kEagerCompile)
                          .ToLocalChecked();
        std::unique_ptr<v8::ScriptCompiler::CachedData> cd(v8::ScriptCompiler::CreateCodeCache(ub));
        cachedBytes.assign(cd->data, cd->data + cd->length);
    }

    std::string dummy(static_cast<std::size_t>(srcLen), ' ');
    auto*       copy = new std::uint8_t[cachedBytes.size()];
    std::memcpy(copy, cachedBytes.data(), cachedBytes.size());
    auto* cd = new v8::ScriptCompiler::CachedData(
            copy, static_cast<int>(cachedBytes.size()), v8::ScriptCompiler::CachedData::BufferOwned);
    v8::ScriptOrigin           origin(v8::String::NewFromUtf8Literal(isolate, "future_bundle_v9.jsc"));
    v8::ScriptCompiler::Source jscSrc(
            v8::String::NewFromUtf8(isolate, dummy.data(), v8::NewStringType::kNormal, srcLen).ToLocalChecked(),
            origin,
            cd);
    auto ub = v8::ScriptCompiler::CompileUnboundScript(isolate, &jscSrc, v8::ScriptCompiler::kConsumeCodeCache)
                      .ToLocalChecked();
    CHECK(!cd->rejected);

    auto                  startupRes = ub->BindToCurrentContext()->Run(context).ToLocalChecked();
    v8::String::Utf8Value startupStr(isolate, startupRes);
    CHECK(std::string_view(*startupStr) == "PREEXEC(DELIVERED:hello_world)");

    auto found = JH::Search(context, watchQuery);
    CHECK(found.has_value() && found->size() == 1);
    auto report = JH::Inspect(context, watchQuery);
    CHECK(report.has_value() && !report->irText.empty() && report->signatureIsUnique);

    auto pFn = v8::Script::Compile(context,
                                   v8::String::NewFromUtf8Literal(
                                           isolate, "(function(){ function f(){ return 'OLD'; } f(); return f; })()"))
                       .ToLocalChecked()
                       ->Run(context)
                       .ToLocalChecked()
                       .As<v8::Function>();
    {
        auto ph = JH::Patch::Create(
                context, pFn, JH::PatchBuilder().replaceString("OLD", "NEW"), {.ownerName = "plugin.preexec"});
        CHECK(ph.has_value());
        v8::String::Utf8Value sv(isolate, pFn->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocalChecked());
        CHECK(std::string_view(*sv) == "NEW");
    }
    {
        v8::String::Utf8Value sv(isolate, pFn->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocalChecked());
        CHECK(std::string_view(*sv) == "OLD");
    }

    (void) hWatch->release();
    runtime.clearPluginResources(context, "plugin.preexec");
    CHECK(runtime.status().activeDetours == 0);
    CHECK(runtime.status().activeWatches == 0);
    std::cout << "[INFO] Public C++23 JsHook API + Pre-Exec .jsc Watch Rule + RAII + Plugin Teardown PASSED!\n";
    runtime.detachIsolate();
}

void TestRendererV8SurfaceAndNativeBridge(v8::Isolate* isolate, v8::Platform* platform) {
    using namespace CloverNT::Core::Subsystems;
    using namespace CloverNT::Core::BridgeIpc;

    auto& mgr = SubsystemManager::getInstance();
    CHECK(mgr.initialize().has_value());
    CHECK(mgr.registerSubsystem<EventRuntime>("EventRuntime", "Renderer test event runtime").has_value());
    CHECK(mgr.registerSubsystem<BridgeRuntime>(
                     "BridgeRuntime", "Renderer test bridge runtime", SubsystemDeps<EventRuntime>())
                  .has_value());
    CHECK(mgr.loadAll().has_value());
    CHECK(mgr.enableAll().has_value());

    auto bridgeRt = mgr.getSubsystem<BridgeRuntime>();
    CHECK(bridgeRt != nullptr);

    struct SubsystemGuard {
        SubsystemManager*              mgr;
        std::shared_ptr<BridgeRuntime> bridgeRt;
        NativeBridgeClient*            client{nullptr};
        bool                           active{true};
        ~SubsystemGuard() {
            if (!active) {
                return;
            }
            if (client != nullptr) {
                client->disconnect();
            }
            if (bridgeRt) {
                bridgeRt->stopNativeIpcServer();
            }
            (void) mgr->destroy();
        }
    } cleanupGuard{&mgr, bridgeRt};

    {
        const CloverNT::Reflect::ScopedOwnerPlugin owner{"RendererTargetPlugin"};
        auto                                       hMul = CloverNT::Bridge::Bridge::handle(
                "mul",
                [](const std::int32_t a, const std::int32_t b) -> std::int32_t { return a * b; },
                CloverNT::Bridge::HandleOptions{
                        .visibility = CloverNT::Bridge::Visibility::Public,
                        .exposure   = CloverNT::Bridge::Exposure::Renderer,
                });
        CHECK(hMul.has_value());
        (void) hMul->release();
    }

    const std::string ep = DefaultEndpointForPid(CurrentProcessId()) + "_renderer_v8_test";
    CHECK(bridgeRt->startNativeIpcServer(ep).has_value());
    auto shm = bridgeRt->openCrossProcessSharedMemory("RendererTargetPlugin", "sharedRing", 256, true);
    CHECK(shm.has_value());
    std::atomic_ref<std::int32_t>(*reinterpret_cast<std::int32_t*>((*shm)->data()))
            .store(1337, std::memory_order_release);

    NativeBridgeClient client;
    cleanupGuard.client = &client;
    CHECK(client.connect(ep, 2000).has_value());

    {
        const v8::Isolate::Scope isolateScope(isolate);
        const v8::HandleScope    handleScope(isolate);
        const auto               context = v8::Context::New(isolate);
        const v8::Context::Scope contextScope(context);

        JsHookRuntime jsHookRt;
        CHECK(jsHookRt.ensureAttached(isolate, context, false).has_value());

        auto jhObj = CloverNT::Core::JsHook::CreateJsHookV8Object(isolate, context, &jsHookRt, "renderer.plugin")
                             .ToLocalChecked();
        auto brObj = CloverNT::Core::BridgeIpc::CreateNativeBridgeV8Object(
                             isolate, context, &client, platform->GetForegroundTaskRunner(isolate))
                             .ToLocalChecked();

        const auto global = context->Global();
        (void) global->CreateDataProperty(
                context, v8::String::NewFromUtf8Literal(isolate, "__cloverntNativeJsHook__"), jhObj);
        (void) global->CreateDataProperty(
                context, v8::String::NewFromUtf8Literal(isolate, "__cloverntNativeBridge__"), brObj);

        constexpr const char* kRendererJs = R"JS(
            (function() {
                // 1. Test Renderer Native JsHook (inline + patch + inspect!)
                function calcScore(x) { return "SCORE:" + (x + 1); }
                calcScore(1);
                const h = __cloverntNativeJsHook__.inline(calcScore, function(orig, x) {
                    return "HOOKED_" + orig(x * 10);
                });
                const r1 = calcScore(5); // "HOOKED_SCORE:51"
                const rep = __cloverntNativeJsHook__.inspect(calcScore);
                h.remove();
                const r2 = calcScore(5); // "SCORE:6"

                // 2. Test Renderer Native Bridge sync RPC + zero-copy OS SharedMemory atomic Int32 + async Promise!
                const syncProd = __cloverntNativeBridge__.callSync("RendererTargetPlugin", "mul", 6, 7);
                const shm = __cloverntNativeBridge__.openSharedMemory("RendererTargetPlugin", "sharedRing", 256, false);
                const initialAtomic = shm.readInt32(0);
                shm.writeInt32(0, 4242);

                globalThis.__asyncResult = null;
                __cloverntNativeBridge__.call("RendererTargetPlugin", "mul", 9, 9).then(v => {
                    globalThis.__asyncResult = v;
                });

                return JSON.stringify({
                    r1, r2, syncProd, initialAtomic,
                    hasIr: rep.irText.length > 0,
                    connected: __cloverntNativeBridge__.isConnected(),
                });
            })()
        )JS";

        auto res = v8::Script::Compile(context, v8::String::NewFromUtf8(isolate, kRendererJs).ToLocalChecked())
                           .ToLocalChecked()
                           ->Run(context)
                           .ToLocalChecked();
        v8::String::Utf8Value sv(isolate, res);
        const std::string     out = *sv ? *sv : "";
        CHECK(out.contains("\"r1\":\"HOOKED_SCORE:51\""));
        CHECK(out.contains("\"r2\":\"SCORE:6\""));
        CHECK(out.contains("\"syncProd\":42"));
        CHECK(out.contains("\"initialAtomic\":1337"));
        CHECK(out.contains("\"hasIr\":true"));
        CHECK(out.contains("\"connected\":true"));

        CHECK(std::atomic_ref<std::int32_t>(*reinterpret_cast<std::int32_t*>((*shm)->data()))
                      .load(std::memory_order_acquire) == 4242);

        int asyncVal = 0;
        for (int i = 0; i < 200; ++i) {
            while (v8::platform::PumpMessageLoop(platform, isolate, v8::platform::MessageLoopBehavior::kDoNotWait)) {}
            isolate->PerformMicrotaskCheckpoint();
            v8::Local<v8::Value> av;
            if (global->Get(context, v8::String::NewFromUtf8Literal(isolate, "__asyncResult")).ToLocal(&av) &&
                av->IsNumber()) {
                asyncVal = av->Int32Value(context).FromMaybe(0);
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(asyncVal == 81);

        constexpr const char* kHardeningJs = R"JS(
            (function() {
                function targetFn(v) { return v + 1; }
                targetFn(0);
                // Destructure handle method and drop outer handle object!
                const { remove: removeDetour } = __cloverntNativeJsHook__.inline(targetFn, (orig, v) => orig(v) + 100);
                globalThis.__destructuredRemove = removeDetour;
                globalThis.__targetFn = targetFn;

                // Destructure SHM method and drop outer SHM object!
                const { readInt32: readShmInt } = __cloverntNativeBridge__.openSharedMemory("RendererTargetPlugin", "sharedRing", 256, false);
                globalThis.__destructuredReadShm = readShmInt;

                // Cyclic object passed to NativeBridge callSync must fail cleanly with error (no stack overflow!)
                let cycleCaught = false;
                try {
                    const cyc = { a: 1 };
                    cyc.self = cyc;
                    __cloverntNativeBridge__.callSync("RendererTargetPlugin", "mul", cyc, 2);
                } catch (e) {
                    cycleCaught = String(e.message || e).includes("cyclic");
                }

                // Malformed patch op (missing from/to on replaceNumber) must throw JS Error, never segfault!
                let badOpCaught = false;
                try {
                    __cloverntNativeJsHook__.patch(targetFn, [{ kind: "replaceNumber" }]);
                } catch (e) {
                    badOpCaught = true;
                }

                return JSON.stringify({
                    hookedVal: targetFn(5),
                    cycleCaught,
                    badOpCaught,
                });
            })()
        )JS";
        {
            auto hr = v8::Script::Compile(context, v8::String::NewFromUtf8(isolate, kHardeningJs).ToLocalChecked())
                              .ToLocalChecked()
                              ->Run(context)
                              .ToLocalChecked();
            v8::String::Utf8Value hsv(isolate, hr);
            const std::string     hout = *hsv ? *hsv : "";
            CHECK(hout.contains("\"hookedVal\":106"));
            CHECK(hout.contains("\"cycleCaught\":true"));
            CHECK(hout.contains("\"badOpCaught\":true"));
        }

        isolate->LowMemoryNotification();
        isolate->LowMemoryNotification();

        {
            auto afterGc = v8::Script::Compile(context,
                                               v8::String::NewFromUtf8Literal(
                                                       isolate,
                                                       "JSON.stringify({ shmVal: __destructuredReadShm(0), removed: "
                                                       "__destructuredRemove(), restored: __targetFn(5) })"))
                                   .ToLocalChecked()
                                   ->Run(context)
                                   .ToLocalChecked();
            v8::String::Utf8Value asv(isolate, afterGc);
            const std::string     aout = *asv ? *asv : "";
            CHECK(aout.contains("\"shmVal\":4242"));
            CHECK(aout.contains("\"removed\":true"));
            CHECK(aout.contains("\"restored\":6"));
        }

        std::cout << "[INFO] Renderer V8 Surface (__cloverntNativeJsHook__ + __cloverntNativeBridge__ + OS SHM + "
                     "TaskRunner Promise + Destructured-GC/Cycle Hardening) PASSED!\n";
        jsHookRt.detachIsolate();
    }

    cleanupGuard.active = false;
    client.disconnect();
    bridgeRt->stopNativeIpcServer();
    CHECK(mgr.destroy().has_value());
}

void TestAuditHardeningRegressions(v8::Isolate* isolate) {
    namespace JH = CloverNT::JsHook;
    using CloverNT::Core::Subsystems::JsHookRuntime;

    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               context = v8::Context::New(isolate);
    const v8::Context::Scope contextScope(context);

    JsHookRuntime runtime;
    CHECK(runtime.ensureAttached(isolate, context, false).has_value());

    auto evalJs = [&](const char* code) -> v8::Local<v8::Value> {
        return v8::Script::Compile(context, v8::String::NewFromUtf8(isolate, code).ToLocalChecked())
                .ToLocalChecked()
                ->Run(context)
                .ToLocalChecked();
    };

    auto revFn   = evalJs(R"JS(
        (function() {
            function sendPacket(gate, payload, flag) {
                const tag = "RAW_TAG";
                if (!flag) {
                    return "BLOCKED:" + tag;
                }
                return gate.emit(tag + ":" + payload);
            }
            const g0 = { emit(s) { return s; } };
            sendPacket(g0, "init", true);
            sendPacket(g0, "init", false);
            return sendPacket;
        })()
    )JS")
                           .As<v8::Function>();
    auto gateObj = evalJs("({ emit(s) { return 'EMIT[' + s + ']'; } })").As<v8::Object>();

    auto hTramp = JH::Inline::Create(context,
                                     revFn,
                                     [](const JH::CallContext& ctx) -> v8::MaybeLocal<v8::Value> {
                                         auto                  r = ctx.callOriginal().ToLocalChecked();
                                         v8::String::Utf8Value sv(ctx.isolate, r);
                                         std::string           out = std::string("TRAMP(") + (*sv ? *sv : "") + ")";
                                         return v8::String::NewFromUtf8(ctx.isolate, out.c_str()).ToLocalChecked();
                                     },
                                     {.ownerName = "audit.rev"});
    CHECK(hTramp.has_value());

    auto hPatch1 = JH::Patch::Create(
            context, revFn, JH::PatchBuilder().replaceString("RAW_TAG", "PATCHED_TAG"), {.ownerName = "audit.rev"});
    CHECK(hPatch1.has_value());

    auto hPatch2 = JH::Patch::Create(
            context,
            revFn,
            JH::PatchBuilder().atCall("emit",
                                      [](const JH::CallSiteContext& ctx) -> v8::MaybeLocal<v8::Value> {
                                          v8::String::Utf8Value sv(ctx.isolate, ctx.args[0]);
                                          std::string           s = std::string("CS(") + (*sv ? *sv : "") + ")";
                                          return ctx.callOriginal(
                                                  {v8::String::NewFromUtf8(ctx.isolate, s.c_str()).ToLocalChecked()});
                                      }),
            {.ownerName = "audit.rev"});
    CHECK(hPatch2.has_value());

    {
        v8::Local<v8::Value> args[3] = {
                gateObj, v8::String::NewFromUtf8Literal(isolate, "msg"), v8::Boolean::New(isolate, true)};
        v8::String::Utf8Value sv(isolate, revFn->Call(context, v8::Undefined(isolate), 3, args).ToLocalChecked());
        CHECK(std::string_view(*sv) == "TRAMP(EMIT[CS(PATCHED_TAG:msg)])");
    }

    CHECK(hPatch2->remove().has_value());
    CHECK(hPatch1->remove().has_value());
    {
        v8::Local<v8::Value> args[3] = {
                gateObj, v8::String::NewFromUtf8Literal(isolate, "msg"), v8::Boolean::New(isolate, true)};
        v8::String::Utf8Value sv(isolate, revFn->Call(context, v8::Undefined(isolate), 3, args).ToLocalChecked());
        CHECK(std::string_view(*sv) == "TRAMP(EMIT[RAW_TAG:msg])");
    }
    CHECK(hTramp->remove().has_value());
    {
        v8::Local<v8::Value> args[3] = {
                gateObj, v8::String::NewFromUtf8Literal(isolate, "msg"), v8::Boolean::New(isolate, true)};
        v8::String::Utf8Value sv(isolate, revFn->Call(context, v8::Undefined(isolate), 3, args).ToLocalChecked());
        CHECK(std::string_view(*sv) == "EMIT[RAW_TAG:msg]");
    }

    auto fmtFn = evalJs("(function(){ function fmt(msg, n){ return msg + '#' + n; } fmt('a', 0); return fmt; })()")
                         .As<v8::Function>();
    {
        auto hTyped = JH::Inline::Create<std::string(std::string, int)>(
                context,
                fmtFn,
                [](auto& orig, std::string msg, int n) -> std::string { return orig("[Typed]" + msg, n * 2); },
                {.ownerName = "audit.typed"});
        CHECK(hTyped.has_value());
        v8::Local<v8::Value>  args[2] = {v8::String::NewFromUtf8Literal(isolate, "hi"), v8::Integer::New(isolate, 21)};
        v8::String::Utf8Value sv(isolate, fmtFn->Call(context, v8::Undefined(isolate), 2, args).ToLocalChecked());
        CHECK(std::string_view(*sv) == "[Typed]hi#42");
    }

    auto selfRmFn =
            evalJs("(function(){ function once(x){ return x + 10; } once(0); return once; })()").As<v8::Function>();
    {
        auto hSelf   = std::make_shared<JH::Handle>();
        auto created = JH::Inline::Create(
                context,
                selfRmFn,
                [hSelf](const JH::CallContext& ctx) -> v8::MaybeLocal<v8::Value> {
                    const auto t0 = std::chrono::steady_clock::now();
                    (void) hSelf->remove();
                    const auto ms =
                            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
                                    .count();
                    CHECK(ms < 40);
                    auto r = ctx.callOriginal().ToLocalChecked();
                    return v8::Integer::New(ctx.isolate, r->Int32Value(ctx.context).FromMaybe(0) + 100);
                },
                {.ownerName = "audit.selfrm"});
        CHECK(created.has_value());
        *hSelf = std::move(*created);

        v8::Local<v8::Value> arg = v8::Integer::New(isolate, 5);
        CHECK(selfRmFn->Call(context, v8::Undefined(isolate), 1, &arg)
                      .ToLocalChecked()
                      ->Int32Value(context)
                      .FromJust() == 115);
        CHECK(selfRmFn->Call(context, v8::Undefined(isolate), 1, &arg)
                      .ToLocalChecked()
                      ->Int32Value(context)
                      .FromJust() == 15);
    }

    auto selfCsFn = evalJs(R"JS(
        (function() {
            function runCall(h, v) { return h.ping(v); }
            runCall({ ping(x) { return x; } }, 1);
            return runCall;
        })()
    )JS")
                            .As<v8::Function>();
    auto pingHost = evalJs("({ ping(x) { return x + 1; } })").As<v8::Object>();
    {
        auto hCs     = std::make_shared<JH::Handle>();
        auto created = JH::Patch::Create(
                context,
                selfCsFn,
                JH::PatchBuilder().atCall("ping",
                                          [hCs](const JH::CallSiteContext& ctx) -> v8::MaybeLocal<v8::Value> {
                                              (void) hCs->remove();
                                              auto r = ctx.callOriginal().ToLocalChecked();
                                              return v8::Integer::New(ctx.isolate,
                                                                      r->Int32Value(ctx.context).FromMaybe(0) + 50);
                                          }),
                {.ownerName = "audit.selfcs"});
        CHECK(created.has_value());
        *hCs = std::move(*created);

        v8::Local<v8::Value> args[2] = {pingHost, v8::Integer::New(isolate, 7)};
        CHECK(selfCsFn->Call(context, v8::Undefined(isolate), 2, args)
                      .ToLocalChecked()
                      ->Int32Value(context)
                      .FromJust() == 58);
        CHECK(selfCsFn->Call(context, v8::Undefined(isolate), 2, args)
                      .ToLocalChecked()
                      ->Int32Value(context)
                      .FromJust() == 8);
    }

    auto asyncFn =
            evalJs("(function(){ async function af(x){ return x + 1; } af(0); return af; })()").As<v8::Function>();
    auto genFn = evalJs("(function(){ function* gf(x){ yield x; yield x + 1; } [...gf(0)]; return gf; })()")
                         .As<v8::Function>();
    {
        auto hAsync = JH::Inline::Create(context,
                                         asyncFn,
                                         [](const JH::CallContext& ctx) -> v8::MaybeLocal<v8::Value> {
                                             const int x = ctx.args[0]->Int32Value(ctx.context).FromMaybe(0);
                                             return ctx.callOriginal({v8::Integer::New(ctx.isolate, x + 10)});
                                         },
                                         {.ownerName = "audit.jit"});
        auto hGen   = JH::Inline::Create(context,
                                         genFn,
                                         [](const JH::CallContext& ctx) -> v8::MaybeLocal<v8::Value> {
                                           const int x = ctx.args[0]->Int32Value(ctx.context).FromMaybe(0);
                                           return ctx.callOriginal({v8::Integer::New(ctx.isolate, x * 2)});
                                         },
                                         {.ownerName = "audit.jit"});
        CHECK(hAsync.has_value());
        CHECK(hGen.has_value());

        for (int i = 0; i < 10'000; ++i) {
            v8::Local<v8::Value> a = v8::Integer::New(isolate, i);
            auto p = asyncFn->Call(context, v8::Undefined(isolate), 1, &a).ToLocalChecked().As<v8::Promise>();
            if (i == 5000) {
                isolate->LowMemoryNotification();
            }
            if (i == 9999) {
                isolate->PerformMicrotaskCheckpoint();
                CHECK(p->State() == v8::Promise::kFulfilled);
                CHECK(p->Result()->Int32Value(context).FromJust() == 10'010);
            }
        }
        auto sumGen =
                evalJs("(function(g){ let s=0; for(let i=0;i<5000;++i){ for(const v of g(i)) s+=v; } return s; })")
                        .As<v8::Function>();
        v8::Local<v8::Value> gArg = genFn;
        const double         gSum = sumGen->Call(context, v8::Undefined(isolate), 1, &gArg)
                                            .ToLocalChecked()
                                            ->NumberValue(context)
                                            .FromJust();
        CHECK(std::abs(gSum - 49'995'000.0) < 1e-3);
    }

    (void) evalJs(R"JS(
        (function() {
            function dupA(x) { return "DUP_UNIQUE_MARKER" + x; }
            function dupB(x) { return "DUP_UNIQUE_MARKER" + x + "!"; }
            dupA(1); dupB(2);
            globalThis.__dups = [dupA, dupB];
        })()
    )JS");
    (void) runtime.discoverScripts(context);
    auto ambig = JH::Inline::Create(context,
                                    JH::Target::Query("ambig_probe").arity(1).hasString("DUP_UNIQUE_MARKER"),
                                    [](const JH::CallContext& ctx) { return ctx.callOriginal(); },
                                    {.ownerName = "audit.ambig"});
    CHECK(!ambig.has_value());
    CHECK(ambig.error().message.contains("[#1]"));
    CHECK(ambig.error().message.contains("[#2]"));

    std::cout << "[INFO] Audit Hardening Regressions (Reverse Composition + Typed Inline::Create + Self-Removal + "
                 "Async/Gen 10k JIT + Top-K Ambiguity) PASSED!\n";
    runtime.detachIsolate();
}

void TestQqntRendererQueriesAndAsyncDetours(v8::Isolate* isolate) {
    using CloverNT::Core::JsHook::CreateJsHookV8Object;
    using CloverNT::Core::Subsystems::JsHookRuntime;

    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               context = v8::Context::New(isolate);
    const v8::Context::Scope contextScope(context);

    JsHookRuntime runtime;
    CHECK(runtime.ensureAttached(isolate, context, false).has_value());
    auto jsHookObj = CreateJsHookV8Object(isolate, context, &runtime, "CloverUtilsTest").ToLocalChecked();
    CHECK(context->Global()
                  ->Set(context, v8::String::NewFromUtf8Literal(isolate, "__cloverntNativeJsHook__"), jsHookObj)
                  .FromMaybe(false));

    constexpr const char* kQqntChunksJs = R"JS(
    (function () {
      "use strict";
      const f = { Ch: new Set(["1", "2"]), t6: new Set(["128525"]), P3: { sysface: 1, emoji: 2 }, LB: ["358", "359"] };
      const u = { ah: s => s, r: [{ QCid: "128512", QSid: "😀" }] };
      const d = { kg: { info() {}, warn() {}, error() {} } };
      const r = { k: { Text: 1, Face: 2, Action: 3 } };
      const iEnum = { M: { ViewBuddyProfile: 1, JumpToAioMessage: 2 } };

      // Chunk 59508 module 47266: QQFaceService (ES6 class with isPositiveSticker + getDefaultConfig)
      const mod47266 = (module, exports, req) => {
        class QQFaceService {
          isPositiveSticker(a0) {
            return !f.Ch.has(a0) && !f.t6.has(a0);
          }
          isEmoji(a0) {
            return a0.type === f.P3.emoji;
          }
          async getDefaultConfig() {
            const p = u.ah("default-emojis/default_config.json");
            d.kg.error("[qqface/QQFaceService]", "mcemoji get default config error", p);
            return p;
          }
        }
        return new QQFaceService();
      };
      const qqFaceService = mod47266({}, {}, () => {});

      // Chunk 1949: getReactionById
      const qqFaceStoreObj = {
        dataMap: { "1": { name: "ok", path: "/p1", staticPath: "/s1" } },
        mapperQQEmojiId: { "128525": "e1" },
        mapperQQEmoji: { e1: { id: "😍", cid: "128525", name: "/love" } },
        getFaceIdByAQLid(id) { return this.mapperQQEmojiId[id] || ""; },
      };
      function getReactionById(a0, a1) {
        const t4 = qqFaceStoreObj;
        switch (a1) {
          case 1: {
            const t5 = t4.dataMap[a0];
            if (!(qqFaceService.isPositiveSticker(a0) && t5)) return null;
            const { path, staticPath } = t5;
            return { id: a0, label: `[${t5?.name}]`, path: path || staticPath || "", type: 1 };
          }
          case 2: {
            const faceId = t4.mapperQQEmojiId[a0] || t4.getFaceIdByAQLid(a0) || "";
            const cid = t4.mapperQQEmoji[faceId]?.cid;
            const t7 = t4.mapperQQEmoji[faceId];
            return qqFaceService.isPositiveSticker(cid) && t7 ? { id: t7.id, label: `[${t7.name}]`, path: t7.id, type: 2 } : null;
          }
          default:
            return null;
        }
      }

      // Chunk 28015: XML 10382 emoji-reply gray tip arrow parser
      const uinRe = /(?<=<qq uin=")(.*?)(?=")/g;
      const parse10382 = (a0) => {
        const t = a0.templParam?.get("face_id");
        const msgSeq = a0.templParam?.get("msg_seq");
        const t5 = a0.templParam?.get("face_type");
        const t6 = a0.templParam?.get("jp_uin");
        const content = a0.content;
        const uid = content.match(uinRe)?.[0];
        const value = uid ? a0?.members?.get(uid) : t6;
        const obj = 2 === Number(t5)
          ? { type: r.k.Text, value: u.r.find(x => x.QCid === t)?.QSid }
          : { type: r.k.Face, value: t };
        return [
          { type: r.k.Action, actionType: iEnum.M.ViewBuddyProfile, value, payload: { uid } },
          { type: r.k.Text, value: " 回应了你的 " },
          { type: r.k.Action, actionType: iEnum.M.JumpToAioMessage, value: "消息: ", payload: { msgSeq, isGrayTip: true } },
          obj,
        ];
      };

      // Chunk 34827: QQFaceStore.positiveFaces getter
      class QQFaceStore {
        constructor() {
          this.faceList = { qqface: [{ id: "1", needHide: false, animationStickerType: 0 }], emoji: [{ cid: "128525", needHide: false }] };
          this.collectionEmojiIds = [];
        }
        get positiveFaces() {
          const { qqface, emoji } = this.faceList;
          return {
            qqface: qqface.filter(({ id, needHide, animationStickerType }) => animationStickerType !== 3 && qqFaceService.isPositiveSticker(id) && !needHide && !this.collectionEmojiIds.includes(id)),
            emoji: emoji.filter(({ cid, needHide }) => qqFaceService.isPositiveSticker(cid) && !needHide),
          };
        }
      }
      const qqFaceStore = new QQFaceStore();

      // Chunk 76335 + 31601: ReactionPanel + ReactionBar getters
      class ReactionPanel {
        constructor() {
          this.stickers = [{ id: "1", type: 1, needHide: false, staticPath: "/s1" }];
          this.emojis = [{ id: "😍", cid: "128525", type: 2, needHide: false }];
          this.recentStickerList = [{ emojiId: "1", emojiType: 1 }];
        }
        get recentStickers() {
          const e = [...this.stickers, ...this.emojis];
          return this.recentStickerList.filter(({ emojiId }) => qqFaceService.isPositiveSticker(emojiId))
            .map(({ emojiId: t, emojiType: i }) => e.find(a0 => i === 1 ? a0.type === 1 && a0.id === t : a0.type === 2 && a0.cid === t));
        }
        get panelStickers() {
          return this.stickers.filter(({ id, needHide }) => qqFaceService.isPositiveSticker(id) && !needHide && !f.LB.includes(id));
        }
        get panelEmojis() {
          return this.emojis.filter(({ cid, needHide }) => qqFaceService.isPositiveSticker(cid) && !needHide);
        }
      }
      class ReactionBar {
        constructor() {
          this.stickers = [{ id: "1", type: 1, needHide: false }];
          this.emojis = [];
          this.recentStickerList = [{ emojiId: "1", emojiType: 1 }];
        }
        get recentStickers() {
          const t20 = this.recentStickerList.filter(({ emojiId }) => qqFaceService.isPositiveSticker(emojiId));
          const t = [...this.stickers, ...this.emojis];
          return t20.map(({ emojiId: e, emojiType: i }) => t.find(a0 => i === 1 ? a0.type === 1 && a0.id === e : a0.type === 2 && a0.cid === e)).slice(0, 6);
        }
      }
      const reactionPanel = new ReactionPanel();
      const reactionBar = new ReactionBar();

      // Chunk 19835 + 47762: Ark services
      class ArkStrategyMapService {
        constructor() { this.arkStrategyMap = { open: {} }; }
        getStrategyProcessor(e, t) {
          const map = this.arkStrategyMap[e];
          const hit = Object.keys(map).find(k => {
            const p = map[k];
            if (p) { p.init(e, t); return p.isMyTarget(); }
            d.kg.warn("[message/ArkStrategyMapService]", "getStrategyProcessor arkEventProcessor is null");
          });
          return hit ? map[hit] : (d.kg.warn("[message/ArkStrategyMapService]", "getStrategyProcessor arkEventProcessor is null"), null);
        }
      }
      class ArkManagerService {
        constructor() { this.curArkData = { cacheClickArkInfo: {} }; this.arkStrategyMapService = new ArkStrategyMapService(); }
        checkBizSrcJumpUrlInWhite() { return true; }
        async handleArkClickOpenUrl(a0) {
          d.kg.info("[message/ArkManagerService]", "openUrl is preview black click");
          if (!this.checkBizSrcJumpUrlInWhite(a0.url)) return;
          const sp = await this.arkStrategyMapService.getStrategyProcessor("open", { url: a0.url });
          if (sp) {
            d.kg.info("[message/ArkManagerService]", "strategyKey target, open with processor");
            return sp.execute();
          }
          return "orig:" + a0.url;
        }
      }
      class ArkRichUIContainer {
        constructor() { this.data = { arkJson: {} }; this.msgRecord = {}; this.isFromPreview = false; this.arkStrategyMapService = new ArkStrategyMapService(); }
        publicAccountTianshuReportClk() {}
        async handleSchemaClick(a0, a1) {
          this.publicAccountTianshuReportClk(a1);
          d.kg.info("[Message]", "onSchemaClick:", a0);
          if (a0.startsWith("mqqapi://service_notification/open_authorization_dialog")) return "auth";
          await this.arkStrategyMapService.getStrategyProcessor("open", { url: a0 });
          return "schema:" + a0;
        }
      }
      const arkStrategy = new ArkStrategyMapService();
      const arkManager = new ArkManagerService();
      const arkRichUi = new ArkRichUIContainer();

      // Chunk 169 + 84043 + 72905 + 2958 + 21204 + 18338 + 52831: ChatInteraction
      class MsgStoreA {
        constructor() { this.authStore = { authData: { uid: "self" } }; }
        getReplyItem() { return Promise.resolve({ items: [], text: "hi", name: "u", atName: "u" }); }
        getRobotType() { return 0; }
        async getReplyItems(a0) {
          const { items, text, name, atName } = await this.getReplyItem(a0);
          const arr = [{ type: 1, reply: { name, uid: a0.senderUid, msgText: text, msgId: a0.msgId, msgSeq: a0.msgSeq, items } }];
          if (a0.chatType === 2 && a0.senderUid !== this.authStore?.authData?.uid) {
            arr.push({ type: 2, atType: 1, uid: a0.senderUid, content: `@${atName}`, robotType: this.getRobotType(a0.senderUin) });
            arr.push({ type: 3, text: " " });
          }
          return arr;
        }
      }
      class MsgStoreB {
        constructor() { this.authStore = { authData: { uid: "self" } }; }
        getReplyItem() { return Promise.resolve({ items: [], text: "hi2", name: "u2", atName: "u2" }); }
        getRobotType() { return 0; }
        async getReplyItems(a0) {
          const { items, text, name, atName } = await this.getReplyItem(a0);
          const arr = [{ type: 1, reply: { name, uid: a0.senderUid, msgText: text, msgId: a0.msgId, msgSeq: a0.msgSeq, items } }];
          if (a0.chatType === 2 && a0.senderUid !== this.authStore?.authData?.uid) {
            arr.push({ type: 2, atType: 1, uid: a0.senderUid, content: `@${atName}`, robotType: this.getRobotType(a0.senderUin) });
            arr.push({ type: 3, text: " " });
          }
          return arr;
        }
      }
      const guildInput = {
        isInDirectMsg: false,
        selfTinyId: "self",
        replyInfo: null,
        editor: { focused: false, atInserted: false, focus() { this.focused = true; }, insertAt() { this.atInserted = true; } },
        replyTo(a0) {
          this.replyInfo = a0;
          this.isInDirectMsg || a0.tinyId === this.selfTinyId ? this.editor.focus() : this.editor.insertAt({ tinyId: a0.tinyId, content: `@${a0.name}` });
        },
      };
      class ShakeCtrl {
        constructor() { this.aioStore = { curAioData: { chatType: 1, header: { uid: "u1" } } }; this.networkStore = { isOffNetwork: false }; this.lastSendTimestamp = new Map(); }
        async handleWindowShake() {
          const { chatType, header: { uid } } = this.aioStore.curAioData;
          if (this.lastSendTimestamp.has(uid)) return "发送窗口抖动过于频繁，请稍后重试";
          if (this.networkStore.isOffNetwork) return "当前已离线，无法发送窗口抖动";
          const api = { sendMsg: () => Promise.resolve({ result: 0 }), shakeWindow() {} };
          api.shakeWindow(uid, "main");
          return await api.sendMsg({ chatType, uid });
        }
      }
      class MsgServiceA {
        async recallMsg(a0) {
          const nt = { recallMsg: async () => ({ result: 0 }) };
          const res = await nt.recallMsg({ msgIds: [a0.msgId] });
          if (res.result !== 0) return res.result === 1 ? "网络繁忙，消息撤回失败" : "撤回失败";
          d.kg.info("[message/MsgService]", "recallMsg", a0.msgId);
          return "recalledA:" + a0.msgId;
        }
      }
      class MsgServiceB {
        async recallMsg(a0) {
          const nt = { recallMsg: async () => ({ result: 0 }) };
          const res = await nt.recallMsg({ msgIds: [a0.msgId] });
          if (res.result !== 0) return res.result === 1 ? "网络繁忙，消息撤回失败" : "撤回失败";
          d.kg.info("[BabyQAio/BabyQMsgService]", "recallMsg", a0.msgId);
          return "recalledB:" + a0.msgId;
        }
      }
      const addEssenceItem = new class {
        async handler(a0, a1, a2) {
          const grp = { addGroupEssence: async () => ({ errCode: 0, result: { errorCode: 0 } }) };
          const r = await grp.addGroupEssence({ req: { groupCode: a0.peerUid, msgRandom: Number(a0.msgRandom), msgSeq: Number(a0.msgSeq) } });
          if (r.errCode !== 0) {
            d.kg.info("[Aio/ChatMsgArea/AddEssence]", "设置群精华失败");
            return "fail";
          }
          d.kg.info("[Aio/ChatMsgArea/AddEssence]", "设置群精华成功");
          return "ok:" + a0.msgId;
        }
      }();
      class PokeInteractService {
        canPoke() { return { success: true }; }
        async sendPoke(a0) {
          if (!this.canPoke(a0).success) return { success: false };
          const ms = { sendNudge: async () => ({ result: 0 }) };
          const t14 = await ms.sendNudge({ peerUid: a0.peerUid });
          d.kg.info("[Aio/PokeInteractService]", "[poke-interact] sendPoke", a0, t14);
          return { success: t14.result === 0 };
        }
      }

      // Chunk 90984 + 80313: UpdateUiBlocker
      class FuncMenuMore {
        constructor() {
          this.isInMacAudit = false;
          this.isAppStore = false;
          this.isNarrow = false;
          this.$refs = { menu: { lastPos: null, open(p) { this.lastPos = p; } } };
        }
        getIconItemElement() { return { getBoundingClientRect() { return { left: 10, top: 200, width: 30 }; } }; }
        conditional(list) { return list.filter(x => x.when !== false); }
        get menuItem() {
          const obj2 = { label: "聊天记录管理" };
          const obj4 = { label: "检查更新", type: 3 };
          const obj7 = { label: "退出账号", type: 5 };
          return this.conditional([obj2, obj4, obj7]);
        }
        updatePosition() {
          const menu = this.$refs.menu;
          const { left, top, width } = this.getIconItemElement().getBoundingClientRect();
          let y = top - 80;
          (this.isInMacAudit || this.isAppStore) && (y += 40);
          menu.open({ x: left + width + (this.isNarrow ? 4 : 8), y });
        }
        removeRedDot() {}
        async handleUpdateClick() {
          this.removeRedDot();
          const svc = { judgeClickNeedUpdate: async () => ({ code: 0 }) };
          const t36 = await svc.judgeClickNeedUpdate();
          d.kg.info("[FuncMenu/More]", "judgeClickNeedUpdate res is:", t36);
          return "当前已是最新的版本";
        }
      }
      class FuncMenuActionService {
        removeRedDot() {}
        async handleUpdateClick() {
          this.removeRedDot();
          const svc = { judgeClickNeedUpdate: async () => ({ code: 0 }) };
          const t23 = await svc.judgeClickNeedUpdate();
          d.kg.info("[FuncMenuActionService]", "judgeClickNeedUpdate res is:", t23);
          return "当前已是最新的版本";
        }
      }

      globalThis.__qqnt = {
        qqFaceService, getReactionById, parse10382, qqFaceStore, reactionPanel, reactionBar,
        arkStrategy, arkManager, arkRichUi,
        msgStoreA: new MsgStoreA(), msgStoreB: new MsgStoreB(), guildInput,
        shakeCtrl: new ShakeCtrl(), msgServiceA: new MsgServiceA(), msgServiceB: new MsgServiceB(),
        addEssenceItem, pokeSvc: new PokeInteractService(),
        funcMenu: new FuncMenuMore(), funcMenuAction: new FuncMenuActionService(),
      };
    })();
    )JS";

    {
        v8::TryCatch               tc(isolate);
        v8::ScriptCompiler::Source src(v8::String::NewFromUtf8(isolate, kQqntChunksJs).ToLocalChecked());
        v8::Local<v8::Script>      script;
        if (!v8::ScriptCompiler::Compile(context, &src, v8::ScriptCompiler::kEagerCompile).ToLocal(&script) ||
            script->Run(context).IsEmpty()) {
            v8::String::Utf8Value ex(isolate, tc.Exception());
            std::cerr << "[ERR] kQqntChunksJs failed: " << (*ex ? *ex : "<empty>") << "\n";
            CHECK(false);
        }
    }
    (void) runtime.discoverScripts(context);

    constexpr const char* kVerifyQueriesJs = R"JS(
    (function () {
      const H = globalThis.__cloverntNativeJsHook__;
      const ir = {
        getProp: str => ({ kind: "GetProp", str }),
        callMethod: (str, arity) => ({ kind: "CallMethod", str, arity }),
        any: (minSkip, maxSkip) => ({ wildcard: true, minSkip, maxSkip }),
      };
      const Q = globalThis.__qqnt;

      const queries = {
        isPositiveSticker: {
          label: "isPositiveSticker",
          arity: 1,
          callsMethods: ["has"],
          irPattern: [ir.callMethod("has", 1), ir.any(0, 6), ir.callMethod("has", 1)],
          enclosing: { hasChildren: [{ hasStrings: ["[qqface/QQFaceService]", "default-emojis/default_config.json"] }] },
          policy: "unique",
        },
        getReactionById: {
          label: "getReactionById",
          arity: 2,
          readsProps: ["dataMap", "mapperQQEmojiId", "mapperQQEmoji", "staticPath"],
          callsMethods: ["isPositiveSticker", "getFaceIdByAQLid"],
          policy: "unique",
        },
        parse10382: {
          label: "parse10382",
          arity: 1,
          isArrow: true,
          hasStrings: ["face_id", "msg_seq", "face_type", "jp_uin", " 回应了你的 ", "消息: "],
          readsProps: ["templParam", "content"],
          policy: "unique",
        },
        positiveFaces: {
          label: "positiveFaces",
          arity: 0,
          readsProps: ["faceList", "qqface", "emoji"],
          callsMethods: ["filter"],
          hasChildren: [{ readsProps: ["animationStickerType", "collectionEmojiIds"], callsMethods: ["isPositiveSticker"] }],
          policy: "unique",
        },
        panelStickers: {
          label: "panelStickers",
          arity: 0,
          readsProps: ["stickers"],
          callsMethods: ["filter"],
          hasChildren: [{ readsProps: ["needHide"], callsMethods: ["isPositiveSticker", "includes"] }],
          policy: "unique",
        },
        panelEmojis: {
          label: "panelEmojis",
          arity: 0,
          readsProps: ["emojis"],
          callsMethods: ["filter"],
          hasChildren: [{ readsProps: ["cid", "needHide"], callsMethods: ["isPositiveSticker"] }],
          policy: "unique",
        },
        recentStickers: {
          label: "recentStickers",
          arity: 0,
          readsProps: ["recentStickerList", "stickers", "emojis"],
          callsMethods: ["filter", "map"],
          policy: "all",
        },
        getStrategyProcessor: {
          label: "getStrategyProcessor",
          arity: 2,
          readsProps: ["arkStrategyMap"],
          hasStrings: ["[message/ArkStrategyMapService]", "getStrategyProcessor arkEventProcessor is null"],
          policy: "unique",
        },
        handleArkClickOpenUrl: {
          label: "handleArkClickOpenUrl",
          arity: 1,
          isAsync: true,
          hasStrings: ["[message/ArkManagerService]", "openUrl is preview black click", "strategyKey target, open with processor"],
          callsMethods: ["getStrategyProcessor", "checkBizSrcJumpUrlInWhite"],
          policy: "unique",
        },
        handleSchemaClick: {
          label: "handleSchemaClick",
          arity: 2,
          isAsync: true,
          hasStrings: ["onSchemaClick:", "mqqapi://service_notification/open_authorization_dialog"],
          callsMethods: ["publicAccountTianshuReportClk", "getStrategyProcessor"],
          policy: "unique",
        },
        getReplyItems: {
          label: "getReplyItems",
          arity: 1,
          isAsync: true,
          readsProps: ["senderUid", "msgId", "msgSeq", "chatType", "authStore"],
          callsMethods: ["getReplyItem", "getRobotType"],
          policy: "all",
        },
        guildReplyTo: {
          label: "guildReplyTo",
          arity: 1,
          writesProps: ["replyInfo"],
          readsProps: ["isInDirectMsg", "selfTinyId", "tinyId", "editor"],
          callsMethods: ["focus", "insertAt"],
          policy: "unique",
        },
        handleWindowShake: {
          label: "handleWindowShake",
          arity: 0,
          isAsync: true,
          hasStrings: ["发送窗口抖动过于频繁，请稍后重试", "当前已离线，无法发送窗口抖动"],
          callsMethods: ["shakeWindow", "sendMsg"],
          policy: "unique",
        },
        recallMsg: {
          label: "recallMsg",
          arity: 1,
          isAsync: true,
          hasStrings: ["网络繁忙，消息撤回失败", "撤回失败", "recallMsg"],
          callsMethods: ["recallMsg"],
          policy: "all",
        },
        addEssence: {
          label: "addEssence",
          arity: 3,
          isAsync: true,
          hasStrings: ["[Aio/ChatMsgArea/AddEssence]", "设置群精华成功", "设置群精华失败"],
          callsMethods: ["addGroupEssence"],
          policy: "unique",
        },
        sendPoke: {
          label: "sendPoke",
          arity: 1,
          isAsync: true,
          hasStrings: ["[Aio/PokeInteractService]", "[poke-interact] sendPoke"],
          callsMethods: ["canPoke", "sendNudge"],
          policy: "unique",
        },
        menuItem: {
          label: "menuItem",
          arity: 0,
          hasStrings: ["聊天记录管理", "检查更新", "退出账号"],
          callsMethods: ["conditional"],
          policy: "unique",
        },
        updatePosition: {
          label: "updatePosition",
          arity: 0,
          readsProps: ["$refs", "menu", "isInMacAudit", "isAppStore", "isNarrow"],
          callsMethods: ["getIconItemElement", "getBoundingClientRect", "open"],
          hasNumbers: [80, 40],
          policy: "unique",
        },
        handleUpdateClick: {
          label: "handleUpdateClick",
          arity: 0,
          isAsync: true,
          hasStrings: ["judgeClickNeedUpdate res is:", "当前已是最新的版本"],
          callsMethods: ["removeRedDot", "judgeClickNeedUpdate"],
          policy: "all",
        },
      };

      const counts = {};
      for (const [name, q] of Object.entries(queries)) {
        counts[name] = H.search(q).length;
      }

      const hPos = H.inline(queries.isPositiveSticker, function (orig, id) { return true; });
      const hFaces = H.inline(queries.positiveFaces, function (orig) {
        const res = orig.call(this);
        res.unlocked = true;
        return res;
      });
      const hMenu = H.inline(queries.menuItem, function (orig) {
        return orig.call(this).filter(it => it.label !== "检查更新");
      });
      const hPosMenu = H.inline(queries.updatePosition, function (orig) {
        const menu = this.$refs.menu;
        const rawOpen = menu.open;
        menu.open = pos => rawOpen.call(menu, { x: pos.x, y: pos.y + 40 });
        try { return orig.call(this); } finally { menu.open = rawOpen; }
      });
      const hGuild = H.inline(queries.guildReplyTo, function (orig, target) {
        this.replyInfo = target;
        this.editor.focus();
      });

      let resumeRecall = null;
      const hRecall = H.inline(queries.recallMsg, async function (orig, msg) {
        const ok = await new Promise(resolve => { resumeRecall = resolve; });
        if (!ok) return "cancelled";
        return orig.call(this, msg);
      });

      let posOk = true;
      for (let i = 0; i < 2000; ++i) {
        if (!Q.qqFaceService.isPositiveSticker("1")) posOk = false;
      }
      const facesRes = Q.qqFaceStore.positiveFaces;
      const menuLabels = Q.funcMenu.menuItem.map(x => x.label);
      Q.funcMenu.updatePosition();
      Q.guildInput.replyTo({ tinyId: "other", name: "Bob" });

      const recallPromise = Q.msgServiceA.recallMsg({ msgId: "M99" });

      globalThis.__asyncVerify = {
        counts,
        posOk,
        facesUnlocked: facesRes.unlocked === true && facesRes.qqface.length === 1,
        menuLabels,
        menuY: Q.funcMenu.$refs.menu.lastPos.y,
        guildFocused: Q.guildInput.editor.focused && !Q.guildInput.editor.atInserted,
        recallPromise,
        resumeRecall,
        cleanup() { hPos.remove(); hFaces.remove(); hMenu.remove(); hPosMenu.remove(); hGuild.remove(); hRecall.remove(); },
      };
      return JSON.stringify({ counts, posOk, facesUnlocked: globalThis.__asyncVerify.facesUnlocked, menuLabels, menuY: globalThis.__asyncVerify.menuY, guildFocused: globalThis.__asyncVerify.guildFocused });
    })()
    )JS";

    {
        v8::TryCatch         tc(isolate);
        v8::Local<v8::Value> resVal;
        if (!v8::Script::Compile(context, v8::String::NewFromUtf8(isolate, kVerifyQueriesJs).ToLocalChecked())
                     .ToLocalChecked()
                     ->Run(context)
                     .ToLocal(&resVal)) {
            v8::String::Utf8Value ex(isolate, tc.Exception());
            std::cerr << "[ERR] kVerifyQueriesJs threw: " << (*ex ? *ex : "<empty>") << "\n";
            CHECK(false);
        }
        v8::String::Utf8Value sv(isolate, resVal);
        const std::string     out = *sv ? *sv : "";
        std::cout << "[INFO] QQNT 55173 Query Matrix: " << out << "\n";
        CHECK(out.contains("\"isPositiveSticker\":1"));
        CHECK(out.contains("\"getReactionById\":1"));
        CHECK(out.contains("\"parse10382\":1"));
        CHECK(out.contains("\"positiveFaces\":1"));
        CHECK(out.contains("\"panelStickers\":1"));
        CHECK(out.contains("\"panelEmojis\":1"));
        CHECK(out.contains("\"recentStickers\":2"));
        CHECK(out.contains("\"getStrategyProcessor\":1"));
        CHECK(out.contains("\"handleArkClickOpenUrl\":1"));
        CHECK(out.contains("\"handleSchemaClick\":1"));
        CHECK(out.contains("\"getReplyItems\":2"));
        CHECK(out.contains("\"guildReplyTo\":1"));
        CHECK(out.contains("\"handleWindowShake\":1"));
        CHECK(out.contains("\"recallMsg\":2"));
        CHECK(out.contains("\"addEssence\":1"));
        CHECK(out.contains("\"sendPoke\":1"));
        CHECK(out.contains("\"menuItem\":1"));
        CHECK(out.contains("\"updatePosition\":1"));
        CHECK(out.contains("\"handleUpdateClick\":2"));
        CHECK(out.contains("\"posOk\":true"));
        CHECK(out.contains("\"facesUnlocked\":true"));
        CHECK(out.contains("\"menuY\":160"));
        CHECK(out.contains("\"guildFocused\":true"));
    }

    isolate->LowMemoryNotification();
    isolate->LowMemoryNotification();
    {
        auto pVal = v8::Script::Compile(context,
                                        v8::String::NewFromUtf8Literal(isolate,
                                                                       "(globalThis.__asyncVerify.resumeRecall(true), "
                                                                       "globalThis.__asyncVerify.recallPromise)"))
                            .ToLocalChecked()
                            ->Run(context)
                            .ToLocalChecked();
        isolate->PerformMicrotaskCheckpoint();
        CHECK(pVal->IsPromise());
        auto prom = pVal.As<v8::Promise>();
        CHECK(prom->State() == v8::Promise::kFulfilled);
        v8::String::Utf8Value rsv(isolate, prom->Result());
        CHECK(std::string_view(*rsv) == "recalledA:M99");

        (void) v8::Script::Compile(context,
                                   v8::String::NewFromUtf8Literal(isolate, "globalThis.__asyncVerify.cleanup()"))
                .ToLocalChecked()
                ->Run(context);
    }

    {
        static constexpr const char* kBenchJs = R"JS(
        (() => {
            const jh = globalThis.__cloverntNativeJsHook__;
            const host = { base: 7, calc(a, b) { return this.base + a + b; } };
            host.calc(0, 0);
            const h1 = jh.inline(host.calc, function(orig, a, b) { return orig.call(this, a, b) + 1; });
            let acc = 0;
            const t0 = Date.now();
            for (let i = 0; i < 100000; ++i) {
                acc += host.calc(i & 7, 2);
            }
            const tPassMs = Date.now() - t0;
            // Transition fast->slow (2 JS detours) and back slow->fast (1 JS detour)!
            const h2 = jh.inline(host.calc, function(orig, a, b) { return orig(a + 1, b) * 2; }, { priority: 10 });
            const chainRes = host.calc(3, 2); // orig(4,2)=13 -> h1=14 -> h2=28!
            h2.remove();
            const backFastRes = host.calc(3, 2); // orig(3,2)=12 -> h1=13!
            h1.remove();
            const restoredRes = host.calc(3, 2); // 12!
            return JSON.stringify({ acc, tPassMs, chainRes, backFastRes, restoredRes });
        })()
        )JS";
        auto benchVal = v8::Script::Compile(context, v8::String::NewFromUtf8(isolate, kBenchJs).ToLocalChecked())
                                .ToLocalChecked()
                                ->Run(context)
                                .ToLocalChecked();
        v8::String::Utf8Value bsv(isolate, benchVal);
        const std::string     bout = *bsv ? *bsv : "";
        std::cout << "[BENCH] 100k JS Fast-Path Hook Calls: " << bout << "\n";
        CHECK(bout.contains("\"chainRes\":28"));
        CHECK(bout.contains("\"backFastRes\":13"));
        CHECK(bout.contains("\"restoredRes\":12"));
    }

    std::cout << "[INFO] QQNT 55173 19-Query Semantic Matrix + Async-Await GC-Safe Orig Bridge PASSED!\n";
    runtime.detachIsolate();
}

void TestMultiContextIsolation(v8::Isolate* isolate) {
    using namespace CloverNT::Core::JsHook;
    using CloverNT::Core::Subsystems::JsHookRuntime;

    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               bootCtx = v8::Context::New(isolate);
    const v8::Context::Scope bootScope(bootCtx);

    JsHookRuntime runtime;
    CHECK(runtime.ensureAttached(isolate, bootCtx, true).has_value());

    const auto ctx1 = v8::Context::New(isolate);
    const auto ctx2 = v8::Context::New(isolate);

    static constexpr const char kSharedChunkJs[] = R"JS(
        globalThis.__winCall = (function winProbe(x) {
            return Math.abs(x) + 42;
        });
        globalThis.__winCall(-1);
    )JS";
    {
        const v8::Context::Scope s1(ctx1);
        v8::Script::Compile(ctx1, v8::String::NewFromUtf8Literal(isolate, kSharedChunkJs))
                .ToLocalChecked()
                ->Run(ctx1)
                .ToLocalChecked();
    }
    {
        const v8::Context::Scope s2(ctx2);
        v8::Script::Compile(ctx2, v8::String::NewFromUtf8Literal(isolate, kSharedChunkJs))
                .ToLocalChecked()
                ->Run(ctx2)
                .ToLocalChecked();
    }

    TargetQuery qWin{};
    qWin.label        = "multiCtx.winProbe";
    qWin.arity        = 1;
    qWin.callsMethods = {"abs"};
    qWin.hasNumbers   = {42.0};
    qWin.policy       = MatchPolicy::All;

    {
        const v8::Context::Scope s1(ctx1);
        auto                     jsDetour1 =
                v8::Script::Compile(
                        ctx1, v8::String::NewFromUtf8Literal(isolate, "(function(orig, x) { return orig(x) + 1000; })"))
                        .ToLocalChecked()
                        ->Run(ctx1)
                        .ToLocalChecked()
                        .As<v8::Function>();
        auto h1 = runtime.createInlineHook(ctx1,
                                           qWin,
                                           DetourSpec{
                                                   .owner    = "ctx1.only",
                                                   .jsDetour = jsDetour1,
                                           },
                                           true);
        CHECK(h1.has_value());

        auto r1 = v8::Script::Compile(ctx1, v8::String::NewFromUtf8Literal(isolate, "globalThis.__winCall(-5)"))
                          .ToLocalChecked()
                          ->Run(ctx1)
                          .ToLocalChecked()
                          ->Int32Value(ctx1)
                          .FromJust();
        CHECK(r1 == 1047);

        {
            const v8::Context::Scope s2(ctx2);
            auto r2 = v8::Script::Compile(ctx2, v8::String::NewFromUtf8Literal(isolate, "globalThis.__winCall(-5)"))
                              .ToLocalChecked()
                              ->Run(ctx2)
                              .ToLocalChecked()
                              ->Int32Value(ctx2)
                              .FromJust();
            CHECK(r2 == 47);
        }

        std::uint64_t h2Id = 0;
        {
            const v8::Context::Scope s2(ctx2);
            auto jsDetour2 = v8::Script::Compile(ctx2,
                                                 v8::String::NewFromUtf8Literal(
                                                         isolate, "(function(orig, x) { return orig(x) + 2000; })"))
                                     .ToLocalChecked()
                                     ->Run(ctx2)
                                     .ToLocalChecked()
                                     .As<v8::Function>();
            auto h2        = runtime.createInlineHook(ctx2,
                                                      qWin,
                                                      DetourSpec{
                                                              .owner    = "ctx2.only",
                                                              .jsDetour = jsDetour2,
                                                      },
                                                      true);
            CHECK(h2.has_value());
            h2Id = *h2;

            auto r2Hooked =
                    v8::Script::Compile(ctx2, v8::String::NewFromUtf8Literal(isolate, "globalThis.__winCall(-5)"))
                            .ToLocalChecked()
                            ->Run(ctx2)
                            .ToLocalChecked()
                            ->Int32Value(ctx2)
                            .FromJust();
            CHECK(r2Hooked == 2047);
        }

        auto r1Still = v8::Script::Compile(ctx1, v8::String::NewFromUtf8Literal(isolate, "globalThis.__winCall(-5)"))
                               .ToLocalChecked()
                               ->Run(ctx1)
                               .ToLocalChecked()
                               ->Int32Value(ctx1)
                               .FromJust();
        CHECK(r1Still == 1047);

        TargetQuery qFuture{};
        qFuture.label        = "multiCtx.futureProbe";
        qFuture.arity        = 1;
        qFuture.callsMethods = {"floor"};
        qFuture.hasNumbers   = {99.0};
        qFuture.policy       = MatchPolicy::All;

        auto jsFuture1 =
                v8::Script::Compile(
                        ctx1, v8::String::NewFromUtf8Literal(isolate, "(function(orig, x) { return orig(x) + 500; })"))
                        .ToLocalChecked()
                        ->Run(ctx1)
                        .ToLocalChecked()
                        .As<v8::Function>();
        auto hf1 = runtime.createInlineHook(
                ctx1, qFuture, DetourSpec{.owner = "ctx1.future", .jsDetour = jsFuture1}, true);
        CHECK(hf1.has_value());

        static constexpr const char kFutureChunkJs[] = R"JS(
            globalThis.__futureCall = (function futureProbe(x) { return Math.floor(x) + 99; });
        )JS";
        {
            const v8::Context::Scope   s2(ctx2);
            v8::ScriptCompiler::Source csrc2(v8::String::NewFromUtf8Literal(isolate, kFutureChunkJs));
            v8::ScriptCompiler::Compile(ctx2, &csrc2, v8::ScriptCompiler::kEagerCompile)
                    .ToLocalChecked()
                    ->Run(ctx2)
                    .ToLocalChecked();
            auto rf2 =
                    v8::Script::Compile(ctx2, v8::String::NewFromUtf8Literal(isolate, "globalThis.__futureCall(1.9)"))
                            .ToLocalChecked()
                            ->Run(ctx2)
                            .ToLocalChecked()
                            ->Int32Value(ctx2)
                            .FromJust();
            CHECK(rf2 == 100);
        }
        {
            v8::ScriptCompiler::Source csrc1(v8::String::NewFromUtf8Literal(isolate, kFutureChunkJs));
            v8::ScriptCompiler::Compile(ctx1, &csrc1, v8::ScriptCompiler::kEagerCompile)
                    .ToLocalChecked()
                    ->Run(ctx1)
                    .ToLocalChecked();
            auto rf1 =
                    v8::Script::Compile(ctx1, v8::String::NewFromUtf8Literal(isolate, "globalThis.__futureCall(1.9)"))
                            .ToLocalChecked()
                            ->Run(ctx1)
                            .ToLocalChecked()
                            ->Int32Value(ctx1)
                            .FromJust();
            CHECK(rf1 == 600);
        }

        CHECK(runtime.removeResource(ctx1, *h1).has_value());
        CHECK(runtime.removeResource(ctx1, *hf1).has_value());
        auto r1After = v8::Script::Compile(ctx1, v8::String::NewFromUtf8Literal(isolate, "globalThis.__winCall(-5)"))
                               .ToLocalChecked()
                               ->Run(ctx1)
                               .ToLocalChecked()
                               ->Int32Value(ctx1)
                               .FromJust();
        CHECK(r1After == 47);
        {
            const v8::Context::Scope s2(ctx2);
            auto                     r2Still =
                    v8::Script::Compile(ctx2, v8::String::NewFromUtf8Literal(isolate, "globalThis.__winCall(-5)"))
                            .ToLocalChecked()
                            ->Run(ctx2)
                            .ToLocalChecked()
                            ->Int32Value(ctx2)
                            .FromJust();
            CHECK(r2Still == 2047);
            CHECK(runtime.removeResource(ctx2, h2Id).has_value());
            auto r2After =
                    v8::Script::Compile(ctx2, v8::String::NewFromUtf8Literal(isolate, "globalThis.__winCall(-5)"))
                            .ToLocalChecked()
                            ->Run(ctx2)
                            .ToLocalChecked()
                            ->Int32Value(ctx2)
                            .FromJust();
            CHECK(r2After == 47);
        }
        {
            TargetQuery qCross{};
            qCross.label      = "multiCtx.preloadToMain";
            qCross.arity      = 1;
            qCross.hasStrings = {"__CLOVER_PRELOAD_TO_MAIN__:"};
            qCross.policy     = MatchPolicy::All;

            auto jsCrossDetour =
                    v8::Script::Compile(ctx1,
                                        v8::String::NewFromUtf8Literal(
                                                isolate, "(function(orig, x) { return orig(x) + ':HOOKED'; })"))
                            .ToLocalChecked()
                            ->Run(ctx1)
                            .ToLocalChecked()
                            .As<v8::Function>();
            auto hCross = runtime.createInlineHook(
                    ctx1, qCross, DetourSpec{.owner = "ctx1.cross", .jsDetour = jsCrossDetour}, true);
            CHECK(hCross.has_value());

            static constexpr const char kPreloadCompiledJs[] = R"JS(
                globalThis.__preloadBoundCall = (function boundTarget(x) {
                    return "__CLOVER_PRELOAD_TO_MAIN__:" + x;
                });
            )JS";

            v8::Local<v8::UnboundScript> unbound;
            {
                const v8::Context::Scope   s2(ctx2);
                v8::ScriptCompiler::Source src(v8::String::NewFromUtf8Literal(isolate, kPreloadCompiledJs));
                CHECK(v8::ScriptCompiler::CompileUnboundScript(isolate, &src, v8::ScriptCompiler::kEagerCompile)
                              .ToLocal(&unbound));
            }

            {
                auto bound = unbound->BindToCurrentContext();
                CHECK(!bound.IsEmpty());
                CHECK(!bound->Run(ctx1).IsEmpty());
                auto                  res = v8::Script::Compile(
                                                    ctx1, v8::String::NewFromUtf8Literal(isolate, "globalThis.__preloadBoundCall(7)"))
                                                    .ToLocalChecked()
                                                    ->Run(ctx1)
                                                    .ToLocalChecked();
                v8::String::Utf8Value sv(isolate, res);
                CHECK(std::string_view(*sv) == "__CLOVER_PRELOAD_TO_MAIN__:7:HOOKED");
            }
            CHECK(runtime.removeResource(ctx1, *hCross).has_value());
        }

        {
            static constexpr const char kHotJs[] = R"JS(
                globalThis.__hotSpTarget = (function hotSpTarget(x) {
                    return "__CLOVER_HOT_SP_MARKER__:" + (x * 3 + 1);
                });
                for (let i = 0; i < 2000; ++i) {
                    globalThis.__hotSpTarget(i & 7);
                }
            )JS";
            v8::ScriptCompiler::Source  hsrc(v8::String::NewFromUtf8Literal(isolate, kHotJs));
            v8::ScriptCompiler::Compile(ctx1, &hsrc, v8::ScriptCompiler::kEagerCompile)
                    .ToLocalChecked()
                    ->Run(ctx1)
                    .ToLocalChecked();

            TargetQuery qHot{};
            qHot.label      = "hot.sparkplug";
            qHot.arity      = 1;
            qHot.hasStrings = {"__CLOVER_HOT_SP_MARKER__:"};
            qHot.policy     = MatchPolicy::All;

            auto found = runtime.search(ctx1, qHot);
            CHECK(found.has_value());
            CHECK(found->size() == 1);

            auto jsHotDetour =
                    v8::Script::Compile(ctx1,
                                        v8::String::NewFromUtf8Literal(
                                                isolate, "(function(orig, x) { return orig(x + 10) + ':SP'; })"))
                            .ToLocalChecked()
                            ->Run(ctx1)
                            .ToLocalChecked()
                            .As<v8::Function>();
            auto hHot = runtime.createInlineHook(
                    ctx1, qHot, DetourSpec{.owner = "ctx1.hot", .jsDetour = jsHotDetour}, false);
            CHECK(hHot.has_value());

            auto rHot =
                    v8::Script::Compile(ctx1, v8::String::NewFromUtf8Literal(isolate, "globalThis.__hotSpTarget(2)"))
                            .ToLocalChecked()
                            ->Run(ctx1)
                            .ToLocalChecked();
            v8::String::Utf8Value svHot(isolate, rHot);
            CHECK(std::string_view(*svHot) == "__CLOVER_HOT_SP_MARKER__:37:SP");

            CHECK(runtime.removeResource(ctx1, *hHot).has_value());
            auto rRestored =
                    v8::Script::Compile(ctx1, v8::String::NewFromUtf8Literal(isolate, "globalThis.__hotSpTarget(2)"))
                            .ToLocalChecked()
                            ->Run(ctx1)
                            .ToLocalChecked();
            v8::String::Utf8Value svRest(isolate, rRestored);
            CHECK(std::string_view(*svRest) == "__CLOVER_HOT_SP_MARKER__:7");
        }

        {
            static constexpr const char kRealmGlobalJs[] = R"JS(
                globalThis.__realmRead = (function realmRead(tag) {
                    const readInner = () => __realmGlobalName + ":" + globalThis.__realmGlobalName + ":" + tag;
                    return readInner() + "|" + __realmGlobalName;
                });
                globalThis.__realmZeroCall = (function realmZeroCall() {
                    return __realmGlobalName;
                });
            )JS";
            {
                v8::Script::Compile(ctx1,
                                    v8::String::NewFromUtf8Literal(isolate, "globalThis.__realmGlobalName = 'CTX1';"))
                        .ToLocalChecked()
                        ->Run(ctx1)
                        .ToLocalChecked();
                v8::Script::Compile(ctx1, v8::String::NewFromUtf8Literal(isolate, kRealmGlobalJs))
                        .ToLocalChecked()
                        ->Run(ctx1)
                        .ToLocalChecked();
            }
            {
                const v8::Context::Scope s2(ctx2);
                v8::Script::Compile(ctx2,
                                    v8::String::NewFromUtf8Literal(isolate, "globalThis.__realmGlobalName = 'CTX2';"))
                        .ToLocalChecked()
                        ->Run(ctx2)
                        .ToLocalChecked();
                v8::Script::Compile(ctx2, v8::String::NewFromUtf8Literal(isolate, kRealmGlobalJs))
                        .ToLocalChecked()
                        ->Run(ctx2)
                        .ToLocalChecked();
            }

            TargetQuery qRealm{};
            qRealm.label        = "multiCtx.realmRead";
            qRealm.arity        = 1;
            qRealm.hasStrings   = {"|"};
            qRealm.callsMethods = {};
            qRealm.policy       = MatchPolicy::All;

            TargetQuery qRealmZero{};
            qRealmZero.label     = "multiCtx.realmZeroCall";
            qRealmZero.arity     = 0;
            qRealmZero.policy    = MatchPolicy::All;
            qRealmZero.irPattern = {
                    IrPatternStep{.kind = IrKind::GetGlobal, .strArg = "__realmGlobalName"},
                    IrPatternStep::Wildcard(0, 4),
                    IrPatternStep{.kind = IrKind::Return},
            };

            auto d1  = v8::Script::Compile(ctx1,
                                           v8::String::NewFromUtf8Literal(
                                                   isolate, "(function(orig, t) { return 'D1:' + orig(t); })"))
                               .ToLocalChecked()
                               ->Run(ctx1)
                               .ToLocalChecked()
                               .As<v8::Function>();
            auto dz1 = v8::Script::Compile(
                               ctx1,
                               v8::String::NewFromUtf8Literal(isolate, "(function(orig) { return 'Z1:' + orig(); })"))
                               .ToLocalChecked()
                               ->Run(ctx1)
                               .ToLocalChecked()
                               .As<v8::Function>();

            std::vector<JsHookRuntime::BatchInlineHookRequest> req1;
            req1.push_back({qRealm, DetourSpec{.owner = "ctx1.realm", .jsDetour = d1}, true});
            req1.push_back({qRealmZero, DetourSpec{.owner = "ctx1.realm", .jsDetour = dz1}, true});
            auto ids1 = runtime.createInlineHooksBatch(ctx1, req1);
            CHECK(ids1.has_value());
            CHECK(ids1->size() == 2);

            for (int i = 0; i < 300; ++i) {
                auto v = v8::Script::Compile(ctx1,
                                             v8::String::NewFromUtf8Literal(isolate, "globalThis.__realmRead('A')"))
                                 .ToLocalChecked()
                                 ->Run(ctx1)
                                 .ToLocalChecked();
                v8::String::Utf8Value sv(isolate, v);
                CHECK(std::string_view(*sv) == "D1:CTX1:CTX1:A|CTX1");

                auto vz = v8::Script::Compile(ctx1,
                                              v8::String::NewFromUtf8Literal(isolate, "globalThis.__realmZeroCall()"))
                                  .ToLocalChecked()
                                  ->Run(ctx1)
                                  .ToLocalChecked();
                v8::String::Utf8Value svz(isolate, vz);
                CHECK(std::string_view(*svz) == "Z1:CTX1");
            }

            const auto stBeforeCtx2 = runtime.status();

            {
                const v8::Context::Scope s2(ctx2);
                auto                     v2Pass = v8::Script::Compile(
                                                          ctx2, v8::String::NewFromUtf8Literal(isolate, "globalThis.__realmRead('P')"))
                                                          .ToLocalChecked()
                                                          ->Run(ctx2)
                                                          .ToLocalChecked();
                v8::String::Utf8Value    sv2p(isolate, v2Pass);
                CHECK(std::string_view(*sv2p) == "CTX2:CTX2:P|CTX2");

                auto                  vz2Pass = v8::Script::Compile(
                                                        ctx2, v8::String::NewFromUtf8Literal(isolate, "globalThis.__realmZeroCall()"))
                                                        .ToLocalChecked()
                                                        ->Run(ctx2)
                                                        .ToLocalChecked();
                v8::String::Utf8Value svz2p(isolate, vz2Pass);
                CHECK(std::string_view(*svz2p) == "CTX2");

                // Now batch-hook the SAME already-hooked SFIs in ctx2!
                auto d2  = v8::Script::Compile(ctx2,
                                               v8::String::NewFromUtf8Literal(
                                                       isolate, "(function(orig, t) { return 'D2:' + orig(t); })"))
                                   .ToLocalChecked()
                                   ->Run(ctx2)
                                   .ToLocalChecked()
                                   .As<v8::Function>();
                auto dz2 = v8::Script::Compile(ctx2,
                                               v8::String::NewFromUtf8Literal(
                                                       isolate, "(function(orig) { return 'Z2:' + orig(); })"))
                                   .ToLocalChecked()
                                   ->Run(ctx2)
                                   .ToLocalChecked()
                                   .As<v8::Function>();

                std::vector<JsHookRuntime::BatchInlineHookRequest> req2;
                req2.push_back({qRealm, DetourSpec{.owner = "ctx2.realm", .jsDetour = d2}, true});
                req2.push_back({qRealmZero, DetourSpec{.owner = "ctx2.realm", .jsDetour = dz2}, true});
                auto ids2 = runtime.createInlineHooksBatch(ctx2, req2);
                CHECK(ids2.has_value());
                CHECK(ids2->size() == 2);

                for (int i = 0; i < 100; ++i) {
                    auto                  v2 = v8::Script::Compile(
                                                       ctx2, v8::String::NewFromUtf8Literal(isolate, "globalThis.__realmRead('B')"))
                                                       .ToLocalChecked()
                                                       ->Run(ctx2)
                                                       .ToLocalChecked();
                    v8::String::Utf8Value sv2(isolate, v2);
                    CHECK(std::string_view(*sv2) == "D2:CTX2:CTX2:B|CTX2");

                    auto                  vz2 = v8::Script::Compile(
                                                        ctx2, v8::String::NewFromUtf8Literal(isolate, "globalThis.__realmZeroCall()"))
                                                        .ToLocalChecked()
                                                        ->Run(ctx2)
                                                        .ToLocalChecked();
                    v8::String::Utf8Value svz2(isolate, vz2);
                    CHECK(std::string_view(*svz2) == "Z2:CTX2");
                }

                runtime.clearContextResources(ctx2);

                auto                  v2After = v8::Script::Compile(
                                                        ctx2, v8::String::NewFromUtf8Literal(isolate, "globalThis.__realmRead('C')"))
                                                        .ToLocalChecked()
                                                        ->Run(ctx2)
                                                        .ToLocalChecked();
                v8::String::Utf8Value sv2a(isolate, v2After);
                CHECK(std::string_view(*sv2a) == "CTX2:CTX2:C|CTX2");
            }

            const auto stAfterCtx2 = runtime.status();
            CHECK(stAfterCtx2.activeDetours == stBeforeCtx2.activeDetours);
            CHECK(stAfterCtx2.activeWatches == stBeforeCtx2.activeWatches);

            auto v1Still =
                    v8::Script::Compile(ctx1, v8::String::NewFromUtf8Literal(isolate, "globalThis.__realmRead('D')"))
                            .ToLocalChecked()
                            ->Run(ctx1)
                            .ToLocalChecked();
            v8::String::Utf8Value sv1s(isolate, v1Still);
            CHECK(std::string_view(*sv1s) == "D1:CTX1:CTX1:D|CTX1");

            runtime.clearPluginResources(ctx1, "ctx1.realm");
            auto v1Final =
                    v8::Script::Compile(ctx1, v8::String::NewFromUtf8Literal(isolate, "globalThis.__realmRead('E')"))
                            .ToLocalChecked()
                            ->Run(ctx1)
                            .ToLocalChecked();
            v8::String::Utf8Value sv1f(isolate, v1Final);
            CHECK(std::string_view(*sv1f) == "CTX1:CTX1:E|CTX1");
        }
    }
    std::cout << "[INFO] Multi-Context Isolation (2 v8::Contexts sharing 1 Isolate + CompilationCache + Future Watch + "
                 "Cross-Context Bind/Run + Sparkplug Hot Hook + Per-Context FeedbackVector + clearContextResources) "
                 "PASSED!\n";
    runtime.detachIsolate();
}

void TestBatchInlineHookAndSimd(v8::Isolate* isolate) {
    using namespace CloverNT::Core::JsHook;
    using CloverNT::Core::Subsystems::JsHookRuntime;

    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               context = v8::Context::New(isolate);
    const v8::Context::Scope contextScope(context);

    JsHookRuntime runtime;
    CHECK(runtime.ensureAttached(isolate, context, true).has_value());

    for (int i = 0; i < 300; ++i) {
        const std::string src = std::format("(function mod_{0}() {{ const cfg = {{ tag: 'noise_tag_{0}', idx: {0} }}; "
                                            "function helperA(x) {{ return x + cfg.idx; }} "
                                            "function helperB(o) {{ return o && o.has ? o.has(cfg.tag) : false; }} "
                                            "return [helperA, helperB]; }})();",
                                            i);
        v8::ScriptCompiler::Source csrc(v8::String::NewFromUtf8(isolate, src.c_str()).ToLocalChecked());
        v8::ScriptCompiler::Compile(context, &csrc, v8::ScriptCompiler::kEagerCompile)
                .ToLocalChecked()
                ->Run(context)
                .ToLocalChecked();
    }

    static constexpr const char kTargetsJs[] = R"JS(
        globalThis.__batch = (function() {
            const set = new Set(["100", "200"]);
            function enclosingChildA() { return "batch-child-marker/default_config.json"; }
            function isHotPositive(id) {
                let acc = 0;
                for (let k = 0; k < 6; ++k) acc += k;
                return acc >= 0 && set.has(String(id));
            }
            function readBoilerplateCfg(v) {
                const meta = { specialKey: "__CLOVER_BATCH_BP_VAL__", extra: v };
                return meta.specialKey + ":" + meta.extra;
            }
            function dupA() { return "__CLOVER_DUP_BATCH__"; }
            function dupB() { return "__CLOVER_DUP_BATCH__"; }
            for (let i = 0; i < 4000; ++i) {
                isHotPositive(i & 1 ? "100" : "999");
            }
            readBoilerplateCfg("init");
            return { enclosingChildA, isHotPositive, readBoilerplateCfg, dupA, dupB };
        })();
    )JS";
    {
        v8::ScriptCompiler::Source csrc(v8::String::NewFromUtf8Literal(isolate, kTargetsJs));
        v8::ScriptCompiler::Compile(context, &csrc, v8::ScriptCompiler::kEagerCompile)
                .ToLocalChecked()
                ->Run(context)
                .ToLocalChecked();
    }

    auto jhObj = CreateJsHookV8Object(isolate, context, &runtime, "batch.test").ToLocalChecked();
    (void) context->Global()->CreateDataProperty(
            context, v8::String::NewFromUtf8Literal(isolate, "__jhBatch__"), jhObj);

    const auto                  t0            = std::chrono::steady_clock::now();
    static constexpr const char kRunBatchJs[] = R"JS(
        (function() {
            const handles = __jhBatch__.inlineBatch([
                {
                    target: {
                        label: "batch.hotRelational",
                        arity: 1,
                        callsMethods: ["has"],
                        enclosing: {
                            hasChildren: [{ hasStrings: ["batch-child-marker/default_config.json"] }]
                        },
                        policy: "all"
                    },
                    detour(orig, id) {
                        return id === "force" ? true : orig(id);
                    }
                },
                {
                    target: {
                        label: "batch.boilerplate",
                        arity: 1,
                        hasStrings: ["__CLOVER_BATCH_BP_VAL__"],
                        hasObjectShapes: [["specialKey", "extra"]],
                        policy: "unique"
                    },
                    detour(orig, v) {
                        return "BP(" + orig(v) + ")";
                    }
                },
                {
                    target: {
                        label: "batch.futureWatch",
                        arity: 1,
                        hasStrings: ["__CLOVER_BATCH_FUTURE__:"],
                        policy: "all"
                    },
                    detour(orig, v) {
                        return orig(v) + ":WATCHED";
                    }
                }
            ]);

            // Verify atomic rollback when a batch entry violates Unique policy.
            let rollbackThrew = false;
            try {
                __jhBatch__.inlineBatch([
                    {
                        target: { label: "ok", arity: 1, hasStrings: ["__CLOVER_BATCH_BP_VAL__"], policy: "unique" },
                        detour(orig, v) { return "SHOULD_NOT_INSTALL:" + orig(v); }
                    },
                    {
                        target: { label: "badDup", hasStrings: ["__CLOVER_DUP_BATCH__"], policy: "unique" },
                        detour(orig) { return orig(); }
                    }
                ]);
            } catch (e) {
                rollbackThrew = String(e.message || e).includes("Unique=1");
            }

            globalThis.__batchHandles = handles;
            return JSON.stringify({
                count: handles.length,
                hotForce: __batch.isHotPositive("force"),
                hotReal: __batch.isHotPositive("100"),
                hotMiss: __batch.isHotPositive("999"),
                bp: __batch.readBoilerplateCfg("ok"),
                rollbackThrew
            });
        })()
    )JS";
    auto       resVal    = v8::Script::Compile(context, v8::String::NewFromUtf8Literal(isolate, kRunBatchJs))
                                   .ToLocalChecked()
                                   ->Run(context)
                                   .ToLocalChecked();
    const auto elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

    v8::String::Utf8Value sv(isolate, resVal);
    const std::string     out = *sv ? *sv : "";
    CHECK(out.contains("\"count\":3"));
    CHECK(out.contains("\"hotForce\":true"));
    CHECK(out.contains("\"hotReal\":true"));
    CHECK(out.contains("\"hotMiss\":false"));
    CHECK(out.contains("\"bp\":\"BP(__CLOVER_BATCH_BP_VAL__:ok)\""));
    CHECK(out.contains("\"rollbackThrew\":true"));

    {
        v8::ScriptCompiler::Source fsrc(v8::String::NewFromUtf8Literal(
                isolate,
                "globalThis.__batchFutureRes = (function fut(v){ return '__CLOVER_BATCH_FUTURE__:' + v; })('go');"));
        v8::ScriptCompiler::Compile(context, &fsrc, v8::ScriptCompiler::kEagerCompile)
                .ToLocalChecked()
                ->Run(context)
                .ToLocalChecked();
        auto futVal = context->Global()
                              ->Get(context, v8::String::NewFromUtf8Literal(isolate, "__batchFutureRes"))
                              .ToLocalChecked();
        v8::String::Utf8Value fsv(isolate, futVal);
        CHECK(std::string_view(*fsv) == "__CLOVER_BATCH_FUTURE__:go:WATCHED");
    }

    {
        auto afterRm = v8::Script::Compile(context,
                                           v8::String::NewFromUtf8Literal(
                                                   isolate,
                                                   "(__batchHandles.forEach(h => h.remove()), JSON.stringify({"
                                                   "hotForce: __batch.isHotPositive('force'),"
                                                   "bp: __batch.readBoilerplateCfg('ok')"
                                                   "}))"))
                               .ToLocalChecked()
                               ->Run(context)
                               .ToLocalChecked();
        v8::String::Utf8Value asv(isolate, afterRm);
        const std::string     aout = *asv ? *asv : "";
        CHECK(aout.contains("\"hotForce\":false"));
        CHECK(aout.contains("\"bp\":\"__CLOVER_BATCH_BP_VAL__:ok\""));
    }

    std::cout << std::format(
            "[INFO] Batch InlineHook + AVX2/SSE2 SIMD + Relational + Boilerplate + Atomic Rollback (300 scripts) "
            "PASSED in {:.2f} ms!\n",
            elapsedMs);
    runtime.detachIsolate();
}

void TestZeroFeedbackCallJsRuntimeAndSparkplug(v8::Isolate* isolate) {
    using namespace CloverNT::Core::JsHook;
    using CloverNT::Core::Subsystems::JsHookRuntime;

    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               context = v8::Context::New(isolate);
    const v8::Context::Scope contextScope(context);

    JsHookRuntime runtime;
    CHECK(runtime.ensureAttached(isolate, context, false).has_value());

    const auto* abi = runtime.abi();
    const auto* tbl = runtime.ignitionTable();
    CHECK(abi != nullptr && abi->valid);
    CHECK(tbl != nullptr && tbl->isValid());
    CHECK(tbl->canEmitZeroFeedbackCall());
    CHECK(tbl->reflectApplyContextIndex() > 0);
    CHECK(tbl->arrayFunctionContextIndex() > 0);
    CHECK(tbl->reflectApplyContextIndex() != tbl->arrayFunctionContextIndex());

    auto evalJs = [&](const char* code) -> v8::Local<v8::Value> {
        v8::ScriptCompiler::Source src(v8::String::NewFromUtf8(isolate, code).ToLocalChecked());
        return v8::ScriptCompiler::Compile(context, &src, v8::ScriptCompiler::kEagerCompile)
                .ToLocalChecked()
                ->Run(context)
                .ToLocalChecked();
    };

    auto bag = evalJs(R"JS(
        (function() {
            function noCallAdd(a, b) { return a + b; }
            const noCallArrow = (x) => x * 3 + 1;
            function NoCallCtor(v) { this.v = v + 1; }
            function makeNoCallClosure(k) { return function(x) { return x + k; }; }
            const nc1 = makeNoCallClosure(10);
            const nc2 = makeNoCallClosure(20);
            // Warm up so V8 allocates FeedbackVectors with non-call slots before hooking!
            for (let i = 0; i < 64; ++i) {
                noCallAdd(i, 1);
                noCallArrow(i);
                new NoCallCtor(i);
                nc1(i);
                nc2(i);
            }
            // Big >5KB Sparkplug target
            const bigSp = new Function("p0",
                "let s = p0 | 0; " +
                Array.from({ length: 650 }, (_, i) => "s = (s + " + ((i & 7) + 1) + ") | 0;").join("") +
                " return s;");
            for (let i = 0; i < 600; ++i) bigSp(i & 1);
            return { noCallAdd, noCallArrow, NoCallCtor, nc1, nc2, bigSp };
        })()
    )JS")
                       .As<v8::Object>();

    auto getFn = [&](const char* k) {
        return bag->Get(context, v8::String::NewFromUtf8(isolate, k).ToLocalChecked())
                .ToLocalChecked()
                .As<v8::Function>();
    };
    const auto fnAdd   = getFn("noCallAdd");
    const auto fnArrow = getFn("noCallArrow");
    const auto fnCtor  = getFn("NoCallCtor");
    const auto fnNc1   = getFn("nc1");
    const auto fnNc2   = getFn("nc2");
    const auto fnBigSp = getFn("bigSp");

    const auto spReport = runtime.inspectFunction(context, fnBigSp);
    CHECK(spReport.has_value());
    CHECK(spReport->ir.bytecodeSize > 4096);

    auto jsDetourAdd = evalJs("(function(orig, a, b) { return orig(a, b) + 1000; })").As<v8::Function>();
    auto jsDetourArr = evalJs("(function(orig, x) { return orig(x) * 2; })").As<v8::Function>();
    auto jsDetourCtr =
            evalJs("(function(orig, v) { const o = orig(v + 5); o.hooked = true; return o; })").As<v8::Function>();
    auto jsDetourCls = evalJs("(function(orig, x) { return orig(x) + 1; })").As<v8::Function>();
    auto jsDetourSp  = evalJs("(function(orig, x) { return orig(x) + 7; })").As<v8::Function>();

    auto hAdd = runtime.createInlineHook(context, fnAdd, {.owner = "zfb", .jsDetour = jsDetourAdd});
    auto hArr = runtime.createInlineHook(context, fnArrow, {.owner = "zfb", .jsDetour = jsDetourArr});
    auto hCtr = runtime.createInlineHook(context, fnCtor, {.owner = "zfb", .jsDetour = jsDetourCtr});
    auto hCls = runtime.createInlineHook(context, fnNc1, {.owner = "zfb", .jsDetour = jsDetourCls});
    auto hSp  = runtime.createInlineHook(context, fnBigSp, {.owner = "zfb", .jsDetour = jsDetourSp});
    CHECK(hAdd.has_value());
    CHECK(hArr.has_value());
    CHECK(hCtr.has_value());
    CHECK(hCls.has_value());
    CHECK(hSp.has_value());

    (void) context->Global()->CreateDataProperty(context, v8::String::NewFromUtf8Literal(isolate, "__zfbBag"), bag);
    auto                  verifyRes = evalJs(R"JS(
        (function() {
            const origArray = globalThis.Array;
            const origReflect = globalThis.Reflect;
            try {
                globalThis.Array = function() { throw new Error("TAMPERED_ARRAY"); };
                globalThis.Reflect = { apply() { throw new Error("TAMPERED_REFLECT"); } };
                const b = __zfbBag;
                const a0 = b.noCallAdd(3, 4);
                const r0 = b.noCallArrow(5);
                const c0 = new b.NoCallCtor(10);
                const k1 = b.nc1(2);
                const k2 = b.nc2(2);
                let spSum = 0;
                for (let i = 0; i < 200; ++i) {
                    if (b.noCallAdd(i, 1) !== i + 1001) throw new Error("loop mismatch");
                    spSum = b.bigSp(1);
                }
                return JSON.stringify({ a0, r0, cv: c0.v, ch: c0.hooked, ci: c0 instanceof b.NoCallCtor, k1, k2, spOk: spSum > 0 });
            } finally {
                globalThis.Array = origArray;
                globalThis.Reflect = origReflect;
            }
        })()
    )JS");
    v8::String::Utf8Value vsv(isolate, verifyRes);
    const std::string     vout = *vsv ? *vsv : "";
    CHECK(vout.contains("\"a0\":1007"));
    CHECK(vout.contains("\"r0\":32"));
    CHECK(vout.contains("\"cv\":16"));
    CHECK(vout.contains("\"ch\":true"));
    CHECK(vout.contains("\"ci\":true"));
    CHECK(vout.contains("\"k1\":13"));
    CHECK(vout.contains("\"k2\":23"));
    CHECK(vout.contains("\"spOk\":true"));

    runtime.clearPluginResources(context, "zfb");
    std::cout << std::format(
            "[INFO] Zero-Feedback CallJSRuntime trampoline (arrayIdx={}, reflectApplyIdx={}, codeBcOff={}) + "
            "Sparkplug >5KB PASSED!\n",
            tbl->arrayFunctionContextIndex(),
            tbl->reflectApplyContextIndex(),
            abi->codeBytecodeFieldOffset);
    runtime.detachIsolate();
}

void TestCppInlineStyleErgonomics(v8::Isolate* isolate) {
    namespace JH = CloverNT::JsHook;
    using CloverNT::Core::Subsystems::JsHookRuntime;

    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               context = v8::Context::New(isolate);
    const v8::Context::Scope contextScope(context);

    JsHookRuntime runtime;
    CHECK(runtime.ensureAttached(isolate, context, true).has_value());

    auto evalJs = [&](const char* code) -> v8::Local<v8::Value> {
        v8::ScriptCompiler::Source src(v8::String::NewFromUtf8(isolate, code).ToLocalChecked());
        return v8::ScriptCompiler::Compile(context, &src, v8::ScriptCompiler::kEagerCompile)
                .ToLocalChecked()
                ->Run(context)
                .ToLocalChecked();
    };

    auto bag = evalJs(R"JS(
        (function() {
            function addTwo(a, b) { return a + b; }
            function formatTag(s) { return "__ERGO_TAG__:" + s; }
            function getLabel() { return "__ERGO_PATCH_OLD__"; }
            const holder = {
                bias: 100,
                calc(x) { return this.bias + x; }
            };
            addTwo(1, 2);
            formatTag("a");
            getLabel();
            holder.calc(1);
            return { addTwo, formatTag, getLabel, holder };
        })()
    )JS")
                       .As<v8::Object>();

    auto getProp = [&](const char* k) {
        return bag->Get(context, v8::String::NewFromUtf8(isolate, k).ToLocalChecked()).ToLocalChecked();
    };
    const auto fnAdd   = getProp("addTwo").As<v8::Function>();
    const auto fnFmt   = getProp("formatTag").As<v8::Function>();
    const auto fnLabel = getProp("getLabel").As<v8::Function>();
    const auto holder  = getProp("holder").As<v8::Object>();
    const auto fnCalc =
            holder->Get(context, v8::String::NewFromUtf8Literal(isolate, "calc")).ToLocalChecked().As<v8::Function>();
    auto altRecv = evalJs("({ bias: 500 })").As<v8::Object>();

    auto hExplicit = JH::Inline::Create<int(int, int)>(fnAdd, [](auto& orig, int a, int b) { return orig(a + 10, b); });
    CHECK(hExplicit.has_value());
    {
        v8::Local<v8::Value> args[2] = {v8::Integer::New(isolate, 2), v8::Integer::New(isolate, 3)};
        CHECK(fnAdd->Call(context, v8::Undefined(isolate), 2, args).ToLocalChecked()->Int32Value(context).FromJust() ==
              15);
    }

    auto hDeduced =
            JH::Inline::Create(fnAdd, [](auto& orig, int a, int b) -> int { return orig(a, b * 2); }, {.priority = 10});
    CHECK(hDeduced.has_value());
    {
        v8::Local<v8::Value> args[2] = {v8::Integer::New(isolate, 2), v8::Integer::New(isolate, 3)};
        CHECK(fnAdd->Call(context, v8::Undefined(isolate), 2, args).ToLocalChecked()->Int32Value(context).FromJust() ==
              18);
    }

    auto qFmt = JH::Target::Query("ergo.formatTag").arity(1).hasString("__ERGO_TAG__:");
    auto hFmt = JH::Inline::Create(qFmt, [](JH::OriginalFunction<std::string(std::string)>& orig, std::string s) {
        return orig("[" + s + "]");
    });
    CHECK(hFmt.has_value());
    {
        v8::Local<v8::Value>  arg = v8::String::NewFromUtf8Literal(isolate, "hi");
        v8::String::Utf8Value sv(isolate, fnFmt->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked());
        CHECK(std::string_view(*sv) == "__ERGO_TAG__:[hi]");
    }

    auto hThis = JH::Inline::Create<int(int)>(fnCalc, [&](auto& orig, int x) { return orig.withThis(altRecv, x + 1); });
    CHECK(hThis.has_value());
    {
        v8::Local<v8::Value> arg = v8::Integer::New(isolate, 7);
        CHECK(fnCalc->Call(context, holder, 1, &arg).ToLocalChecked()->Int32Value(context).FromJust() == 508);
    }

    auto qLabel = JH::Target::Query("ergo.getLabel").arity(0).hasString("__ERGO_PATCH_OLD__");
    auto hits   = JH::Search(qLabel);
    CHECK(hits.has_value() && hits->size() == 1);
    auto rep = JH::Inspect(fnLabel);
    CHECK(rep.has_value() && !rep->irText.empty());
    auto repQ = JH::Inspect(qLabel);
    CHECK(repQ.has_value() && repQ->signatureIsUnique);

    {
        const CloverNT::Plugin::ScopedOwnerPlugin ownerGuard("ErgoPlugin#core");
        auto                                      p =
                JH::Patch::Create(qLabel, JH::PatchBuilder().replaceString("__ERGO_PATCH_OLD__", "__ERGO_PATCH_NEW__"));
        CHECK(p.has_value());
        (void) p->release();
    }
    {
        v8::String::Utf8Value sv(isolate, fnLabel->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocalChecked());
        CHECK(std::string_view(*sv) == "__ERGO_PATCH_NEW__");
    }
    runtime.clearPluginResources("ErgoPlugin#core");
    {
        v8::String::Utf8Value sv(isolate, fnLabel->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocalChecked());
        CHECK(std::string_view(*sv) == "__ERGO_PATCH_OLD__");
    }

    (void) hThis->remove();
    (void) hFmt->remove();
    (void) hDeduced->remove();
    (void) hExplicit->remove();
    std::cout << "[INFO] C++ Inline-Style JsHook Ergonomics (No Context / No Owner / Auto-Deduction / ScopedOwner) "
                 "PASSED!\n";
    runtime.detachIsolate();
}

void TestDeoptAndRuntimeReoptimization(v8::Isolate* isolate, v8::Platform* platform) {
    namespace JH = CloverNT::JsHook;
    using namespace CloverNT::Core::JsHook;
    using CloverNT::Core::Subsystems::JsHookRuntime;

    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               context = v8::Context::New(isolate);
    const v8::Context::Scope contextScope(context);

    JsHookRuntime runtime;
    CHECK(runtime.ensureAttached(isolate, context, true).has_value());
    const auto* abi = runtime.abi();
    CHECK(abi != nullptr && abi->valid);
    CHECK(abi->feedbackCellInterruptBudgetOffset >= 0);
    CHECK(abi->initialFeedbackCellInterruptBudget > 0);
    CHECK(abi->canFastScanDispatchTable());

    auto evalJs = [&](const char* code) -> v8::Local<v8::Value> {
        v8::ScriptCompiler::Source src(v8::String::NewFromUtf8(isolate, code).ToLocalChecked());
        return v8::ScriptCompiler::Compile(context, &src, v8::ScriptCompiler::kEagerCompile)
                .ToLocalChecked()
                ->Run(context)
                .ToLocalChecked();
    };

    auto bag = evalJs(R"JS(
        (function() {
            function helperInc(v) { return v + 1; }
            function hotInlineTarget(x) {
                return helperInc(x * 2) + 3;
            }
            function hotInlineCaller(n) {
                let s = 0;
                for (let i = 0; i < n; ++i) {
                    s += hotInlineTarget(i & 7);
                }
                return s;
            }

            function hotPatchTarget(x) {
                const k = 7;
                return (x * 3) + k;
            }
            function hotPatchCaller(n) {
                let s = 0;
                for (let i = 0; i < n; ++i) {
                    s += hotPatchTarget(i & 7);
                }
                return s;
            }

            function tinyInlinedCallee(x) {
                return x + 111111;
            }
            function tinyInliningCaller(n) {
                let s = 0;
                for (let i = 0; i < n; ++i) {
                    s += tinyInlinedCallee(i & 3);
                }
                return s;
            }

            for (let k = 0; k < 4000; ++k) {
                hotInlineTarget(k & 7);
                hotInlineCaller(50);
                hotPatchTarget(k & 7);
                hotPatchCaller(50);
                tinyInliningCaller(50);
            }
            return { hotInlineTarget, hotInlineCaller, hotPatchTarget, hotPatchCaller, tinyInlinedCallee, tinyInliningCaller };
        })()
    )JS")
                       .As<v8::Object>();

    auto getFn = [&](const char* k) {
        return bag->Get(context, v8::String::NewFromUtf8(isolate, k).ToLocalChecked())
                .ToLocalChecked()
                .As<v8::Function>();
    };
    const auto fnHotInline       = getFn("hotInlineTarget");
    const auto fnHotInlineCaller = getFn("hotInlineCaller");
    const auto fnHotPatch        = getFn("hotPatchTarget");
    const auto fnHotPatchCaller  = getFn("hotPatchCaller");
    const auto fnTinyCaller      = getFn("tinyInliningCaller");

    auto callInt1 = [&](const v8::Local<v8::Function> fn, const int argVal) -> int {
        const v8::HandleScope hs(isolate);
        v8::Local<v8::Value>  arg = v8::Integer::New(isolate, argVal);
        return fn->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked()->Int32Value(context).FromJust();
    };

    auto isBaselineOrJit = [&](const v8::Local<v8::Function> fn) -> bool {
        const auto fnAddr = V8AbiLayout::unwrapLocal(fn);
        return abi->isJsFunctionJitCompiled(fnAddr) ||
               abi->isSfiCompiledToBaselineOrJit(abi->readJsFunctionSfi(fnAddr));
    };

    auto waitForTierUp = [&](auto&& step, auto&& ready) -> bool {
        while (v8::platform::PumpMessageLoop(platform, isolate, v8::platform::MessageLoopBehavior::kDoNotWait)) {}
        if (ready()) {
            return true;
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        for (int round = 0; round < 500; ++round) {
            step();
            while (v8::platform::PumpMessageLoop(platform, isolate, v8::platform::MessageLoopBehavior::kDoNotWait)) {}
            if (ready()) {
                return true;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return ready();
    };

    CHECK(waitForTierUp(
            [&] {
                for (int k = 0; k < 256; ++k) {
                    (void) callInt1(fnHotInline, k & 7);
                    (void) callInt1(fnHotPatch, k & 7);
                    if (k < 64) {
                        (void) callInt1(fnHotInlineCaller, 16);
                        (void) callInt1(fnHotPatchCaller, 16);
                        (void) callInt1(fnTinyCaller, 16);
                    }
                }
            },
            [&] {
                return abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotInline)) &&
                       abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotInlineCaller)) &&
                       abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotPatch)) &&
                       abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotPatchCaller)) &&
                       abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnTinyCaller));
            }));

    const auto tInlineStart = std::chrono::steady_clock::now();
    auto       hInline      = JH::Inline::Create(fnHotInline, [](auto& orig, int x) -> int { return orig(x) + 100; });
    const auto inlineMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tInlineStart).count();
    CHECK(hInline.has_value());
    CHECK(inlineMs < 250.0);

    CHECK(!abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotInline)));
    CHECK(!abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotInlineCaller)));
    CHECK(callInt1(fnHotInline, 5) == 114);
    CHECK(callInt1(fnHotInlineCaller, 4) == (104 + 106 + 108 + 110));

    CHECK(waitForTierUp(
            [&] {
                for (int k = 0; k < 512; ++k) {
                    CHECK(callInt1(fnHotInline, k & 7) == ((k & 7) * 2 + 4 + 100));
                    if (k < 128) {
                        CHECK(callInt1(fnHotInlineCaller, 8) == 888);
                    }
                }
            },
            [&] {
                return isBaselineOrJit(fnHotInline) &&
                       abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotInlineCaller));
            }));

    isolate->LowMemoryNotification();
    isolate->LowMemoryNotification();
    isolate->LowMemoryNotification();
    CHECK(isBaselineOrJit(fnHotInline));
    CHECK(callInt1(fnHotInline, 5) == 114);
    CHECK(callInt1(fnHotInlineCaller, 8) == 888);

    const auto tRemoveStart = std::chrono::steady_clock::now();
    CHECK(hInline->remove().has_value());
    const auto removeMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tRemoveStart).count();
    CHECK(removeMs < 250.0);
    std::println("[BENCH] Zero-GC JSDispatchTable hot deopt: inline={:.3f}ms, remove={:.3f}ms", inlineMs, removeMs);
    CHECK(!abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotInline)));
    CHECK(!abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotInlineCaller)));
    CHECK(callInt1(fnHotInline, 5) == 14);
    CHECK(callInt1(fnHotInlineCaller, 8) == 88);
    CHECK(waitForTierUp(
            [&] {
                for (int k = 0; k < 512; ++k) {
                    CHECK(callInt1(fnHotInline, k & 7) == ((k & 7) * 2 + 4));
                    if (k < 128) {
                        CHECK(callInt1(fnHotInlineCaller, 8) == 88);
                    }
                }
            },
            [&] {
                return abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotInline)) &&
                       abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotInlineCaller));
            }));

    auto hPatch = JH::Patch::Create(fnHotPatch, JH::PatchBuilder().replaceNumber(7.0, 100.0));
    CHECK(hPatch.has_value());

    CHECK(!abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotPatch)));
    CHECK(!abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotPatchCaller)));
    CHECK(callInt1(fnHotPatch, 4) == 112);
    CHECK(callInt1(fnHotPatchCaller, 4) == (100 + 103 + 106 + 109));

    CHECK(waitForTierUp(
            [&] {
                for (int k = 0; k < 512; ++k) {
                    CHECK(callInt1(fnHotPatch, k & 7) == ((k & 7) * 3 + 100));
                    if (k < 128) {
                        CHECK(callInt1(fnHotPatchCaller, 4) == 418);
                    }
                }
            },
            [&] {
                return abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotPatch)) &&
                       abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotPatchCaller));
            }));

    isolate->LowMemoryNotification();
    isolate->LowMemoryNotification();
    isolate->LowMemoryNotification();
    CHECK(isBaselineOrJit(fnHotPatch));
    CHECK(callInt1(fnHotPatch, 4) == 112);
    CHECK(callInt1(fnHotPatchCaller, 4) == 418);

    CHECK(hPatch->remove().has_value());
    CHECK(!abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotPatch)));
    CHECK(callInt1(fnHotPatch, 4) == 19);
    CHECK(callInt1(fnHotPatchCaller, 4) == (7 + 10 + 13 + 16));
    CHECK(waitForTierUp(
            [&] {
                for (int k = 0; k < 512; ++k) {
                    CHECK(callInt1(fnHotPatch, k & 7) == ((k & 7) * 3 + 7));
                    if (k < 128) {
                        CHECK(callInt1(fnHotPatchCaller, 4) == 46);
                    }
                }
            },
            [&] {
                return abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotPatch)) &&
                       abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnHotPatchCaller));
            }));

    auto qTiny = JH::Target::Query("tiny.inlined").arity(1).hasNumber(111111.0).policy(JH::MatchPolicy::Unique);
    auto hTiny = JH::Inline::Create(qTiny, [](auto& orig, int x) -> int { return orig(x) + 1000; });
    CHECK(hTiny.has_value());
    CHECK(!abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnTinyCaller)));
    CHECK(callInt1(fnTinyCaller, 4) == (4 * 112111 + 6));
    CHECK(waitForTierUp(
            [&] {
                for (int k = 0; k < 256; ++k) {
                    CHECK(callInt1(fnTinyCaller, 4) == (4 * 112111 + 6));
                }
            },
            [&] { return abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(fnTinyCaller)); }));
    CHECK(hTiny->remove().has_value());
    CHECK(callInt1(fnTinyCaller, 4) == (4 * 111111 + 6));

    std::cout << std::format(
            "[INFO] Deopt + Runtime Re-Optimization (Inline + Patch + Inlined Query + GC Retention + Restore Re-Opt, "
            "budgetOffset={}, initialBudget={}) PASSED!\n",
            abi->feedbackCellInterruptBudgetOffset,
            abi->initialFeedbackCellInterruptBudget);
    runtime.detachIsolate();
}

void TestZeroFlagLazyAndConcurrentSparkplug(v8::Isolate* isolate, v8::Platform* platform) {
    namespace JH = CloverNT::JsHook;
    using namespace CloverNT::Core::JsHook;
    using CloverNT::Core::Subsystems::JsHookRuntime;

    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    handleScope(isolate);
    const auto               context = v8::Context::New(isolate);
    const v8::Context::Scope contextScope(context);

    JsHookRuntime runtime;
    CHECK(runtime.ensureAttached(isolate, context, true).has_value());
    const auto* abi = runtime.abi();
    CHECK(abi != nullptr && abi->valid);
    CHECK(abi->scriptSourceOffset >= 0);
    CHECK(abi->uncompiledDataStartPosOffset >= 0);
    CHECK(abi->uncompiledDataEndPosOffset == abi->uncompiledDataStartPosOffset + 4);
    CHECK(abi->stringLengthOffset >= 0);
    CHECK(abi->seqOneByteCharsOffset >= 0);
    CHECK(abi->seqTwoByteCharsOffset >= 0);
    CHECK(runtime.isLazyCompileHooked());
    CHECK(runtime.isBaselineGuardHooked());

    auto evalLazy = [&](const std::string_view code, const std::string_view name) -> v8::Local<v8::Value> {
        v8::Local<v8::String> src =
                v8::String::NewFromUtf8(isolate, code.data(), v8::NewStringType::kNormal, static_cast<int>(code.size()))
                        .ToLocalChecked();
        v8::Local<v8::String> resName =
                v8::String::NewFromUtf8(isolate, name.data(), v8::NewStringType::kNormal, static_cast<int>(name.size()))
                        .ToLocalChecked();
        v8::ScriptOrigin           origin(resName);
        v8::ScriptCompiler::Source compilerSrc(src, origin);
        return v8::ScriptCompiler::Compile(context, &compilerSrc, v8::ScriptCompiler::kNoCompileOptions)
                .ToLocalChecked()
                ->Run(context)
                .ToLocalChecked();
    };

    auto isFnLazy = [&](const v8::Local<v8::Function> fn) -> bool {
        const auto sfi = abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fn));
        return abi->readSfiBytecodeArrayFast(sfi) == 0;
    };

    std::vector<v8::Global<v8::Function>> decoyFns;
    for (int d = 0; d < 25; ++d) {
        const auto code = std::format(
                "(function(){{ return function decoyFn_{}(v){{ return '__DECOY_STR_{}__' + v; }}; }})()", d, d);
        const auto fn = evalLazy(code, std::format("decoy_{}.js", d)).As<v8::Function>();
        CHECK(isFnLazy(fn));
        decoyFns.emplace_back(isolate, fn);
    }

    {
        auto bag = evalLazy(R"JS(
            (function() {
                globalThis.__lazySideEffectCount = 0;
                function lazyInspectFn(x) {
                    globalThis.__lazySideEffectCount += 1;
                    return "__LAZY_DIRECT_INSPECT__" + x;
                }
                function lazyInlineFn(x) {
                    return x * 10 + 3;
                }
                function lazyPatchFn(x) {
                    return "__LAZY_PATCH_BEFORE__" + x;
                }
                return { lazyInspectFn, lazyInlineFn, lazyPatchFn };
            })()
        )JS",
                            "direct_lazy.js")
                           .As<v8::Object>();

        auto getFn = [&](const char* k) {
            return bag->Get(context, v8::String::NewFromUtf8(isolate, k).ToLocalChecked())
                    .ToLocalChecked()
                    .As<v8::Function>();
        };
        const auto fnInspect = getFn("lazyInspectFn");
        const auto fnInline  = getFn("lazyInlineFn");
        const auto fnPatch   = getFn("lazyPatchFn");

        CHECK(isFnLazy(fnInspect));
        CHECK(isFnLazy(fnInline));
        CHECK(isFnLazy(fnPatch));

        auto rep = runtime.inspectFunction(context, fnInspect);
        CHECK(rep.has_value());
        CHECK(!isFnLazy(fnInspect));
        const auto seVal = context->Global()
                                   ->Get(context, v8::String::NewFromUtf8Literal(isolate, "__lazySideEffectCount"))
                                   .ToLocalChecked()
                                   ->Int32Value(context)
                                   .FromJust();
        CHECK(seVal == 0);

        auto hInline = JH::Inline::Create(fnInline, [](auto& orig, int x) -> int { return orig(x) + 1000; });
        CHECK(hInline.has_value());
        {
            v8::Local<v8::Value> arg = v8::Integer::New(isolate, 7);
            const auto           ret = fnInline->Call(context, v8::Undefined(isolate), 1, &arg)
                                               .ToLocalChecked()
                                               ->Int32Value(context)
                                               .FromJust();
            CHECK(ret == 1073);
        }

        auto hPatch = JH::Patch::Create(
                fnPatch, JH::PatchBuilder().replaceString("__LAZY_PATCH_BEFORE__", "__LAZY_PATCH_AFTER__"));
        CHECK(hPatch.has_value());
        {
            v8::Local<v8::Value>  arg = v8::Integer::New(isolate, 9);
            v8::String::Utf8Value sv(isolate, fnPatch->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked());
            CHECK(std::string_view(*sv) == "__LAZY_PATCH_AFTER__9");
        }

        CHECK(hInline->remove().has_value());
        CHECK(hPatch->remove().has_value());
    }

    {
        auto qFutureInline = JH::Target::Query("lazy.future.inline")
                                     .arity(1)
                                     .hasString("__LAZY_FUTURE_INLINE_TAG__:")
                                     .callsMethod("formatPayload")
                                     .policy(JH::MatchPolicy::All);
        auto hFutureInline = JH::Inline::Create(
                qFutureInline,
                [](auto& orig, std::string s) -> std::string { return "HOOKED:" + orig(s); },
                JH::Options{.watchFutureScripts = true});
        CHECK(hFutureInline.has_value());

        auto qFuturePatch = JH::Target::Query("lazy.future.patch")
                                    .arity(1)
                                    .hasString("__LAZY_FUTURE_PATCH_OLD__:")
                                    .policy(JH::MatchPolicy::All);
        auto hFuturePatch = JH::Patch::Create(
                qFuturePatch,
                JH::PatchBuilder().replaceString("__LAZY_FUTURE_PATCH_OLD__:", "__LAZY_FUTURE_PATCH_NEW__:"),
                JH::Options{.watchFutureScripts = true});
        CHECK(hFuturePatch.has_value());

        auto modLoader = evalLazy(R"JS(
            (function() {
                const modules = {
                    101(exports) {
                        exports.makeWorker = function makeWorker(fmt) {
                            return function dispatchFuture(input) {
                                return fmt.formatPayload("__LAZY_FUTURE_INLINE_TAG__:" + input);
                            };
                        };
                        exports.patchTarget = function patchTarget(v) {
                            return "__LAZY_FUTURE_PATCH_OLD__:" + v;
                        };
                    }
                };
                return function requireMod(id) {
                    const ex = {};
                    modules[id](ex);
                    return ex;
                };
            })()
        )JS",
                                  "webpack_future_lazy.js")
                                 .As<v8::Function>();

        v8::Local<v8::Value> idArg = v8::Integer::New(isolate, 101);
        const auto           exObj =
                modLoader->Call(context, v8::Undefined(isolate), 1, &idArg).ToLocalChecked().As<v8::Object>();
        const auto makeWorker  = exObj->Get(context, v8::String::NewFromUtf8Literal(isolate, "makeWorker"))
                                         .ToLocalChecked()
                                         .As<v8::Function>();
        const auto patchTarget = exObj->Get(context, v8::String::NewFromUtf8Literal(isolate, "patchTarget"))
                                         .ToLocalChecked()
                                         .As<v8::Function>();
        CHECK(isFnLazy(patchTarget));

        const auto           fmtObj = evalLazy("({ formatPayload(s) { return '[' + s + ']'; } })", "fmt_helper.js");
        v8::Local<v8::Value> fmtArg = fmtObj;
        const auto           w1 =
                makeWorker->Call(context, v8::Undefined(isolate), 1, &fmtArg).ToLocalChecked().As<v8::Function>();
        const auto w2 =
                makeWorker->Call(context, v8::Undefined(isolate), 1, &fmtArg).ToLocalChecked().As<v8::Function>();
        CHECK(isFnLazy(w1));
        CHECK(isFnLazy(w2));

        // Call #1 on w1 and w2 must both hit the inline hook immediately!
        v8::Local<v8::Value> in1 = v8::String::NewFromUtf8Literal(isolate, "alpha");
        v8::Local<v8::Value> in2 = v8::String::NewFromUtf8Literal(isolate, "beta");
        {
            v8::String::Utf8Value sv1(isolate, w1->Call(context, v8::Undefined(isolate), 1, &in1).ToLocalChecked());
            v8::String::Utf8Value sv2(isolate, w2->Call(context, v8::Undefined(isolate), 1, &in2).ToLocalChecked());
            CHECK(std::string_view(*sv1) == "HOOKED:[__LAZY_FUTURE_INLINE_TAG__:alpha]");
            CHECK(std::string_view(*sv2) == "HOOKED:[__LAZY_FUTURE_INLINE_TAG__:beta]");
        }
        {
            v8::String::Utf8Value svp(isolate,
                                      patchTarget->Call(context, v8::Undefined(isolate), 1, &in1).ToLocalChecked());
            CHECK(std::string_view(*svp) == "__LAZY_FUTURE_PATCH_NEW__:alpha");
        }

        CHECK(hFutureInline->remove().has_value());
        CHECK(hFuturePatch->remove().has_value());
    }

    {
        auto qRelSibling =
                JH::Target::Query("lazy.rel.isPositive")
                        .arity(1)
                        .callsMethod("has")
                        .enclosing(
                                JH::Target::Query("lazy.rel.service")
                                        .hasChild(JH::Target::Query("lazy.rel.cfg")
                                                          .hasString("lazy-default-emojis/config.json"))
                                        .hasChild(
                                                JH::Target::Query("lazy.rel.scene").hasString("[lazy/QQFaceService]")))
                        .policy(JH::MatchPolicy::All);

        auto qRelChild = JH::Target::Query("lazy.rel.positiveFaces")
                                 .arity(0)
                                 .readsProp("lazyFaceList")
                                 .callsMethod("filter")
                                 .hasChild(JH::Target::Query("lazy.rel.filterCb")
                                                   .readsProp("lazyAnimType")
                                                   .callsMethod("isPositiveSticker"))
                                 .policy(JH::MatchPolicy::All);

        auto svcBag = evalLazy(R"JS(
            (function() {
                globalThis.__relSideEffects = 0;
                const svc = {
                    s1: new Set(["1"]),
                    s2: new Set(["2"]),
                    isPositiveSticker(id) {
                        return this.s1.has(id) || this.s2.has(id);
                    },
                    loadCfg() {
                        globalThis.__relSideEffects += 10;
                        return "lazy-default-emojis/config.json";
                    },
                    updateScene() {
                        globalThis.__relSideEffects += 100;
                        return "[lazy/QQFaceService]";
                    },
                    lazyFaceList: [{ id: "1", lazyAnimType: 1 }, { id: "99", lazyAnimType: 2 }],
                    positiveFaces() {
                        return this.lazyFaceList.filter(item => item.lazyAnimType > 0 && this.isPositiveSticker(item.id));
                    }
                };
                return svc;
            })()
        )JS",
                               "lazy_relational_chunk.js")
                              .As<v8::Object>();

        const auto fnIsPos    = svcBag->Get(context, v8::String::NewFromUtf8Literal(isolate, "isPositiveSticker"))
                                        .ToLocalChecked()
                                        .As<v8::Function>();
        const auto fnLoadCfg  = svcBag->Get(context, v8::String::NewFromUtf8Literal(isolate, "loadCfg"))
                                        .ToLocalChecked()
                                        .As<v8::Function>();
        const auto fnPosFaces = svcBag->Get(context, v8::String::NewFromUtf8Literal(isolate, "positiveFaces"))
                                        .ToLocalChecked()
                                        .As<v8::Function>();
        CHECK(isFnLazy(fnIsPos));
        CHECK(isFnLazy(fnLoadCfg));
        CHECK(isFnLazy(fnPosFaces));

        auto hRel1 = JH::Inline::Create(
                qRelSibling,
                [](auto& /*orig*/, std::string /*id*/) -> bool { return true; },
                JH::Options{.watchFutureScripts = true});
        auto hRel2 = JH::Inline::Create(
                qRelChild,
                [](const JH::CallContext& call) -> v8::MaybeLocal<v8::Value> {
                    v8::Local<v8::Value> res;
                    if (!call.callOriginal().ToLocal(&res) || !res->IsArray()) {
                        return res;
                    }
                    return v8::Integer::New(call.isolate, static_cast<int>(res.As<v8::Array>()->Length()) + 100);
                },
                JH::Options{.watchFutureScripts = true});
        CHECK(hRel1.has_value());
        CHECK(hRel2.has_value());

        v8::Local<v8::Value> id99 = v8::String::NewFromUtf8Literal(isolate, "99");
        CHECK(fnIsPos->Call(context, svcBag, 1, &id99).ToLocalChecked()->BooleanValue(isolate));
        const auto posRes = fnPosFaces->Call(context, svcBag, 0, nullptr).ToLocalChecked();
        CHECK(posRes->Int32Value(context).FromJust() == 102);

        const auto relSe = context->Global()
                                   ->Get(context, v8::String::NewFromUtf8Literal(isolate, "__relSideEffects"))
                                   .ToLocalChecked()
                                   ->Int32Value(context)
                                   .FromJust();
        CHECK(relSe == 0);

        CHECK(hRel1->remove().has_value());
        CHECK(hRel2->remove().has_value());
    }

    {
        auto modGetter = evalLazy(R"JS(
            (function() {
                globalThis.__topDownSideEffects = 0;
                const chunk = {
                    404() {
                        globalThis.__topDownSideEffects += 1;
                        return {
                            computeSecret(x) {
                                return "__TOPDOWN_LAZY_UNIQUE_ANCHOR__:" + (x + 5);
                            }
                        };
                    }
                };
                return function load404() { return chunk[404](); };
            })()
        )JS",
                                  "topdown_lazy_chunk.js")
                                 .As<v8::Function>();

        auto qTopDown = JH::Target::Query("lazy.topdown.secret")
                                .arity(1)
                                .hasString("__TOPDOWN_LAZY_UNIQUE_ANCHOR__:")
                                .policy(JH::MatchPolicy::Unique);
        auto found    = runtime.search(context, qTopDown);
        CHECK(found.has_value());
        CHECK(found->size() == 1);
        auto inspected = runtime.inspectQuery(context, qTopDown);
        CHECK(inspected.has_value());

        CHECK(context->Global()
                      ->Get(context, v8::String::NewFromUtf8Literal(isolate, "__topDownSideEffects"))
                      .ToLocalChecked()
                      ->Int32Value(context)
                      .FromJust() == 0);

        auto hTopDown = JH::Inline::Create(
                qTopDown,
                [](auto& orig, int x) -> std::string { return "TD|" + orig(x); },
                JH::Options{.watchFutureScripts = false});
        CHECK(hTopDown.has_value());

        const auto obj404 =
                modGetter->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocalChecked().As<v8::Object>();
        const auto           fnSecret = obj404->Get(context, v8::String::NewFromUtf8Literal(isolate, "computeSecret"))
                                                .ToLocalChecked()
                                                .As<v8::Function>();
        v8::Local<v8::Value> arg10    = v8::Integer::New(isolate, 10);
        {
            v8::String::Utf8Value sv(isolate, fnSecret->Call(context, obj404, 1, &arg10).ToLocalChecked());
            CHECK(std::string_view(*sv) == "TD|__TOPDOWN_LAZY_UNIQUE_ANCHOR__:15");
        }
        CHECK(hTopDown->remove().has_value());
    }

    {
        auto qEval = JH::Target::Query("lazy.eval.target")
                             .arity(1)
                             .hasString("__EVAL_LAZY_HOOK_TAG__:")
                             .policy(JH::MatchPolicy::All);
        auto hEval = JH::Inline::Create(
                qEval,
                [](auto& orig, int x) -> std::string { return "EVAL_HOOKED|" + orig(x); },
                JH::Options{.watchFutureScripts = true});
        CHECK(hEval.has_value());

        const auto evalFn =
                evalLazy("eval('(() => function evalTarget(x){ return \"__EVAL_LAZY_HOOK_TAG__:\" + x; })()')",
                         "eval_host.js")
                        .As<v8::Function>();
        CHECK(isFnLazy(evalFn));
        v8::Local<v8::Value> arg7 = v8::Integer::New(isolate, 7);
        {
            v8::String::Utf8Value sv(isolate, evalFn->Call(context, v8::Undefined(isolate), 1, &arg7).ToLocalChecked());
            CHECK(std::string_view(*sv) == "EVAL_HOOKED|__EVAL_LAZY_HOOK_TAG__:7");
        }
        CHECK(hEval->remove().has_value());
    }

    for (auto& gDecoy: decoyFns) {
        const auto fn = gDecoy.Get(isolate);
        CHECK(isFnLazy(fn));
        gDecoy.Reset();
    }

    {
        std::string spBody = "(function(){ return function spRaceTarget(x){ let s = x | 0; ";
        for (int k = 0; k < 220; ++k) {
            spBody += "s = (s + 1) | 0; ";
        }
        spBody += "return s; }; })()";
        const auto fnRace = evalLazy(spBody, "sparkplug_race.js").As<v8::Function>();
        const auto call1  = [&](const int x) -> int {
            const v8::HandleScope hs(isolate);
            v8::Local<v8::Value>  arg = v8::Integer::New(isolate, x);
            return fnRace->Call(context, v8::Undefined(isolate), 1, &arg)
                    .ToLocalChecked()
                    ->Int32Value(context)
                    .FromJust();
        };

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!abi->isSfiCompiledToBaselineOrJit(abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fnRace))) &&
               std::chrono::steady_clock::now() < deadline) {
            for (int k = 0; k < 64; ++k) {
                (void) call1(k & 7);
            }
            while (v8::platform::PumpMessageLoop(platform, isolate, v8::platform::MessageLoopBehavior::kDoNotWait)) {}
        }
        const auto sfiBefore = abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fnRace));
        CHECK(abi->isSfiCompiledToBaselineOrJit(sfiBefore));
        const auto staleOrigBaselineRaw = abi->readSfiTrustedDataRaw(sfiBefore);

        auto hRace = JH::Inline::Create(fnRace, [](auto& orig, int x) -> int { return orig(x) + 10000; });
        CHECK(hRace.has_value());
        CHECK(call1(5) == 10225);

        const auto liveFn  = V8AbiLayout::unwrapLocal(fnRace);
        const auto liveSfi = abi->readJsFunctionSfi(liveFn);
        (void) abi->resetFunctionDispatchToInterpreter(liveFn);
        abi->writeSfiTrustedDataRaw(liveSfi, staleOrigBaselineRaw);

        CHECK(call1(5) == 10225);

        for (int k = 0; k < 4000; ++k) {
            CHECK(call1(k & 7) == (10220 + (k & 7)));
            if ((k & 255) == 0) {
                while (v8::platform::PumpMessageLoop(
                        platform, isolate, v8::platform::MessageLoopBehavior::kDoNotWait)) {}
            }
        }
        CHECK(hRace->remove().has_value());
        CHECK(call1(5) == 225);
    }

    {
        auto emitFn = evalLazy(R"JS(
            (function() {
                return function emitLike(listeners, x) {
                    let acc = 0;
                    for (let i = 0; i < listeners.length; ++i) {
                        acc += listeners[i].apply(null, [x]);
                    }
                    return acc;
                };
            })()
        )JS",
                               "emit_live_stack.js")
                              .As<v8::Function>();

        auto targetFn =
                evalLazy("(function(){ return function onStackTarget(v){ return v + 1; }; })()", "emit_target.js")
                        .As<v8::Function>();

        auto warmPair = evalLazy("([function w0(v){ return v + 1; }, function w1(v){ return v + 2; }])", "emit_warm.js")
                                .As<v8::Array>();
        v8::Local<v8::Value> warmArgs[2] = {warmPair, v8::Integer::New(isolate, 3)};
        for (int i = 0; i < 30000; ++i) {
            (void) emitFn->Call(context, v8::Undefined(isolate), 2, warmArgs);
            if ((i & 4095) == 0) {
                while (v8::platform::PumpMessageLoop(
                        platform, isolate, v8::platform::MessageLoopBehavior::kDoNotWait)) {}
            }
        }
        CHECK(abi->isJsFunctionJitCompiled(V8AbiLayout::unwrapLocal(emitFn)));

        auto hLive = JH::Inline::Create(targetFn, [](auto& orig, int v) -> int { return orig(v) + 50; });
        CHECK(hLive.has_value());

        struct RemoveCtx {
            decltype(&*hLive) handle{nullptr};
            bool              removed{false};
        } rctx{&*hLive, false};

        auto removeCb = v8::Function::New(
                                context,
                                [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                                    auto* st = static_cast<RemoveCtx*>(info.Data().As<v8::External>()->Value());
                                    if (st->handle != nullptr) {
                                        st->removed = st->handle->remove().has_value();
                                    }
                                    info.GetReturnValue().Set(10);
                                },
                                v8::External::New(isolate, &rctx))
                                .ToLocalChecked();

        auto listener1 =
                evalLazy("(function(){ const f = function l1(v){ return v * 2; }; f.customTag = 9; return f; })()",
                         "emit_l1.js")
                        .As<v8::Function>();

        auto liveListeners = v8::Array::New(isolate, 2);
        CHECK(liveListeners->Set(context, 0, removeCb).FromJust());
        CHECK(liveListeners->Set(context, 1, listener1).FromJust());

        v8::Local<v8::Value> liveArgs[2] = {liveListeners, v8::Integer::New(isolate, 7)};
        const auto           sum         = emitFn->Call(context, v8::Undefined(isolate), 2, liveArgs)
                                                   .ToLocalChecked()
                                                   ->Int32Value(context)
                                                   .FromJust();
        CHECK(rctx.removed);
        CHECK(sum == 24);
    }

    std::cout << "[INFO] Zero-Flag Lazy Compilation (Direct + Future + Preloaded + Relational + TopDown + Eval + "
                 "Decoy-Untouched) & Stale Concurrent Sparkplug Barrier PASSED!\n";
    runtime.detachIsolate();
}

void TestDeepAuditSweepRegressions(v8::Isolate* isolate, v8::Platform* platform, const bool stressFlushMode = false) {
    namespace JH        = CloverNT::JsHook;
    namespace BridgeIpc = CloverNT::Core::BridgeIpc;
    using namespace CloverNT::Core::JsHook;
    using CloverNT::Core::Subsystems::JsHookRuntime;

    const v8::Isolate::Scope isolateScope(isolate);
    const v8::HandleScope    hs(isolate);
    const auto               context = v8::Context::New(isolate);
    const v8::Context::Scope cs(context);

    JsHookRuntime runtime;
    JsHookRuntime::SetCurrent(&runtime);
    auto attachRes = runtime.ensureAttached(isolate, context, true);
    CHECK(attachRes.has_value());

    auto evalVal = [&](const std::string_view src, const std::string_view name) -> v8::Local<v8::Value> {
        v8::ScriptOrigin origin(
                v8::String::NewFromUtf8(isolate, name.data(), v8::NewStringType::kNormal, static_cast<int>(name.size()))
                        .ToLocalChecked());
        v8::ScriptCompiler::Source source(
                v8::String::NewFromUtf8(isolate, src.data(), v8::NewStringType::kNormal, static_cast<int>(src.size()))
                        .ToLocalChecked(),
                origin);
        auto script = v8::ScriptCompiler::Compile(context, &source).ToLocalChecked();
        return script->Run(context).ToLocalChecked();
    };

    {
        auto fn = evalVal(R"JS(
            (function() {
                return function tryFinallyTarget(shouldThrow, log) {
                    try {
                        if (shouldThrow) throw new Error("boom");
                        return "OLD_VAL";
                    } finally {
                        log.push("fin");
                    }
                };
            })()
        )JS",
                          "reg_try_finally.js")
                          .As<v8::Function>();

        auto h = JH::Patch::Create(context, fn, JH::PatchBuilder().replaceString("OLD_VAL", "NEW_VAL"));
        CHECK(h.has_value());

        auto                 checkRes = evalVal(R"JS(
            (function(f) {
                const log1 = [];
                const r1 = f(false, log1);
                const log2 = [];
                let caught = "";
                try { f(true, log2); } catch (e) { caught = e.message; }
                return r1 === "NEW_VAL" && log1.join(",") === "fin" && caught === "boom" && log2.join(",") === "fin";
            })
        )JS",
                                                "reg_try_finally_check.js")
                                                .As<v8::Function>();
        v8::Local<v8::Value> arg      = fn;
        CHECK(checkRes->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked()->BooleanValue(isolate));
        CHECK(h->remove().has_value());
    }

    {
        std::string bigSrc = "(function(){ return function jumpConstTarget(cond, helper, x) { let acc = x; ";
        bigSrc += "if (cond) { ";
        for (int i = 0; i < 45; ++i) {
            bigSrc += "acc = (acc + " + std::to_string(i + 1) + ") | 0; ";
        }
        bigSrc += "acc = helper.step(acc); return \"BIG_TRUE:\" + acc; } ";
        bigSrc += "return \"BIG_FALSE:\" + acc; }; })()";
        auto fn = evalVal(bigSrc, "reg_jump_const.js").As<v8::Function>();

        auto h = JH::Patch::Create(
                context,
                fn,
                JH::PatchBuilder()
                        .replaceString("BIG_TRUE:", "PATCHED_TRUE:")
                        .atCall("step", [](const JH::CallSiteContext& cs) -> v8::MaybeLocal<v8::Value> {
                            v8::Local<v8::Value> origOut;
                            if (!cs.callOriginal().ToLocal(&origOut)) {
                                return {};
                            }
                            return v8::Integer::New(cs.isolate, origOut->Int32Value(cs.context).FromMaybe(0) + 1000);
                        }));
        CHECK(h.has_value());

        auto                 verifyFn = evalVal(R"JS(
            (function(f) {
                const helper = { step(v) { return v * 2; } };
                const t = f(true, helper, 1);
                const fl = f(false, helper, 7);
                return t === "PATCHED_TRUE:" + ((1 + 1035) * 2 + 1000) && fl === "BIG_FALSE:7";
            })
        )JS",
                                                "reg_jump_const_verify.js")
                                                .As<v8::Function>();
        v8::Local<v8::Value> arg      = fn;
        CHECK(verifyFn->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked()->BooleanValue(isolate));
        CHECK(h->remove().has_value());
    }

    {
        auto fn = evalVal(R"JS(
            (function() {
                return function sharedPropAndLiteral(o, sep) {
                    return o.secret + sep + "secret";
                };
            })()
        )JS",
                          "reg_shared_str.js")
                          .As<v8::Function>();

        auto h = JH::Patch::Create(context, fn, JH::PatchBuilder().replaceString("secret", "masked"));
        CHECK(h.has_value());

        auto                  verifyFn = evalVal(R"JS(
            (function(f) { return f({ secret: "REAL" }, ":"); })
        )JS",
                                                 "reg_shared_str_verify.js")
                                                 .As<v8::Function>();
        v8::Local<v8::Value>  arg      = fn;
        v8::String::Utf8Value sv(isolate, verifyFn->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked());
        CHECK(std::string_view(*sv) == "REAL:masked");
        CHECK(h->remove().has_value());

        auto fnPropOnly =
                evalVal("(function() { return function propOnly(o) { return o.secret; }; })()", "reg_prop_only.js")
                        .As<v8::Function>();
        CHECK(!JH::Patch::Create(context, fnPropOnly, JH::PatchBuilder().replaceString("secret", "masked"))
                       .has_value());
    }

    {
        auto fn = evalVal(R"JS(
            (function() {
                return function errorCheckTarget(cond) {
                    const flag = true;
                    if (cond) return "ALPHA";
                    return flag ? 42 : 0;
                };
            })()
        )JS",
                          "reg_err_check.js")
                          .As<v8::Function>();

        const std::vector<JH::IrPatternStep> bogusPat{{.kind = JH::IrKind::LoadConstString, .strArg = "__NEVER__"}};
        CHECK(!JH::Patch::Create(context, fn, JH::PatchBuilder().forceBranch(true, bogusPat)).has_value());
        CHECK(!JH::Patch::Create(context, fn, JH::PatchBuilder().invertBranch(bogusPat)).has_value());
        CHECK(!JH::Patch::Create(context, fn, JH::PatchBuilder().flipBoolean(bogusPat)).has_value());
        CHECK(!JH::Patch::Create(context, fn, JH::PatchBuilder().replaceString("__NO_SUCH__", "x")).has_value());
        CHECK(!JH::Patch::Create(context, fn, JH::PatchBuilder().replaceNumber(987654.25, 1.0)).has_value());
        CHECK(!JH::Patch::Create(context,
                                 fn,
                                 JH::PatchBuilder().atCall(
                                         "__noCallee__", [](const JH::CallSiteContext& c) { return c.callOriginal(); }))
                       .has_value());

        PatchPlan oobPlan{};
        oobPlan.ops.push_back(PatchOp{.kind = PatchOpKind::InvertBranch, .opIndex = 9999});
        CHECK(!runtime.createBytecodePatch(context, fn, oobPlan).has_value());

        v8::Local<v8::Value>  argT = v8::Boolean::New(isolate, true);
        v8::String::Utf8Value sv(isolate, fn->Call(context, v8::Undefined(isolate), 1, &argT).ToLocalChecked());
        CHECK(std::string_view(*sv) == "ALPHA");
    }

    {
        auto boundFn =
                evalVal("(function base(a, b) { return a + b; }).bind(null, 10)", "reg_bound.js").As<v8::Function>();
        auto proxyFn = evalVal("new Proxy(function base2(x) { return x * 2; }, {})", "reg_proxy.js").As<v8::Function>();

        CHECK(!runtime.inspectFunction(context, boundFn).has_value());
        CHECK(!runtime.inspectFunction(context, proxyFn).has_value());
        CHECK(!JH::Inline::Create(context, boundFn, [](const JH::CallContext& c) {
                   return c.callOriginal();
               }).has_value());
        CHECK(!JH::Inline::Create(context, proxyFn, [](const JH::CallContext& c) {
                   return c.callOriginal();
               }).has_value());
        CHECK(!JH::Patch::Create(context, boundFn, JH::PatchBuilder().replaceNumber(1, 2)).has_value());
        CHECK(!JH::Patch::Create(context, proxyFn, JH::PatchBuilder().replaceNumber(2, 3)).has_value());
    }

    {
        auto fn    = evalVal(R"JS(
            (function() {
                "use strict";
                return function strictRecvFn(x) {
                    if (this === undefined) return "undef:" + x;
                    if (this === globalThis) return "glob:" + x;
                    return "obj:" + this.tag + ":" + x;
                };
            })()
        )JS",
                             "reg_strict_this.js")
                             .As<v8::Function>();
        auto jhObj = CreateJsHookV8Object(isolate, context, &runtime, "reg").ToLocalChecked();
        CHECK(context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "__regJh"), jhObj).FromJust());
        CHECK(context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "__regRecvFn"), fn).FromJust());

        auto ok = evalVal(R"JS(
            (function() {
                "use strict";
                const h = __regJh.inline(__regRecvFn, function(orig, x) {
                    return orig.call(this, x + 1);
                });
                const rUndef = __regRecvFn(1);
                const rGlob  = __regRecvFn.call(globalThis, 2);
                const rObj   = __regRecvFn.call({ tag: "ok" }, 3);
                h.remove();
                return rUndef === "undef:2" && rGlob === "glob:3" && rObj === "obj:ok:4";
            })()
        )JS",
                          "reg_strict_this_check.js");
        CHECK(ok->BooleanValue(isolate));
    }

    {
        auto arrVal = evalVal("([1, 2, 3])", "reg_arr.js");
        CHECK(!ParseTargetQueryFromV8(isolate, context, arrVal).has_value());

        auto badPolicy = evalVal("({ policy: 'bogus' })", "reg_bad_pol.js");
        CHECK(!ParseTargetQueryFromV8(isolate, context, badPolicy).has_value());

        auto badArity = evalVal("({ arity: -1 })", "reg_bad_arity.js");
        CHECK(!ParseTargetQueryFromV8(isolate, context, badArity).has_value());

        auto badKind = evalVal("({ irPattern: [{ kind: 'NotARealIrKind' }] })", "reg_bad_kind.js");
        CHECK(!ParseTargetQueryFromV8(isolate, context, badKind).has_value());

        auto goodKinds  = evalVal("({ irPattern: [{ kind: 'Other' }, { kind: 'GetProperty', str: 'a' }, { kind: "
                                  "'SetProperty', str: 'b' }] })",
                                  "reg_good_kind.js");
        auto parsedGood = ParseTargetQueryFromV8(isolate, context, goodKinds);
        CHECK(parsedGood.has_value());
        CHECK(parsedGood->irPattern.size() == 3);
        CHECK(parsedGood->irPattern[0].kind == IrKind::Other);
        CHECK(parsedGood->irPattern[1].kind == IrKind::GetProperty);
        CHECK(parsedGood->irPattern[2].kind == IrKind::SetProperty);

        auto badRepl = evalVal("([{ kind: 'replaceString', from: 123, to: 'x' }])", "reg_bad_repl.js");
        CHECK(!ParsePatchPlanFromV8(isolate, context, badRepl, "reg", true).has_value());

        TargetQuery full{};
        full.label           = "roundtrip";
        full.scriptPattern   = "*app*.js";
        full.minArity        = 1;
        full.maxArity        = 4;
        full.isArrow         = true;
        full.isStrict        = true;
        full.hasNumbers      = {3.5, 42.0};
        full.hasObjectShapes = {{"k1", "k2"}};
        full.enclosing       = std::make_shared<TargetQuery>(TargetQuery{.label = "parent", .arity = 2});
        full.hasChildren     = {TargetQuery{.label = "child", .arity = 0}};
        full.policy          = MatchPolicy::All;

        auto v8Obj    = TargetQueryToV8(isolate, context, full);
        auto roundRes = ParseTargetQueryFromV8(isolate, context, v8Obj);
        CHECK(roundRes.has_value());
        CHECK(roundRes->label == "roundtrip");
        CHECK(roundRes->minArity == 1);
        CHECK(roundRes->maxArity == 4);
        CHECK(roundRes->isArrow == true);
        CHECK(roundRes->isStrict == true);
        CHECK(roundRes->hasNumbers.size() == 2);
        CHECK(roundRes->hasObjectShapes.size() == 1);
        CHECK(roundRes->enclosing != nullptr && roundRes->enclosing->label == "parent");
        CHECK(roundRes->hasChildren.size() == 1 && roundRes->hasChildren[0].label == "child");
        CHECK(roundRes->policy == MatchPolicy::All);
    }

    {
        CloverNT::Core::Subsystems::BridgeRuntime bridgeRuntime;
        auto       server = std::make_unique<BridgeIpc::NativeBridgeServer>(&bridgeRuntime);
        const auto ep     = BridgeIpc::DefaultEndpointForPid(BridgeIpc::CurrentProcessId()) + "_reg_shm";
        CHECK(server->start(ep).has_value());

        BridgeIpc::NativeBridgeClient client;
        CHECK(client.connect(ep, 2000).has_value());
        auto taskRunner = platform->GetForegroundTaskRunner(isolate);
        auto brObj      = CloverNT::Core::BridgeIpc::CreateNativeBridgeV8Object(isolate, context, &client, taskRunner)
                                  .ToLocalChecked();
        CHECK(context->Global()
                      ->Set(context, v8::String::NewFromUtf8Literal(isolate, "__regBridge"), brObj)
                      .FromJust());

        auto shmOk = evalVal(R"JS(
            (function() {
                const shm = __regBridge.openSharedMemory("reg", "oob_test", 64, true);
                const mustThrow = (fn) => { try { fn(); return false; } catch (_) { return true; } };
                const checks = [
                    mustThrow(() => shm.readInt32(-4)),
                    mustThrow(() => shm.writeInt32(-4, 1)),
                    mustThrow(() => shm.readInt32(Number.MAX_SAFE_INTEGER)),
                    mustThrow(() => shm.writeInt32(Number.MAX_SAFE_INTEGER, 1)),
                    mustThrow(() => shm.readInt32(64)),
                    mustThrow(() => shm.writeInt32(64, 1)),
                    mustThrow(() => shm.readInt32(2)),
                    mustThrow(() => shm.read(-1)),
                    mustThrow(() => shm.read(0, -1)),
                    mustThrow(() => shm.read(65)),
                    mustThrow(() => shm.write(new Uint8Array(4), -1)),
                    mustThrow(() => shm.write(new Uint8Array(8), 60)),
                    mustThrow(() => shm.write(new Uint8Array(4), NaN)),
                ];
                const written = shm.write(new Uint8Array([10, 20, 30, 40]), 8);
                const readBack = shm.read(8, 4);
                shm.writeInt32(0, 0x12345678);
                const i32 = shm.readInt32(0);
                shm.close();
                return checks.every(Boolean) && written === 4 &&
                       readBack[0] === 10 && readBack[1] === 20 && readBack[2] === 30 && readBack[3] === 40 &&
                       i32 === 0x12345678;
            })()
        )JS",
                             "reg_shm_oob.js");
        CHECK(shmOk->BooleanValue(isolate));
        client.disconnect();
        server->stop();
    }

    {
        auto fn = evalVal("(function(){ return function ptdTarget() { return '__PTD_BASE__'; }; })()", "reg_ptd.js")
                          .As<v8::Function>();
        auto hp = JH::Patch::Create(context, fn, JH::PatchBuilder().replaceString("__PTD_BASE__", "__PTD_PATCHED__"));
        CHECK(hp.has_value());
        auto hd = JH::Inline::Create(context, fn, [](auto& orig) -> std::string { return "DETOUR:" + orig(); });
        CHECK(hd.has_value());
        {
            v8::String::Utf8Value sv(isolate, fn->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocalChecked());
            CHECK(std::string_view(*sv) == "DETOUR:__PTD_PATCHED__");
        }
        CHECK(hd->remove().has_value());
        {
            v8::String::Utf8Value sv(isolate, fn->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocalChecked());
            CHECK(std::string_view(*sv) == "__PTD_PATCHED__");
        }
        CHECK(hp->remove().has_value());
        {
            v8::String::Utf8Value sv(isolate, fn->Call(context, v8::Undefined(isolate), 0, nullptr).ToLocalChecked());
            CHECK(std::string_view(*sv) == "__PTD_BASE__");
        }
    }

    {
        const auto* abi = runtime.abi();
        CHECK(abi != nullptr && abi->valid);
        std::cout << "[INFO] Calibrated ABI summary: " << abi->summary() << "\n";
        CHECK(abi->sfiFlagAllowLazyCompilationMask != 0);

        auto fnControl = evalVal(R"JS(
            (function() {
                const f = function flushControlTarget(x) {
                    let s = x | 0;
                    for (let i = 0; i < 16; ++i) {
                        s = (s + i * 3 + 7) | 0;
                    }
                    const parts = ["CTRL", String(s), String(x + 1), "PADDING_ALPHA", "PADDING_BETA"];
                    return parts.join(":");
                };
                f(0);
                return f;
            })()
        )JS",
                                 "reg_flush_ctrl.js")
                                 .As<v8::Function>();
        auto fnDetour  = evalVal(R"JS(
            (function() {
                return function flushDetourTarget(x) {
                    return "REAL_DETOUR_OUT:" + (x * 7 + 1);
                };
            })()
        )JS",
                                 "reg_flush_detour.js")
                                 .As<v8::Function>();
        auto fnPatch   = evalVal(R"JS(
            (function() {
                return function flushPatchTarget(x) {
                    return "__FLUSH_BEFORE__:" + x;
                };
            })()
        )JS",
                                 "reg_flush_patch.js")
                                 .As<v8::Function>();
        auto fnBoth    = evalVal(R"JS(
            (function() {
                return function flushBothTarget(x) {
                    return "__FLUSH_BOTH_BEFORE__:" + x;
                };
            })()
        )JS",
                                 "reg_flush_both.js")
                                 .As<v8::Function>();

        const auto mask       = abi->sfiFlagAllowLazyCompilationMask;
        const auto sfiDetour0 = abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fnDetour));
        const auto sfiPatch0  = abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fnPatch));
        CHECK((abi->readSfiFlags(sfiDetour0) & mask) != 0);
        CHECK((abi->readSfiFlags(sfiPatch0) & mask) != 0);

        auto hDetour =
                JH::Inline::Create(context, fnDetour, [](auto& orig, int x) -> std::string { return "D:" + orig(x); });
        CHECK(hDetour.has_value());
        auto hPatch = JH::Patch::Create(
                context, fnPatch, JH::PatchBuilder().replaceString("__FLUSH_BEFORE__:", "__FLUSH_AFTER__:"));
        CHECK(hPatch.has_value());
        auto hBothP = JH::Patch::Create(
                context, fnBoth, JH::PatchBuilder().replaceString("__FLUSH_BOTH_BEFORE__:", "__FLUSH_BOTH_AFTER__:"));
        CHECK(hBothP.has_value());
        auto hBothD =
                JH::Inline::Create(context, fnBoth, [](auto& orig, int x) -> std::string { return "BD:" + orig(x); });
        CHECK(hBothD.has_value());

        CHECK((abi->readSfiFlags(abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fnDetour))) & mask) == 0);
        CHECK((abi->readSfiFlags(abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fnPatch))) & mask) == 0);
        CHECK((abi->readSfiFlags(abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fnBoth))) & mask) == 0);

        for (int gcIter = 0; gcIter < 3; ++gcIter) {
            isolate->RequestGarbageCollectionForTesting(v8::Isolate::kFullGarbageCollection,
                                                        v8::StackState::kNoHeapPointers);
        }
        isolate->LowMemoryNotification();
        isolate->LowMemoryNotification();
        const bool ctrlFlushed =
                abi->readSfiBytecodeArray(abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fnControl))) == 0;
        const bool detourKept =
                abi->readSfiBytecodeArray(abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fnDetour))) != 0;
        const bool patchKept =
                abi->readSfiBytecodeArray(abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fnPatch))) != 0;
        const bool bothKept = abi->readSfiBytecodeArray(abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fnBoth))) != 0;
        std::cout << std::format(
                "[INFO] BytecodeFlush test (stressFlush={}): ctrlFlushed={} detourKept={} patchKept={} bothKept={}\n",
                stressFlushMode,
                ctrlFlushed,
                detourKept,
                patchKept,
                bothKept);
        if (stressFlushMode) {
            CHECK(ctrlFlushed);
        }
        CHECK(detourKept);
        CHECK(patchKept);
        CHECK(bothKept);

        {
            v8::Local<v8::Value>  arg = v8::Integer::New(isolate, 6);
            v8::String::Utf8Value sv(isolate,
                                     fnDetour->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked());
            CHECK(std::string_view(*sv) == "D:REAL_DETOUR_OUT:43");
        }
        {
            v8::Local<v8::Value>  arg = v8::Integer::New(isolate, 9);
            v8::String::Utf8Value sv(isolate, fnPatch->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked());
            CHECK(std::string_view(*sv) == "__FLUSH_AFTER__:9");
        }
        {
            v8::Local<v8::Value>  arg = v8::Integer::New(isolate, 5);
            v8::String::Utf8Value sv(isolate, fnBoth->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked());
            CHECK(std::string_view(*sv) == "BD:__FLUSH_BOTH_AFTER__:5");
        }

        for (int gcIter = 0; gcIter < 3; ++gcIter) {
            isolate->LowMemoryNotification();
        }
        {
            v8::Local<v8::Value>  arg = v8::Integer::New(isolate, 3);
            v8::String::Utf8Value sv(isolate,
                                     fnDetour->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked());
            CHECK(std::string_view(*sv) == "D:REAL_DETOUR_OUT:22");
        }

        CHECK(hDetour->remove().has_value());
        CHECK(hPatch->remove().has_value());
        CHECK(hBothD->remove().has_value());
        CHECK(hBothP->remove().has_value());

        CHECK((abi->readSfiFlags(abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fnDetour))) & mask) != 0);
        CHECK((abi->readSfiFlags(abi->readJsFunctionSfi(V8AbiLayout::unwrapLocal(fnPatch))) & mask) != 0);

        {
            v8::Local<v8::Value>  arg = v8::Integer::New(isolate, 6);
            v8::String::Utf8Value sv(isolate,
                                     fnDetour->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked());
            CHECK(std::string_view(*sv) == "REAL_DETOUR_OUT:43");
        }
        {
            v8::Local<v8::Value>  arg = v8::Integer::New(isolate, 9);
            v8::String::Utf8Value sv(isolate, fnPatch->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked());
            CHECK(std::string_view(*sv) == "__FLUSH_BEFORE__:9");
        }
        {
            v8::Local<v8::Value>  arg = v8::Integer::New(isolate, 5);
            v8::String::Utf8Value sv(isolate, fnBoth->Call(context, v8::Undefined(isolate), 1, &arg).ToLocalChecked());
            CHECK(std::string_view(*sv) == "__FLUSH_BOTH_BEFORE__:5");
        }
    }

    std::cout << "[INFO] Deep Audit Sweep Regressions (try/finally ReThrow + JumpConstant + SharedPropStr + "
                 "StrictErrors + Bound/Proxy + StrictThis + BindingValidation + ShmOOB + PatchThenDetour + "
                 "BytecodeFlushPinning) PASSED!\n";
    runtime.detachIsolate();
}

void TestContextCollectionAfterClearContext(v8::Isolate* isolate) {
    using namespace CloverNT::Core::JsHook;
    using namespace CloverNT::Core::Subsystems;
    const v8::Isolate::Scope isolateScope(isolate);
    JsHookRuntime            runtime;
    v8::Global<v8::Context>  weakCtxA;
    {
        const v8::HandleScope    scope(isolate);
        const auto               ctxA = v8::Context::New(isolate);
        const v8::Context::Scope ctxScope(ctxA);
        weakCtxA.Reset(isolate, ctxA);
        weakCtxA.SetWeak();

        CHECK(runtime.ensureAttached(isolate, ctxA, true).has_value());

        const auto       src = v8::String::NewFromUtf8Literal(isolate,
                                                              "(function(){"
                                                              "  function targetA(x){ return 'RAW_A:' + x; }"
                                                              "  function targetP(x){ return 'PATCH_BEFORE_A:' + x; }"
                                                              "  globalThis.__fnA = targetA;"
                                                              "  globalThis.__fnP = targetP;"
                                                              "  targetA(1); targetP(1);"
                                                              "})()");
        v8::ScriptOrigin origin(v8::String::NewFromUtf8Literal(isolate, "app://./ctxA_gc_test.js"));
        auto             script = v8::Script::Compile(ctxA, src, &origin).ToLocalChecked();
        (void) script->Run(ctxA).ToLocalChecked();
        ScriptCapture::trackUnboundScript(isolate, script->GetUnboundScript(), ctxA);

        const auto fnA = ctxA->Global()
                                 ->Get(ctxA, v8::String::NewFromUtf8Literal(isolate, "__fnA"))
                                 .ToLocalChecked()
                                 .As<v8::Function>();
        const auto fnP = ctxA->Global()
                                 ->Get(ctxA, v8::String::NewFromUtf8Literal(isolate, "__fnP"))
                                 .ToLocalChecked()
                                 .As<v8::Function>();

        const auto jsDetour = v8::Script::Compile(ctxA,
                                                  v8::String::NewFromUtf8Literal(
                                                          isolate, "(function(orig, x){ return 'HOOK:' + orig(x); })"))
                                      .ToLocalChecked()
                                      ->Run(ctxA)
                                      .ToLocalChecked()
                                      .As<v8::Function>();

        TargetQuery qA{};
        qA.label         = "gcTest.inlineA";
        qA.scriptPattern = "*ctxA_gc_test.js*";
        qA.hasStrings    = {"RAW_A:"};
        qA.policy        = MatchPolicy::All;

        DetourSpec specA{};
        specA.owner        = "gcTest";
        specA.jsDetour     = jsDetour;
        specA.ownerContext = ctxA;

        std::vector<JsHookRuntime::BatchInlineHookRequest> batch;
        batch.push_back(JsHookRuntime::BatchInlineHookRequest{qA, specA, true});
        auto batchRes = runtime.createInlineHooksBatch(ctxA, batch);
        CHECK(batchRes.has_value());

        TargetQuery qP{};
        qP.label         = "gcTest.patchP";
        qP.scriptPattern = "*ctxA_gc_test.js*";
        qP.hasStrings    = {"PATCH_BEFORE_A:"};
        qP.policy        = MatchPolicy::All;

        PatchPlan planP{};
        planP.owner = "gcTest";
        planP.ops.push_back(PatchOp{
                .kind       = PatchOpKind::ReplaceStringConstant,
                .matchStr   = "PATCH_BEFORE_A:",
                .replaceStr = "PATCH_AFTER_A:",
        });
        auto patchRes = runtime.createBytecodePatch(ctxA, qP, planP, true);
        CHECK(patchRes.has_value());

        {
            v8::Local<v8::Value>  arg = v8::Integer::New(isolate, 7);
            v8::String::Utf8Value svA(isolate, fnA->Call(ctxA, v8::Undefined(isolate), 1, &arg).ToLocalChecked());
            v8::String::Utf8Value svP(isolate, fnP->Call(ctxA, v8::Undefined(isolate), 1, &arg).ToLocalChecked());
            CHECK(std::string_view(*svA) == "HOOK:RAW_A:7");
            CHECK(std::string_view(*svP) == "PATCH_AFTER_A:7");
        }

        const auto stBefore = runtime.status();
        CHECK(stBefore.activeDetours >= 1);
        CHECK(stBefore.activePatches >= 1);
        CHECK(stBefore.activeWatches >= 2);
        CHECK(stBefore.hookedSfis >= 1);

        runtime.clearContextResources(ctxA);

        const auto stAfter = runtime.status();
        CHECK(stAfter.activeDetours == 0);
        CHECK(stAfter.activePatches == 0);
        CHECK(stAfter.activeWatches == 0);
        CHECK(stAfter.hookedSfis == 0);
    }

    for (int i = 0; i < 4; ++i) {
        isolate->LowMemoryNotification();
    }
    CHECK(weakCtxA.IsEmpty());

    // Verify hooking continues working cleanly in a fresh context B after ctxA has been GC'd!
    {
        const v8::HandleScope    scope(isolate);
        const auto               ctxB = v8::Context::New(isolate);
        const v8::Context::Scope ctxScope(ctxB);

        const auto       srcB = v8::String::NewFromUtf8Literal(isolate,
                                                               "(function(){"
                                                               "  function targetB(x){ return 'RAW_B:' + x; }"
                                                               "  globalThis.__fnB = targetB;"
                                                               "  targetB(1);"
                                                               "})()");
        v8::ScriptOrigin originB(v8::String::NewFromUtf8Literal(isolate, "app://./ctxB_gc_test.js"));
        auto             scriptB = v8::Script::Compile(ctxB, srcB, &originB).ToLocalChecked();
        (void) scriptB->Run(ctxB).ToLocalChecked();
        ScriptCapture::trackUnboundScript(isolate, scriptB->GetUnboundScript(), ctxB);

        const auto fnB = ctxB->Global()
                                 ->Get(ctxB, v8::String::NewFromUtf8Literal(isolate, "__fnB"))
                                 .ToLocalChecked()
                                 .As<v8::Function>();
        const auto jsDetourB =
                v8::Script::Compile(
                        ctxB,
                        v8::String::NewFromUtf8Literal(isolate, "(function(orig, x){ return 'HOOKB:' + orig(x); })"))
                        .ToLocalChecked()
                        ->Run(ctxB)
                        .ToLocalChecked()
                        .As<v8::Function>();

        TargetQuery qB{};
        qB.label         = "gcTest.inlineB";
        qB.scriptPattern = "*ctxB_gc_test.js*";
        qB.hasStrings    = {"RAW_B:"};
        qB.policy        = MatchPolicy::All;

        DetourSpec specB{};
        specB.owner        = "gcTestB";
        specB.jsDetour     = jsDetourB;
        specB.ownerContext = ctxB;

        CHECK(runtime.createInlineHook(ctxB, qB, specB, true).has_value());
        v8::Local<v8::Value>  arg = v8::Integer::New(isolate, 9);
        v8::String::Utf8Value svB(isolate, fnB->Call(ctxB, v8::Undefined(isolate), 1, &arg).ToLocalChecked());
        CHECK(std::string_view(*svB) == "HOOKB:RAW_B:9");
        runtime.clearContextResources(ctxB);
        CHECK(runtime.status().hookedSfis == 0);
    }

    std::cout << "[INFO] ContextCollectionAfterClearContext (zero NativeContext leak on reload/close) PASSED!\n";
    runtime.detachIsolate();
}

} // namespace

int main(int argc, char** argv) {
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    bool stressFlush = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--stress-flush") {
            stressFlush = true;
        }
    }
    EmbeddedV8 v8Env(stressFlush);
    if (stressFlush) {
        return CloverNT::Test::RunSuite("CloverJsHookTests(stress-flush)", [&] {
            TestDeepAuditSweepRegressions(v8Env.isolate, v8Env.platform.get(), true);
        });
    }
    return CloverNT::Test::RunSuite("CloverJsHookTests", [&] {
        TestV8AbiProbeAndIgnitionTable(v8Env.isolate);
        TestFunctionTrampolineAndDeopt(v8Env.isolate);
        TestBytecodeRewriterTierM1AndM2(v8Env.isolate);
        TestPublicApiAndPreExecWatch(v8Env.isolate);
        TestRendererV8SurfaceAndNativeBridge(v8Env.isolate, v8Env.platform.get());
        TestAuditHardeningRegressions(v8Env.isolate);
        TestQqntRendererQueriesAndAsyncDetours(v8Env.isolate);
        TestMultiContextIsolation(v8Env.isolate);
        TestBatchInlineHookAndSimd(v8Env.isolate);
        TestZeroFeedbackCallJsRuntimeAndSparkplug(v8Env.isolate);
        TestCppInlineStyleErgonomics(v8Env.isolate);
        TestDeoptAndRuntimeReoptimization(v8Env.isolate, v8Env.platform.get());
        TestZeroFlagLazyAndConcurrentSparkplug(v8Env.isolate, v8Env.platform.get());
        TestDeepAuditSweepRegressions(v8Env.isolate, v8Env.platform.get(), false);
        TestContextCollectionAfterClearContext(v8Env.isolate);
    });
}
