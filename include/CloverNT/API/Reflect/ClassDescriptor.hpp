#pragma once

#include <CloverNT/API/Reflect/BridgeValue.hpp>
#include <CloverNT/API/Reflect/Class.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

namespace CloverNT::Reflect {

struct PropertyDescriptor {
    using GetterFn   = auto (*)(const void* self, BorrowLease* activeLease) -> Expected<BridgeValue>;
    using SetterFn   = auto (*)(void* self, const BridgeValue& value) -> Expected<void>;
    using RawConstFn = auto (*)(const void* self) noexcept -> AnyConstRef;
    using RawMutFn   = auto (*)(void* self) noexcept -> AnyRef;

    std::string_view  name;
    const TypeSchema* schema{};
    bool              readonly{false};
    bool              transient{false};
    std::string_view  description{};
    GetterFn          get{};
    SetterFn          set{};
    RawConstFn        rawConst{};
    RawMutFn          rawMut{};
};

enum class FastScalarKind : std::uint8_t {
    None = 0,
    Void,
    Bool,
    Int32,
    Uint32,
    Float64,
};

union FastScalarSlot {
    bool          b;
    std::int32_t  i32;
    std::uint32_t u32;
    double        f64{};
};

struct FastMethodDescriptor {
    using FastInvokeFn = auto (*)(void* self, bool isConstReceiver, const FastScalarSlot* args)
            -> Expected<FastScalarSlot>;

    FastScalarKind                returnKind{FastScalarKind::None};
    std::uint8_t                  arity{0};
    std::array<FastScalarKind, 4> paramKinds{};
    FastInvokeFn                  invoke{};
};

struct MethodDescriptor {
    using InvokeFn = auto (*)(void*                        self,
                              bool                         isConstReceiver,
                              std::span<const BridgeValue> args,
                              BorrowLease*                 activeLease) -> Expected<BridgeValue>;

    std::string_view      name;
    bool                  isConst{false};
    std::size_t           minArity{};
    std::size_t           maxArity{};
    const CallableSchema* signature{};
    InvokeFn              invoke{};
    FastMethodDescriptor  fast{};
    std::string_view      description{};
};

struct CtorDescriptor {
    using ConstructFn = auto (*)(std::span<const BridgeValue> args) -> Expected<std::shared_ptr<RevocableObjectCell>>;

    std::size_t                        minArity{};
    std::size_t                        maxArity{};
    std::span<const TypeSchema* const> paramTypes{};
    ConstructFn                        construct{};
};

struct BaseCastEntry {
    using UpcastFn = auto (*)(void* derivedPtr) noexcept -> void*;

    TypeId   baseTypeId{};
    UpcastFn upcast{};
};

struct ClassDescriptor {
    std::string_view                    name;
    TypeId                              typeId{};
    const ClassDescriptor*              base{};
    std::span<const BaseCastEntry>      baseChain{};
    std::span<const PropertyDescriptor> properties{};
    std::span<const MethodDescriptor>   methods{};
    std::span<const CtorDescriptor>     ctors{};

    [[nodiscard]] auto castTo(void* instancePtr, const TypeId targetType) const noexcept -> void* {
        if (instancePtr == nullptr) {
            return nullptr;
        }
        if (typeId == targetType) {
            return instancePtr;
        }
        for (const auto& [baseTypeId, upcast]: baseChain) {
            if (baseTypeId == targetType) {
                return upcast(instancePtr);
            }
        }
        return nullptr;
    }

    [[nodiscard]] auto findProperty(const std::string_view propName) const noexcept -> const PropertyDescriptor* {
        for (const auto& prop: properties) {
            if (prop.name == propName) {
                return &prop;
            }
        }
        return base != nullptr ? base->findProperty(propName) : nullptr;
    }

    [[nodiscard]] auto findMethod(const std::string_view methodName) const noexcept -> const MethodDescriptor* {
        for (const auto& m: methods) {
            if (m.name == methodName) {
                return &m;
            }
        }
        return base != nullptr ? base->findMethod(methodName) : nullptr;
    }
};

struct InterfaceMemberRequirement {
    std::string_view name;
    bool             isMethod{false};
    bool             readonly{false};
};

struct InterfaceDescriptor {
    std::string_view                            name;
    TypeId                                      typeId{};
    std::span<const InterfaceMemberRequirement> requirements{};
};

} // namespace CloverNT::Reflect
