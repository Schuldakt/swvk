/// @file registers.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Registers that a Direct3D 9 shader can write to
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cassert>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/registers.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/flags.hxx>
#include <dxbc-spirv/util/log.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <util/string.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

using ir::Op;
using ir::ScalarType;
using ir::SsaDef;
using ir::Type;

void RegisterFile::initialize(ir::Builder& builder) {
  const auto Declare =
    [this, &builder](ScalarType type, RegisterType registerType, util::WriteMask mask) -> SsaDef {
    const SsaDef Def = builder.add(Op::makeDclTmp(Type(type), m_context->entryPoint));
    m_context->addRegisterDebugName(builder, Def, registerType, 0U, mask);
    return Def;
  };

  const uint32t AddressComponents =
    m_context->info.getVersion().major >= 2U ? util::kMaxComponents : 1U;

  for (uint32t i = 0U; i < AddressComponents; i++) {
    m_address[i] = Declare(
      ScalarType::kI32, RegisterType::kAddr, util::componentBit(static_cast<util::Component>(i)));
  }

  // Nothing uses it, since every loop declares its own counter. A pass removes it.
  Declare(ScalarType::kI32, RegisterType::kLoop, util::ComponentBit::kAll);

  for (uint32t i = 0U; i < util::kMaxComponents; i++) {
    m_predicate[i] = Declare(ScalarType::kBool,
                             RegisterType::kPredicate,
                             util::componentBit(static_cast<util::Component>(i)));
  }
}

auto RegisterFile::getOrDeclare(ir::Builder&       builder,
                                RegisterType       type,
                                uint32t            index,
                                util::ComponentBit component) -> SsaDef {
  const auto Resolve = [&builder, this, type, index, component](auto& registers) -> SsaDef {
    if (index >= registers.size()) {
      registers.resize(index + 1U);
    }

    SsaDef& def = registers[index][dakt::to_underlying(util::componentFromBit(component))];

    if (!def) {
      def = builder.add(Op::makeDclTmp(Type(ScalarType::kUnknown), m_context->entryPoint));
      m_context->addRegisterDebugName(builder, def, type, index, component);
    }

    return def;
  };

  return type == RegisterType::kTexture ? Resolve(m_textures) : Resolve(m_temps);
}

auto RegisterFile::emitLoad(ir::Builder&    builder,
                            RegisterType    registerType,
                            uint32t         index,
                            util::Swizzle   swizzle,
                            util::WriteMask mask,
                            ScalarType      type) -> SsaDef {
  Vector4 components = {};

  for (const util::ComponentBit Bit : util::eachFlag(swizzle.getReadMask(mask))) {
    const util::Component Component = util::componentFromBit(Bit);
    const SsaDef          Register  = getOrDeclare(builder, registerType, index, Bit);
    const SsaDef Scalar = builder.add(Op::makeTmpLoad(Type(ScalarType::kUnknown), Register));

    components[dakt::to_underlying(Component)] = builder.add(Op::makeConsumeAs(Type(type), Scalar));
  }

  return ir::composite(builder, ir::makeVectorType(type, mask), components, swizzle, mask);
}

auto RegisterFile::emitPredicateLoad(ir::Builder&    builder,
                                     util::Swizzle   swizzle,
                                     util::WriteMask mask) const -> SsaDef {
  Vector4 components = {};

  for (const util::ComponentBit Bit : util::eachFlag(swizzle.getReadMask(mask))) {
    const uint32t Index = dakt::to_underlying(util::componentFromBit(Bit));
    components[Index]   = builder.add(Op::makeTmpLoad(Type(ScalarType::kBool), m_predicate[Index]));
  }

  return ir::composite(
    builder, ir::makeVectorType(ScalarType::kBool, mask), components, swizzle, mask);
}

auto RegisterFile::emitAddressLoad(ir::Builder& builder, const Operand& operand) const -> SsaDef {
  const util::Component Component = operand.getRelativeAddressingSwizzle().x();

  if (operand.getRelativeAddressingRegisterType() == RegisterType::kAddr) {
    // The address register has a single component before shader model 2
    const SsaDef Register = m_address[dakt::to_underlying(Component)];
    assert(Register);
    return builder.add(Op::makeTmpLoad(Type(ScalarType::kI32), Register));
  }

  // The parser rejects all other registers
  assert(operand.getRelativeAddressingRegisterType() == RegisterType::kLoop);
  assert(Component == util::Component::kX);

  const SsaDef Counter = m_control_flow->getLoopCounter();

  if (!Counter) {
    util::logError("No valid loop counter found in current context.");
    return builder.makeUndef(Type(ScalarType::kI32));
  }

  return builder.add(Op::makeTmpLoad(Type(ScalarType::kI32), Counter));
}

