#include <CloverNT/Core/JsHost/ReflectBridgeInternal.hpp>

#include <atomic>
#include <cstddef>
#include <cstring>
#include <memory>
#include <utility>

namespace CloverNT::Core::JsHost {

namespace Detail {

    namespace {

        std::atomic<v8::Isolate*> gReflectAllocatorIsolate{nullptr};

        class V8SandboxBufferBlock final : public Reflect::BufferControlBlock {
        public:
            explicit V8SandboxBufferBlock(std::shared_ptr<v8::BackingStore> store) noexcept
                : mStore(std::move(store)) {}

            [[nodiscard]] auto data() noexcept -> std::byte* override {
                return mStore ? static_cast<std::byte*>(mStore->Data()) : nullptr;
            }

            [[nodiscard]] auto size() const noexcept -> std::size_t override {
                return mStore ? mStore->ByteLength() : 0;
            }

            [[nodiscard]] auto mode() const noexcept -> Reflect::BufferBackingMode override {
                return Reflect::BufferBackingMode::SandboxManaged;
            }

            [[nodiscard]] bool isShared() const noexcept override {
                return mStore && mStore->IsShared();
            }

            [[nodiscard]] bool isUserResizable() const noexcept override {
                return mStore && mStore->IsResizableByUserJavaScript() && !mStore->IsShared();
            }

            [[nodiscard]] auto nativeBackingHandle() const noexcept -> const void* override {
                return &mStore;
            }

        private:
            std::shared_ptr<v8::BackingStore> mStore;
        };

        auto AllocateV8SandboxBufferBlock(const std::size_t byteLength, const bool shared)
                -> std::shared_ptr<Reflect::BufferControlBlock> {
            auto* isolate = gReflectAllocatorIsolate.load(std::memory_order_acquire);
            if (isolate == nullptr) {
                return nullptr;
            }
            try {
                std::shared_ptr store = shared ? v8::SharedArrayBuffer::NewBackingStore(isolate, byteLength)
                                               : v8::ArrayBuffer::NewBackingStore(isolate, byteLength);
                if (!store) {
                    return nullptr;
                }
                return std::make_shared<V8SandboxBufferBlock>(std::move(store));
            } catch (...) {
                return nullptr;
            }
        }

        [[nodiscard]] auto ScalarKindOfView(const v8::Local<v8::ArrayBufferView> view) noexcept
                -> Reflect::ScalarElementKind {
            if (view->IsFloat32Array()) {
                return Reflect::ScalarElementKind::Float32;
            }
            if (view->IsFloat64Array()) {
                return Reflect::ScalarElementKind::Float64;
            }
            if (view->IsInt32Array()) {
                return Reflect::ScalarElementKind::Int32;
            }
            if (view->IsUint32Array()) {
                return Reflect::ScalarElementKind::Uint32;
            }
            if (view->IsInt16Array()) {
                return Reflect::ScalarElementKind::Int16;
            }
            if (view->IsUint16Array()) {
                return Reflect::ScalarElementKind::Uint16;
            }
            if (view->IsInt8Array()) {
                return Reflect::ScalarElementKind::Int8;
            }
            if (view->IsBigInt64Array()) {
                return Reflect::ScalarElementKind::Int64;
            }
            if (view->IsBigUint64Array()) {
                return Reflect::ScalarElementKind::Uint64;
            }
            return Reflect::ScalarElementKind::Uint8;
        }

        template <class BufferHandle>
        [[nodiscard]] auto InstantiateTypedViewOnBuffer(const BufferHandle               buffer,
                                                        const std::size_t                byteOffset,
                                                        const std::size_t                byteLength,
                                                        const Reflect::ScalarElementKind kind,
                                                        const bool asArrayBuffer) -> v8::Local<v8::Value> {
            if (asArrayBuffer) {
                return buffer.template As<v8::Value>();
            }
            switch (kind) {
            case Reflect::ScalarElementKind::Uint8:
                return v8::Uint8Array::New(buffer, byteOffset, byteLength).template As<v8::Value>();
            case Reflect::ScalarElementKind::Int8:
                return v8::Int8Array::New(buffer, byteOffset, byteLength).template As<v8::Value>();
            case Reflect::ScalarElementKind::Int16:
                return v8::Int16Array::New(buffer, byteOffset, byteLength / 2).template As<v8::Value>();
            case Reflect::ScalarElementKind::Uint16:
                return v8::Uint16Array::New(buffer, byteOffset, byteLength / 2).template As<v8::Value>();
            case Reflect::ScalarElementKind::Int32:
                return v8::Int32Array::New(buffer, byteOffset, byteLength / 4).template As<v8::Value>();
            case Reflect::ScalarElementKind::Uint32:
                return v8::Uint32Array::New(buffer, byteOffset, byteLength / 4).template As<v8::Value>();
            case Reflect::ScalarElementKind::Int64:
                return v8::BigInt64Array::New(buffer, byteOffset, byteLength / 8).template As<v8::Value>();
            case Reflect::ScalarElementKind::Uint64:
                return v8::BigUint64Array::New(buffer, byteOffset, byteLength / 8).template As<v8::Value>();
            case Reflect::ScalarElementKind::Float32:
                return v8::Float32Array::New(buffer, byteOffset, byteLength / 4).template As<v8::Value>();
            case Reflect::ScalarElementKind::Float64:
                return v8::Float64Array::New(buffer, byteOffset, byteLength / 8).template As<v8::Value>();
            }
            return v8::Uint8Array::New(buffer, byteOffset, byteLength).template As<v8::Value>();
        }

    } // namespace

