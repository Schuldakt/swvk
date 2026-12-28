/// @file ir_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks types, operands and instructions of the intermediate representation
/// @version 0.1
/// @date 2026-12-25

#include <core/config>
#include <core/flags>

#include <cstdlib>
#include <functional>
#include <limits>
#include <sstream>
#include <string>
#include <utility>

#include <dxbc-spirv/ir/ir.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using namespace ir;

template <typename T> auto print(const T& value) -> dakt::string {
  dakt::ostringstream stream;
  stream << value;
  return stream.str();
}

void checkBasicTypes(test::Checker& checker) {
  constexpr BasicType kVector(ScalarType::kF16, 3U);
  constexpr uint32t   kVectorBytes = 6U;

  checker.check(kVector.isVector()
                  && kVector.isFloatType()
                  && !kVector.isIntType()
                  && kVector.getVectorSize()
                  == 3U
                  && kVector.byteSize()
                  == kVectorBytes
                  && kVector.byteAlignment()
                  == 2U,
                "vector");
  checker.check(BasicType().isVoidType()
                  && BasicType().getVectorSize()
                  == 0U
                  && BasicType()
                  == ScalarType::kVoid,
                "void");
  checker.check(BasicType(ScalarType::kU32, 1U)
                  == ScalarType::kU32
                  && BasicType(ScalarType::kU32, 2U)
                  != ScalarType::kU32,
                "scalar comparison");
  checker.check(BasicType(ScalarType::kMinI16).isMinPrecisionType()
                  && BasicType(ScalarType::kMinI16).isSignedIntType()
                  && BasicType(ScalarType::kUnknown).isNumericType()
                  && BasicType(ScalarType::kBool).isBoolType()
                  && !BasicType(ScalarType::kBool).isNumericType(),
                "categories");
  checker.check(BasicType::of<int16t>()
                  == ScalarType::kI16
                  && BasicType::of<uint64t>()
                  == ScalarType::kU64
                  && BasicType::of<bool>()
                  == ScalarType::kBool
                  && BasicType::of<Float16>(3U)
                  == kVector
                  && BasicType::of<double>()
                  == ScalarType::kF64,
                "types of C++ types");
}

void checkTypes(test::Checker& checker) {
  constexpr uint32t kInner  = 5U;
  constexpr uint32t kStride = 32U;

  // Members at 0, 8 and 24
  Type type;
  type.addStructMember(ScalarType::kU16)
    .addStructMember(ScalarType::kF64, 2U)
    .addStructMember(ScalarType::kU32);
  checker.check(type.isStructType()
                  && type.byteSize()
                  == kStride
                  && type.byteOffset(1U)
                  == sizeof(double)
                  && type.byteOffset(2U)
                  == 3U
                  * sizeof(double)
                  && type.computeScalarIndex(2U)
                  == 3U
                  && type.computeFlattenedScalarCount()
                  == 4U,
                "struct layout");
  checker.check(type.resolveFlattenedType(2U)
                  == ScalarType::kF64
                  && type.resolveFlattenedType(4U)
                  == ScalarType::kU16,
                "flattened types");

  const Type Element = type;
  type.addArrayDimensions(kInner, 0U);
  checker.check(type.isUnboundedArray()
                  && !type.isSizedArray()
                  && type.getArrayDimensions()
                  == 2U
                  && type.byteSize()
                  == kInner
                  * kStride
                  && type.byteOffset(2U)
                  == 2U
                  * kInner
                  * kStride,
                "unbounded array");
  checker.check(print(type) == "{u16,f64x2,u32}[5][]", "print");

  const Type Row = type.getSubType(0U);
  checker.check(Row.isSizedArray()
                  && Row.computeTopLevelMemberCount()
                  == kInner
                  && Row.getSubType(1U)
                  == Element
                  && Row.getSubType(1U).getSubType(1U)
                  == Type(ScalarType::kF64, 2U)
                  && Type(ScalarType::kF64, 2U).getSubType(1U)
                  == ScalarType::kF64
                  && Type(ScalarType::kF64).getSubType(0U).isVoidType(),
                "sub types");
  checker.check(dakt::hash<Type>()(Row.getSubType(0U))
                  == dakt::hash<Type>()(Element)
                  && dakt::hash<Type>()(Row)
                  != dakt::hash<Type>()(Element),
                "hash");

  Type resized = Row;
  resized.setArraySize(0U, 1U);
  resized.setArraySize(1U, 1U);
  checker.check(resized != Row && resized.getArraySize(0U) == 1U && resized.getArraySize(1U) == 0U,
                "array size");
}

void checkOperands(test::Checker& checker) {
  constexpr uint64t kMinusOne = dakt::numeric_limits<uint64t>::max();
  constexpr uint32t kOneFloat = 0x3F800000U;
  constexpr uint32t kOneHalf  = 0x3C00U;
  constexpr double  kNumber   = 0.1;

  checker.check(Operand(int8t{-1}).as<uint64t>()
                  == kMinusOne
                  && Operand(int8t{-1}).as<uint8t>()
                  == dakt::numeric_limits<uint8t>::max()
                  && Operand(kMinusOne).as<int32t>()
                  == -1,
                "integers are sign-extended");
  checker.check(Operand(1.0F).as<uint64t>()
                  == kOneFloat
                  && Operand(1.0F).as<float>()
                  == 1.0F
                  && Operand(kNumber).as<double>()
                  == kNumber
                  && Operand(Float16(1.0F)).as<uint32t>()
                  == kOneHalf
                  && Operand(Float16(1.0F)).as<Float16>()
                  == Float16(1.0F),
                "floats");
  checker.check(
    Operand(true).as<uint32t>() == 1U && Operand(2U).as<bool>() && !Operand().as<bool>(),
    "booleans");
  checker.check(Operand(BuiltIn::kDepth).as<BuiltIn>()
                  == BuiltIn::kDepth
                  && Operand(UavFlag::kReadOnly | UavFlag::kCoherent).as<uint32t>()
                  == 3U
                  && Operand(3U).as<UavFlags>().test(UavFlag::kReadOnly)
                  && Operand(SsaDef(3U)).as<SsaDef>()
                  == SsaDef(3U),
                "enums, flags and definitions");
}

void checkOps(test::Checker& checker) {
  const Type Float(ScalarType::kF32);

  Op         op = Op::makeFMad(Float, SsaDef(1U), SsaDef(2U), SsaDef(3U));
  op.setFlags(OpFlag::kPrecise).setSsaDef(SsaDef(4U));
  checker.check(op.getOpCode()
                  == OpCode::kFMad
                  && op.getType()
                  == ScalarType::kF32
                  && op.getOperandCount()
                  == 3U
                  && op.getFirstLiteralOperandIndex()
                  == 3U
                  && op.getOperand(2U).as<SsaDef>()
                  == SsaDef(3U)
                  && op.getOperand(3U)
                  == Operand()
                  && !op.isDeclarative(),
                "instruction");

  Op copy = op;
  copy.setSsaDef(SsaDef());
  checker.check(copy.isEquivalent(op), "the definition does not matter");
  copy.setOperand(0U, SsaDef(2U));
  checker.check(!copy.isEquivalent(op), "operands matter");

  const Op Moved = dakt::move(op);
  checker.check(Moved.getDef() == SsaDef(4U) && Moved.getFlags().test(OpFlag::kPrecise), "move");
  op = Op::makeConstant(0.0F, 1.0F);
  checker.check(op.isConstant()
                  && op.isDeclarative()
                  && op.getType()
                  == Type(ScalarType::kF32, 2U)
                  && op.getOperand(1U).as<float>()
                  == 1.0F
                  && op.getFirstLiteralOperandIndex()
                  == 0U,
                "constant");

  const Op Spec = Op::makeDclSpecConstant(Float, SsaDef(1U), 2U, 1.0F);
  const Op Case = Op::makeScopedSwitchCase(SsaDef(1U), -1);
  const Op Vec  = Op::makeCompositeConstruct(Type(ScalarType::kF32, 2U), SsaDef(1U), SsaDef(2U));
  const Op Same = Op::makeEvalIsSame(Type(ScalarType::kBool), SsaDef(1U), SsaDef(2U));
  const Op Keep = Op::makeDrain(Float, SsaDef(1U), SsaDef(2U));
  checker.check(Spec.getOperand(2U).as<float>()
                  == 1.0F
                  && Spec.getFirstLiteralOperandIndex()
                  == 1U
                  && Case.getOperand(1U).as<int32t>()
                  == -1
                  && Vec.getOperandCount()
                  == 2U
                  && Same.getOperandCount()
                  == 2U
                  && Keep.getOperandCount()
                  == 2U,
                "instructions with operands of any type or number");
}

void checkStrings(test::Checker& checker) {
  // Eight characters fill one operand, without a null character at the end
  const Op Full  = Op::makeDebugName(SsaDef(1U), "abcdefgh");
  const Op Long  = Op::makeSemantic(SsaDef(1U), 3U, "abcdefghi");
  const Op Empty = Op::makeDebugMemberName(SsaDef(1U), 2U, "");

  checker.check(Full.getOperandCount() == 2U && Full.getLiteralString(1U) == "abcdefgh",
                "8 characters");
  checker.check(Long.getOperandCount() == 4U && Long.getLiteralString(2U) == "abcdefghi",
                "9 characters");
  checker.check(Empty.getOperandCount() == 3U && Empty.getLiteralString(2U).empty(),
                "no characters");
}

void checkPrinting(test::Checker& checker) {
  constexpr uint8t kPatch   = 9U;
  constexpr uint8t kInvalid = 60U;

  checker.check(
    print(OpCode::kFMulLegacy) == "FMulLegacy" && print(OpCode::kUnknown) == "OpCode(0)", "opcode");
  checker.check(
    print(OpFlag::kPrecise | OpFlag::kNoNan) == "precise|nonan" && print(OpFlags()) == "None",
    "flags");
  checker.check(print(static_cast<PrimitiveType>(kPatch))
                  == "Patch<3>"
                  && print(PrimitiveType::kQuads)
                  == "Quads",
                "primitive type");
  checker.check(print(SsaDef(3U)) == "%3" && print(SsaDef()) == "null", "definition");
  checker.check(print(static_cast<BuiltIn>(kInvalid)) == "BuiltIn(60)", "unknown value");
  checker.check(primitiveVertexCount(static_cast<PrimitiveType>(kPatch)) == 3U, "patch size");
}

auto run() -> int {
  test::Checker checker;

  checkBasicTypes(checker);
  checkTypes(checker);
  checkOperands(checker);
  checkOps(checker);
  checkStrings(checker);
  checkPrinting(checker);

  return checker.exitCode();
}

} // namespace

} // namespace dxbc_spv

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::dxbc_spv::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