auto RegisterFile::emitRelativeIndex(ir::Builder& builder, const Operand& operand) const -> SsaDef {
  const SsaDef Offset = emitAddressLoad(builder, operand);
  const SsaDef Base   = builder.makeConstant(static_cast<int32t>(operand.getIndex()));
  const SsaDef Index  = builder.add(Op::makeIAdd(Type(ScalarType::kI32), Base, Offset));

  return builder.add(Op::makeCast(Type(ScalarType::kU32), Index));
}

auto RegisterFile::emitAddressRounding(ir::Builder& builder, SsaDef scalar) -> SsaDef {
  const Type Float(ScalarType::kF32);

  scalar = builder.add(Op::makeConsumeAs(Float, scalar));
  scalar = builder.add(Op::makeFRound(Float, scalar, ir::RoundMode::kNearestEven));
  return builder.add(Op::makeConvertFtoI(Type(ScalarType::kI32), scalar));
}

auto RegisterFile::emitStore(ir::Builder&    builder,
                             const Operand&  operand,
                             util::WriteMask writeMask,
                             SsaDef          predicate,
                             SsaDef          value) -> bool {
  const ir::BasicType ValueType    = builder.getOp(value).getType().getBaseType(0U);
  const RegisterType  RegisterKind = operand.getRegisterType();
  const bool bIsAddress = RegisterKind == RegisterType::kAddr && !m_context->isPixelShader();

  // Texture registers are the same as temporary registers for the shaders that can write to them
  const bool bIsUntyped = RegisterKind
                          == RegisterType::kTemp
                          || (RegisterKind == RegisterType::kTexture && m_context->isPixelShader());

  if (!bIsAddress && !bIsUntyped && RegisterKind != RegisterType::kPredicate) {
    assert(false);
    return false;
  }

  uint32t componentIndex = 0U;

  for (const util::ComponentBit Bit : util::eachFlag(writeMask)) {
    const util::Component Component = util::componentFromBit(Bit);
    SsaDef                scalar    = ir::extractFromVector(builder, value, componentIndex);
    SsaDef                target;

    if (bIsUntyped) {
      target = getOrDeclare(builder, RegisterKind, operand.getIndex(), Bit);

      if (!ValueType.isUnknownType()) {
        scalar = builder.add(Op::makeConsumeAs(Type(ScalarType::kUnknown), scalar));
      }
    } else if (bIsAddress) {
      target = m_address[dakt::to_underlying(Component)];
      assert(target);

      if (!ValueType.isIntType()) {
        scalar = emitAddressRounding(builder, scalar);
      }
    } else {
      assert(ValueType.isBoolType());
      target = m_predicate[dakt::to_underlying(Component)];
    }

    if (predicate) {
      const SsaDef Condition = ir::extractFromVector(builder, predicate, componentIndex);
      const Type   TargetType(builder.getOp(target).getType().getBaseType(0U));
      const SsaDef OldValue = builder.add(Op::makeTmpLoad(TargetType, target));
      scalar                = builder.add(Op::makeSelect(TargetType, Condition, scalar, OldValue));
    }

    m_stores.push_back({.reg = target, .value = scalar});
    componentIndex++;
  }

  return true;
}

void RegisterFile::emitBufferedStores(ir::Builder& builder) {
  for (const Store& store : m_stores) {
    builder.add(Op::makeTmpStore(store.reg, store.value));
  }

  m_stores.clear();
}

auto RegisterFile::getOrDeclareLabel(ir::Builder& builder, const Operand& operand) -> SsaDef {
  assert(operand.getRegisterType() == RegisterType::kLabel);

  const uint32t Index = operand.getIndex();

  if (Index >= m_labels.size()) {
    m_labels.resize(Index + 1U);
  }

  SsaDef& function = m_labels[Index];

  if (!function) {
    // Declare an empty function in front of the code. The cursor moves there once the label
    // instruction is reached.
    const SsaDef Front = builder.getCode().begin()->getDef();

    function           = builder.addBefore(Front, Op::makeFunction(Type()));
    builder.addAfter(function, Op::makeFunctionEnd());
    builder.add(Op::makeDebugName(function, str::format('l', Index)));
  }

  return function;
}

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK
