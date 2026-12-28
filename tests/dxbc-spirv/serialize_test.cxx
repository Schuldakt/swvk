/// @file serialize_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks that shaders survive serialization
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <span>
#include <vector>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/serialize.hxx>
#include <dxbc-spirv/test_shader.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv {

namespace {

using namespace ir;

auto serialize(const Builder& builder) -> dakt::vector<uint8t> {
  const Serializer     Writer(builder);
  dakt::vector<uint8t> data(Writer.computeSerializedSize());
  return Writer.serialize(data) ? data : dakt::vector<uint8t>();
}

void checkBytes(test::Checker& checker) {
  Builder builder;
  builder.add(Op::makeFNeg(Type(ScalarType::kF32), builder.makeConstant(1U)));

  // Two instructions. Opcode, operand count, type with one member, member, operands. An operand
  // that is a definition is the distance to it.
  const dakt::vector<uint8t> Expected = {
   0x02, 0x08, 0x01, 0x04, 0x09, 0x01, 0x82, 0xA1, 0x01, 0x04, 0x0C, 0x01};
  checker.check(serialize(builder) == Expected, "serialized form");
}

void checkRoundTrip(test::Checker& checker) {
  Builder source;
  makeShader(source);

  // Different flags make different undefined values
  source.makeUndef(Type(ScalarType::kF32));
  source.add(Op::makeUndef(Type(ScalarType::kF32)).setFlags(OpFlag::kPrecise));

  const dakt::vector<uint8t> Data = serialize(source);
  Builder                    result;
  result.makeConstant(1U);

  checker.check(Deserializer(Data).deserialize(result), "deserialize");
  checker.check(serialize(result) == Data, "the same shader comes out");

  uint32t id = 0U;
  for (const Op& op : result) {
    checker.check(op.getDef() == SsaDef(++id), "definitions are in order");
  }

  for (usize size = 0U; size < Data.size(); size++) {
    checker.check(!Deserializer(dakt::span(Data).first(size)).deserialize(result),
                  "truncated data");
  }

  dakt::vector<uint8t> buffer(Data.size() - 1U);
  checker.check(!Serializer(source).serialize(buffer), "buffer that is too small");

  constexpr dakt::array<uint8t, 4> kManyOperands = {0x01, 0x08, 0x3F, 0x00};
  checker.check(!Deserializer(kManyOperands).deserialize(result), "operand count out of range");
}

auto run() -> int {
  test::Checker checker;

  checkBytes(checker);
  checkRoundTrip(checker);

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