    void ClearReflectAllocatorIsolate(v8::Isolate* isolate) noexcept {
        v8::Isolate* expected = isolate;
        if (gReflectAllocatorIsolate.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel)) {
            Reflect::Detail::SetBufferSandboxAllocator(nullptr);
        }
    }

    auto TypedBytesToV8(v8::Isolate* isolate, const Reflect::BridgeTypedBytes& typed)
            -> Expected<v8::Local<v8::Value>> {
        if (!typed.buffer.alive()) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::BufferDetached,
                                             "buffer has been detached or revoked");
        }
        const std::size_t byteLen  = typed.buffer.size();
        const std::size_t elemSize = Reflect::ScalarElementByteSize(typed.elementKind);
        if (!typed.asArrayBuffer && byteLen % elemSize != 0) {
            return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::AlignmentViolation,
                                             "buffer byte length (" + std::to_string(byteLen) +
                                                     ") is not a multiple of element size (" +
                                                     std::to_string(elemSize) + ")");
        }

        const auto& block = typed.buffer.block();
        if (block && block->mode() == Reflect::BufferBackingMode::SandboxManaged) {
            const auto* storePtr = static_cast<const std::shared_ptr<v8::BackingStore>*>(block->nativeBackingHandle());
            if (storePtr != nullptr && *storePtr) {
                const auto&       store      = *storePtr;
                const std::size_t byteOffset = typed.buffer.offset();
                if (typed.asArrayBuffer && byteOffset == 0 && byteLen == store->ByteLength()) {
                    if (store->IsShared()) {
                        return v8::SharedArrayBuffer::New(isolate, store).As<v8::Value>();
                    }
                    return v8::ArrayBuffer::New(isolate, store).As<v8::Value>();
                }
                if (!typed.asArrayBuffer && byteOffset % elemSize == 0) {
                    if (store->IsShared()) {
                        const auto sab = v8::SharedArrayBuffer::New(isolate, store);
                        return InstantiateTypedViewOnBuffer(sab, byteOffset, byteLen, typed.elementKind, false);
                    }
                    const auto ab = v8::ArrayBuffer::New(isolate, store);
                    return InstantiateTypedViewOnBuffer(ab, byteOffset, byteLen, typed.elementKind, false);
                }
            }
        }

        if (block && block->mode() == Reflect::BufferBackingMode::ExternalOwned) {
            const auto ab = v8::ArrayBuffer::New(isolate, byteLen);
            if (byteLen > 0) {
                const auto src = typed.buffer.span();
                if (const auto dstStore = ab->GetBackingStore();
                    dstStore && dstStore->Data() != nullptr && !src.empty()) {
                    std::memcpy(dstStore->Data(), src.data(), src.size());
                }
            }

            auto detachRec     = std::make_shared<ExternalBufferDetachRecord>();
            detachRec->isolate = isolate;
            detachRec->block   = block;
            detachRec->weakAb.Reset(isolate, ab);
            detachRec->weakAb.SetWeak(detachRec.get(), &OnExternalAbWeakCallback, v8::WeakCallbackType::kParameter);
            StateForIsolate(isolate).externalAbRecords.emplace(detachRec.get(), detachRec);

            Alka::Dispatcher dispatcher{isolate};
            detachRec->revokeHookToken = block->addRevokeHook([detachRec, dispatcher]() mutable {
                if (detachRec->detached.exchange(true, std::memory_order_acq_rel)) {
                    return;
                }
                auto doDetach = [detachRec] {
                    if (TryGetIsolateState(detachRec->isolate) == nullptr || detachRec->weakAb.IsEmpty()) {
                        return;
                    }
                    const v8::HandleScope scope(detachRec->isolate);
                    if (const auto localAb = detachRec->weakAb.Get(detachRec->isolate); !localAb.IsEmpty()) {
                        (void) localAb->Detach(v8::Local<v8::Value>{});
                    }
                };
                if (dispatcher.link() && dispatcher.link()->onIsolateThread()) {
                    doDetach();
                } else if (dispatcher.alive()) {
                    (void) dispatcher.post(std::move(doDetach));
                }
            });

            return InstantiateTypedViewOnBuffer(ab, 0, byteLen, typed.elementKind, typed.asArrayBuffer);
        }

        if (typed.buffer.isShared()) {
            auto store = v8::SharedArrayBuffer::NewBackingStore(isolate, byteLen);
            if (byteLen > 0 && store && store->Data() != nullptr) {
                const auto src = typed.buffer.span();
                if (!src.empty()) {
                    std::memcpy(store->Data(), src.data(), src.size());
                }
            }
            const auto sab = v8::SharedArrayBuffer::New(isolate, std::move(store));
            return InstantiateTypedViewOnBuffer(sab, 0, byteLen, typed.elementKind, typed.asArrayBuffer);
        }

        const auto ab = v8::ArrayBuffer::New(isolate, byteLen);
        if (byteLen > 0) {
            const auto src = typed.buffer.span();
            if (const auto dstStore = ab->GetBackingStore(); dstStore && dstStore->Data() != nullptr && !src.empty()) {
                std::memcpy(dstStore->Data(), src.data(), src.size());
            }
        }
        return InstantiateTypedViewOnBuffer(ab, 0, byteLen, typed.elementKind, typed.asArrayBuffer);
    }

    auto WrapArrayBufferViewToBridge(const v8::Local<v8::ArrayBufferView> view) -> Reflect::BridgeValue {
        const auto kind = ScalarKindOfView(view);
        if (view->HasBuffer()) {
            if (const auto ab = view->Buffer(); !ab.IsEmpty()) {
                if (auto store = ab->GetBackingStore()) {
                    auto block = std::make_shared<V8SandboxBufferBlock>(std::move(store));
                    return Reflect::BridgeValue{Reflect::BridgeTypedBytes{
                            .buffer =
                                    Reflect::ByteBuffer{
                                            std::move(block), view->ByteOffset(), view->ByteLength(), false},
                            .elementKind   = kind,
                            .asArrayBuffer = false,
                    }};
                }
            }
        }
        auto fallback = Reflect::ByteBuffer::allocate(view->ByteLength());
        if (view->ByteLength() > 0) {
            if (auto* dst = fallback.writableData(); dst != nullptr) {
                (void) view->CopyContents(dst, view->ByteLength());
            }
        }
        return Reflect::BridgeValue{Reflect::BridgeTypedBytes{
                .buffer        = std::move(fallback),
                .elementKind   = kind,
                .asArrayBuffer = false,
        }};
    }

    auto WrapArrayBufferToBridge(const v8::Local<v8::ArrayBuffer> ab) -> Reflect::BridgeValue {
        if (auto store = ab->GetBackingStore()) {
            auto block = std::make_shared<V8SandboxBufferBlock>(std::move(store));
            return Reflect::BridgeValue{Reflect::BridgeTypedBytes{
                    .buffer        = Reflect::ByteBuffer{std::move(block), 0, ab->ByteLength(), false},
                    .elementKind   = Reflect::ScalarElementKind::Uint8,
                    .asArrayBuffer = true,
            }};
        }
        return Reflect::BridgeValue{Reflect::BridgeTypedBytes{
                .buffer        = Reflect::ByteBuffer::allocate(0),
                .elementKind   = Reflect::ScalarElementKind::Uint8,
                .asArrayBuffer = true,
        }};
    }

    auto WrapSharedArrayBufferToBridge(const v8::Local<v8::SharedArrayBuffer> sab) -> Reflect::BridgeValue {
        if (auto store = sab->GetBackingStore()) {
            auto block = std::make_shared<V8SandboxBufferBlock>(std::move(store));
            return Reflect::BridgeValue{Reflect::BridgeTypedBytes{
                    .buffer        = Reflect::ByteBuffer{std::move(block), 0, sab->ByteLength(), false},
                    .elementKind   = Reflect::ScalarElementKind::Uint8,
                    .asArrayBuffer = true,
            }};
        }
        return Reflect::BridgeValue{Reflect::BridgeTypedBytes{
                .buffer        = Reflect::ByteBuffer::allocateShared(0),
                .elementKind   = Reflect::ScalarElementKind::Uint8,
                .asArrayBuffer = true,
        }};
    }

} // namespace Detail

void InstallReflectBufferAllocator(v8::Isolate* isolate) noexcept {
    if (isolate == nullptr) {
        return;
    }
    Detail::gReflectAllocatorIsolate.store(isolate, std::memory_order_release);
    Reflect::Detail::SetBufferSandboxAllocator(&Detail::AllocateV8SandboxBufferBlock);
}

auto SharedByteBufferToV8(v8::Isolate* isolate, const Reflect::ByteBuffer& buffer) -> Expected<v8::Local<v8::Value>> {
    if (isolate == nullptr) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::ObjectRevoked, "JavaScript isolate is unavailable");
    }
    const auto& block = buffer.block();
    if (!block || !block->alive()) {
        return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::BufferDetached, "shared buffer is detached");
    }
    if (block->mode() == Reflect::BufferBackingMode::SandboxManaged && block->nativeBackingHandle() != nullptr) {
        const auto* storePtr = static_cast<const std::shared_ptr<v8::BackingStore>*>(block->nativeBackingHandle());
        if (storePtr != nullptr && *storePtr && (*storePtr)->IsShared()) {
            return v8::Local<v8::Value>{v8::SharedArrayBuffer::New(isolate, *storePtr)};
        }
    }
    return Reflect::BridgeUnexpected(Reflect::BridgeErrorCode::InvalidArgument,
                                     "shared memory buffer was allocated before V8 Sandbox initialization and cannot "
                                     "be wrapped as SharedArrayBuffer");
}

} // namespace CloverNT::Core::JsHost
