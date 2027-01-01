#include <CloverNT/API/Utils/System.hpp>
#include <CloverNT/Core/JsHost/ReflectBridgeInternal.hpp>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace CloverNT::Core::JsHost::Detail {

namespace {

    template <class CallbackInfo>
    [[nodiscard]] auto HolderObjectOf(const CallbackInfo& args) noexcept -> v8::Local<v8::Object> {
        if constexpr (requires { args.HolderV2(); }) {
            return args.HolderV2();
        } else if constexpr (requires { args.Holder(); }) {
            return args.Holder();
        } else {
            return args.This();
        }
    }

    void DynamicCtorCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        GuardedCallback(args, [&] {
            v8::Isolate* isolate = args.GetIsolate();
            const auto   context = isolate->GetCurrentContext();
            if (!args.IsConstructCall()) {
                isolate->ThrowException(
                        v8::Exception::TypeError(V8Str(isolate, "Class constructor cannot be invoked without 'new'")));
                return;
            }
            auto& st = StateForIsolate(isolate);
            if (args.Length() == 1 && args[0]->StrictEquals(st.internalCtorSentinel.Get(isolate))) {
                return;
            }

            const auto* ctorSite = DataOf<BoundCtorSite>(args);
            const auto* desc     = ctorSite != nullptr ? ctorSite->desc : nullptr;
            if (desc == nullptr || desc->ctors.empty()) {
                const std::string name = desc != nullptr ? std::string(desc->name) : std::string("NativeObject");
                isolate->ThrowException(v8::Exception::TypeError(
                        V8Str(isolate, "'" + name + "' cannot be constructed directly from JavaScript")));
                return;
            }

            std::shared_ptr<Reflect::RevocableObjectCell> cell;
            std::optional<Error>                          lastErr;
            const auto                                    argc = static_cast<std::size_t>(args.Length());

            for (const auto& [minArity, maxArity, paramTypes, construct]: desc->ctors) {
                if (construct == nullptr || argc < minArity || argc > maxArity) {
                    continue;
                }
                std::vector<Reflect::BridgeValue> callArgs;
                callArgs.reserve(argc);
                bool convOk = true;
                for (std::size_t i = 0; i < argc; ++i) {
                    Reflect::BorrowScopeGuard  borrowScope;
                    const Reflect::TypeSchema* paramSchema = i < paramTypes.size() ? paramTypes[i] : nullptr;
                    auto                       converted   = BridgeValueFromV8WithSchema(
                            isolate, context, args[static_cast<int>(i)], paramSchema, borrowScope.lease().get(), false);
                    if (!converted) {
                        lastErr = Reflect::PrependErrorPath(std::move(converted).error(),
                                                            "arg[" + std::to_string(i) + "]");
                        convOk  = false;
                        break;
                    }
                    callArgs.push_back(std::move(*converted));
                }
                if (!convOk) {
                    continue;
                }
                auto res = construct(callArgs);
                if (res) {
                    cell = std::move(*res);
                    break;
                }
                lastErr = std::move(res).error();
            }
            if (!cell) {
                if (lastErr) {
                    ThrowBridgeError(isolate, *lastErr);
                } else {
                    ThrowBridgeError(isolate,
                                     Reflect::BridgeError(Reflect::BridgeErrorCode::ArityMismatch,
                                                          "no constructor of '" + std::string(desc->name) +
                                                                  "' accepts " + std::to_string(argc) +
                                                                  " argument(s)"));
                }
                return;
            }

            auto rec        = std::make_unique<NativeWrapperRecord>();
            rec->isolate    = isolate;
            rec->sharedCell = std::move(cell);
            rec->cacheKey =
                    IdentityCacheKey{.descriptor = desc, .identity = rec->sharedCell->identityKey(), .isConst = false};
            rec->inCache      = true;
            auto*      rawRec = rec.get();
            const auto self   = args.This();
            Alka::Detail::setInternalPointer(self, 0, rawRec, kReflectEmbedderTag);
            if (!self->SetPrivate(context, WrapperPrivateKey(isolate), v8::External::New(isolate, rawRec))
                         .FromMaybe(false)) {
                Alka::Detail::setInternalPointer(self, 0, nullptr, kReflectEmbedderTag);
                isolate->ThrowException(v8::Exception::Error(V8Str(isolate, "failed to initialize native wrapper")));
                return;
            }
            rawRec->weakSelf.Reset(isolate, self);
            rawRec->weakSelf.SetWeak(rawRec, &OnWrapperWeakCallback, v8::WeakCallbackType::kParameter);

            st.identityCache[rawRec->cacheKey] = rawRec;
            st.wrappers.emplace(rawRec, std::move(rec));
        });
    }

    void DynamicMethodCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        GuardedCallback(args, [&] {
            v8::Isolate* isolate = args.GetIsolate();
            const auto   context = isolate->GetCurrentContext();
            const auto*  rec     = UnwrapSignatureVerifiedRecord(HolderObjectOf(args));
            auto         pinned  = PinWrapperRecord(rec);
            if (!pinned) {
                ThrowBridgeError(isolate, pinned.error());
                return;
            }

            const auto* site = DataOf<BoundMethodSite>(args);
            if (site == nullptr || site->method == nullptr || site->method->invoke == nullptr) {
                ThrowBridgeError(isolate,
                                 Reflect::BridgeError(Reflect::BridgeErrorCode::MemberNotFound,
                                                      "method binding is unavailable"));
                return;
            }
            void* targetPtr = pinned->descriptor->castTo(pinned->rawPtr, site->ownerDesc->typeId);
            if (targetPtr == nullptr) {
                ThrowBridgeError(isolate,
                                 Reflect::BridgeError(Reflect::BridgeErrorCode::TypeMismatch,
                                                      "method '" + std::string(site->method->name) +
                                                              "' is incompatible with receiver '" +
                                                              std::string(pinned->descriptor->name) + "'"));
                return;
            }

            Reflect::BorrowScopeGuard         borrowScope;
            const auto*                       sig  = site->method->signature;
            const auto                        argc = static_cast<std::size_t>(args.Length());
            std::vector<Reflect::BridgeValue> callArgs;
            callArgs.reserve(argc);
            for (std::size_t i = 0; i < argc; ++i) {
                const Reflect::TypeSchema* paramSchema =
                        sig != nullptr && i < sig->paramTypes.size() ? sig->paramTypes[i] : nullptr;
                auto converted = BridgeValueFromV8WithSchema(
                        isolate, context, args[static_cast<int>(i)], paramSchema, borrowScope.lease().get(), false);
                if (!converted) {
                    ThrowBridgeError(
                            isolate,
                            Reflect::PrependErrorPath(std::move(converted).error(), "arg[" + std::to_string(i) + "]"));
                    return;
                }
                callArgs.push_back(std::move(*converted));
            }

            auto ret = site->method->invoke(targetPtr, pinned->isConst, callArgs, borrowScope.lease().get());
            if (!ret) {
                ThrowBridgeError(isolate, ret.error());
                return;
            }
            if (ret->isNull()) {
                return;
            }
            auto jsRet = BridgeValueToV8(isolate, context, *ret);
            if (!jsRet) {
                ThrowBridgeError(isolate, jsRet.error());
                return;
            }
            args.GetReturnValue().Set(*jsRet);
        });
    }

    void DynamicGetterCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        GuardedCallback(args, [&] {
            v8::Isolate* isolate = args.GetIsolate();
            const auto   context = isolate->GetCurrentContext();
            const auto*  rec     = UnwrapSignatureVerifiedRecord(HolderObjectOf(args));
            auto         pinned  = PinWrapperRecord(rec);
            if (!pinned) {
                ThrowBridgeError(isolate, pinned.error());
                return;
            }

            const auto* site = DataOf<BoundPropertySite>(args);
            if (site == nullptr || site->prop == nullptr || site->prop->get == nullptr) {
                return;
            }
            void* targetPtr = pinned->descriptor->castTo(pinned->rawPtr, site->ownerDesc->typeId);
            if (targetPtr == nullptr) {
                return;
            }

            Reflect::BorrowScopeGuard borrowScope;
            auto                      ret = site->prop->get(targetPtr, borrowScope.lease().get());
            if (!ret) {
                ThrowBridgeError(isolate, ret.error());
                return;
            }
            auto jsVal = BridgeValueToV8(isolate, context, *ret);
            if (!jsVal) {
                ThrowBridgeError(isolate, jsVal.error());
                return;
            }
            args.GetReturnValue().Set(*jsVal);
        });
    }

    void DynamicSetterCallback(const v8::FunctionCallbackInfo<v8::Value>& args) {
        GuardedCallback(args, [&] {
            v8::Isolate* isolate = args.GetIsolate();
            const auto   context = isolate->GetCurrentContext();
            const auto*  rec     = UnwrapSignatureVerifiedRecord(HolderObjectOf(args));
            auto         pinned  = PinWrapperRecord(rec);
            if (!pinned) {
                ThrowBridgeError(isolate, pinned.error());
                return;
            }

            const auto* site     = DataOf<BoundPropertySite>(args);
            const auto  propName = site != nullptr && site->prop != nullptr ? std::string(site->prop->name)
                                                                            : std::string("<property>");
            if (pinned->isConst) {
                ThrowBridgeError(isolate,
                                 Reflect::BridgeError(Reflect::BridgeErrorCode::ReadonlyViolation,
                                                      "cannot assign property '" + propName + "' on read-only '" +
                                                              std::string(pinned->descriptor->name) + "'"));
                return;
            }

            if (site == nullptr || site->prop == nullptr || site->prop->readonly || site->prop->set == nullptr) {
                ThrowBridgeError(isolate,
                                 Reflect::BridgeError(Reflect::BridgeErrorCode::ReadonlyViolation,
                                                      "property '" + propName + "' on '" +
                                                              std::string(pinned->descriptor->name) +
                                                              "' is read-only"));
                return;
            }

            void* targetPtr = pinned->descriptor->castTo(pinned->rawPtr, site->ownerDesc->typeId);
            if (targetPtr == nullptr) {
                ThrowBridgeError(isolate,
                                 Reflect::BridgeError(Reflect::BridgeErrorCode::TypeMismatch,
                                                      "property '" + propName + "' is incompatible with receiver"));
                return;
            }

            Reflect::BorrowScopeGuard  borrowScope;
            const v8::Local<v8::Value> rhs       = args.Length() > 0 ? args[0] : v8::Undefined(isolate).As<v8::Value>();
            auto                       converted = BridgeValueFromV8WithSchema(
                    isolate, context, rhs, site->prop->schema, borrowScope.lease().get(), false);
            if (!converted) {
                ThrowBridgeError(isolate, converted.error());
                return;
            }
            if (auto res = site->prop->set(targetPtr, *converted); !res) {
                ThrowBridgeError(isolate, res.error());
            }
        });
    }

} // namespace

auto UnwrapSignatureVerifiedRecord(const v8::Local<v8::Object> holder) noexcept -> NativeWrapperRecord* {
    if (holder.IsEmpty() || holder->InternalFieldCount() != 1) {
        return nullptr;
    }
    return static_cast<NativeWrapperRecord*>(Alka::Detail::internalPointer(holder, 0, kReflectEmbedderTag));
}

auto UnwrapNativeRecord(v8::Isolate* isolate, const v8::Local<v8::Context> context, const v8::Local<v8::Object> obj)
        -> NativeWrapperRecord* {
    if (obj.IsEmpty() || obj->InternalFieldCount() != 1) {
        return nullptr;
    }
    const auto privKey = WrapperPrivateKey(isolate);
    bool       hasPriv = false;
    if (!obj->HasPrivate(context, privKey).To(&hasPriv) || !hasPriv) {
        return nullptr;
    }
    v8::Local<v8::Value> extVal;
    if (!obj->GetPrivate(context, privKey).ToLocal(&extVal) || !extVal->IsExternal()) {
        return nullptr;
    }
    return static_cast<NativeWrapperRecord*>(extVal.As<v8::External>()->Value());
}

auto PinWrapperRecord(const NativeWrapperRecord* rec) -> Expected<PinnedNativeTarget> {
    if (rec == nullptr) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::TypeMismatch, "invalid object receiver ('this')");
    }
    if (rec->sharedCell) {
        auto pinned = rec->sharedCell->pin();
        if (!pinned) {
            return Unexpected(std::move(pinned).error());
        }
        const auto* desc = rec->sharedCell->descriptor();
        if (desc == nullptr) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked,
                                             "object '" + std::string(rec->sharedCell->typeName()) +
                                                     "' is no longer available");
        }
        return PinnedNativeTarget{
                .guard      = std::move(pinned->guard),
                .keepAlive  = std::move(pinned->instance),
                .rawPtr     = pinned->rawPtr,
                .descriptor = desc,
                .isConst    = rec->sharedCell->isConst(),
        };
    }
    if (rec->borrowed.has_value()) {
        if (!rec->borrowed->alive() || rec->borrowed->descriptor == nullptr) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::BorrowExpired, "borrowed object has expired");
        }
        return PinnedNativeTarget{
                .guard      = {},
                .keepAlive  = {},
                .rawPtr     = rec->borrowed->rawPtr,
                .descriptor = rec->borrowed->descriptor,
                .isConst    = rec->borrowed->isConst,
        };
    }
    return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked, "object is no longer available");
}

auto GetOrBuildClassTemplate(v8::Isolate* isolate, const Reflect::ClassDescriptor* desc)
        -> v8::Local<v8::FunctionTemplate> {
    auto& st = StateForIsolate(isolate);
    if (const auto it = st.templates.find(desc); it != st.templates.end() && !it->second.tmpl.IsEmpty()) {
        return it->second.tmpl.Get(isolate);
    }

    v8::Local<v8::FunctionTemplate> baseTmpl;
    if (desc->base != nullptr) {
        baseTmpl = GetOrBuildClassTemplate(isolate, desc->base);
    }

    auto* const ownerMod = Utils::System::GetModuleHandleOf(desc);

    auto ctorSite           = std::make_unique<BoundCtorSite>();
    ctorSite->isolate       = isolate;
    ctorSite->desc          = desc;
    ctorSite->ownerModule   = ownerMod;
    auto*      rawCtorSite  = ctorSite.get();
    const auto ctorSiteData = v8::External::New(isolate, rawCtorSite);
    ctorSite->weakExt.Reset(isolate, ctorSiteData);
    ctorSite->weakExt.SetWeak(rawCtorSite, &OnCtorSiteWeakCallback, v8::WeakCallbackType::kParameter);
    st.ctorSites.emplace(rawCtorSite, std::move(ctorSite));

    const auto tmpl = v8::FunctionTemplate::New(isolate, &DynamicCtorCallback, ctorSiteData);
    tmpl->SetClassName(InternKey(isolate, desc->name));
    tmpl->InstanceTemplate()->SetInternalFieldCount(1);

    if (!baseTmpl.IsEmpty()) {
        tmpl->Inherit(baseTmpl);
    }

    const auto signature = v8::Signature::New(isolate, tmpl);
    const auto proto     = tmpl->PrototypeTemplate();
    proto->Set(v8::Symbol::GetToStringTag(isolate),
               InternKey(isolate, desc->name),
               static_cast<v8::PropertyAttribute>(v8::ReadOnly | v8::DontEnum));

    for (const auto& method: desc->methods) {
        auto site           = std::make_unique<BoundMethodSite>();
        site->isolate       = isolate;
        site->ownerDesc     = desc;
        site->method        = &method;
        site->ownerModule   = ownerMod;
        auto*      rawSite  = site.get();
        const auto nameStr  = InternKey(isolate, method.name);
        const auto siteData = v8::External::New(isolate, rawSite);
        site->weakExt.Reset(isolate, siteData);
        site->weakExt.SetWeak(rawSite, &OnMethodSiteWeakCallback, v8::WeakCallbackType::kParameter);
        st.methodSites.emplace(rawSite, std::move(site));
        const int jsLen = static_cast<int>(method.minArity);
#if CLOVER_HAS_V8_FAST_API
        const v8::CFunction* fastFn = SelectFastCFunction(method.fast);
        const auto           fnTmpl = v8::FunctionTemplate::New(isolate,
                                                                &DynamicMethodCallback,
                                                                siteData,
                                                                signature,
                                                                jsLen,
                                                                v8::ConstructorBehavior::kThrow,
                                                                v8::SideEffectType::kHasSideEffect,
                                                                fastFn);
#else
        const auto fnTmpl = v8::FunctionTemplate::New(
                isolate, &DynamicMethodCallback, siteData, signature, jsLen, v8::ConstructorBehavior::kThrow);
#endif
        fnTmpl->SetClassName(nameStr);
        proto->Set(nameStr, fnTmpl);
    }

    for (const auto& prop: desc->properties) {
        auto site           = std::make_unique<BoundPropertySite>();
        site->isolate       = isolate;
        site->ownerDesc     = desc;
        site->prop          = &prop;
        site->ownerModule   = ownerMod;
        auto*      rawSite  = site.get();
        const auto nameStr  = InternKey(isolate, prop.name);
        const auto siteData = v8::External::New(isolate, rawSite);
        site->weakExt.Reset(isolate, siteData);
        site->weakExt.SetWeak(rawSite, &OnPropertySiteWeakCallback, v8::WeakCallbackType::kParameter);
        st.propertySites.emplace(rawSite, std::move(site));
        const auto getterTmpl = v8::FunctionTemplate::New(
                isolate, &DynamicGetterCallback, siteData, signature, 0, v8::ConstructorBehavior::kThrow);
        v8::Local<v8::FunctionTemplate> setterTmpl;
        v8::PropertyAttribute           attrs = v8::None;
        if (!prop.readonly && prop.set != nullptr) {
            setterTmpl = v8::FunctionTemplate::New(
                    isolate, &DynamicSetterCallback, siteData, signature, 1, v8::ConstructorBehavior::kThrow);
        } else {
            attrs = v8::ReadOnly;
        }
        proto->SetAccessorProperty(nameStr, getterTmpl, setterTmpl, attrs);
    }

    auto& entry       = st.templates[desc];
    entry.ownerModule = ownerMod;
    entry.tmpl.Reset(isolate, tmpl);
    return tmpl;
}

auto InstantiateNativeWrapper(v8::Isolate*                         isolate,
                              const v8::Local<v8::Context>         context,
                              const Reflect::ClassDescriptor*      desc,
                              std::unique_ptr<NativeWrapperRecord> rec) -> Expected<v8::Local<v8::Value>> {
    const auto              tmpl = GetOrBuildClassTemplate(isolate, desc);
    v8::Local<v8::Function> ctor;
    if (!tmpl->GetFunction(context).ToLocal(&ctor)) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                         "failed to initialize wrapper for '" + std::string(desc->name) + "'");
    }
    auto&                 st     = StateForIsolate(isolate);
    v8::Local<v8::Value>  argv[] = {st.internalCtorSentinel.Get(isolate)};
    v8::Local<v8::Object> instance;
    const v8::TryCatch    tryCatch(isolate);
    if (!ctor->NewInstance(context, 1, argv).ToLocal(&instance)) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                         ExtractExceptionMessage(isolate, context, tryCatch));
    }

    auto* rawRec = rec.get();
    Alka::Detail::setInternalPointer(instance, 0, rawRec, kReflectEmbedderTag);
    if (!instance->SetPrivate(context, WrapperPrivateKey(isolate), v8::External::New(isolate, rawRec))
                 .FromMaybe(false)) {
        Alka::Detail::setInternalPointer(instance, 0, nullptr, kReflectEmbedderTag);
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ExecutionFailed,
                                         tryCatch.HasCaught() ? ExtractExceptionMessage(isolate, context, tryCatch)
                                                              : "failed to attach native wrapper state");
    }
    rawRec->weakSelf.Reset(isolate, instance);
    rawRec->weakSelf.SetWeak(rawRec, &OnWrapperWeakCallback, v8::WeakCallbackType::kParameter);

    if (rawRec->inCache) {
        st.identityCache[rawRec->cacheKey] = rawRec;
    }
    st.wrappers.emplace(rawRec, std::move(rec));
    return instance.As<v8::Value>();
}

} // namespace CloverNT::Core::JsHost::Detail
