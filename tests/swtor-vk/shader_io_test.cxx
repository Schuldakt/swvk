/// @file shader_io_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks shader hashes and the matching of shader stage interfaces
///
/// Both were compared with the DXVK implementations on millions of random inputs when they were
/// ported. This test keeps the documented behavior.
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <string>
#include <utility>

#include <spirv/include.hxx>
#include <support/check.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/shader_io.hxx>
#include <swtor-vk/shader_key.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

void checkShaderHash(test::Checker& checker) {
  constexpr uint32t kCodeSize               = 1'234U;

  // Twenty bytes, as a SHA-1 digest has. The fifth group folds onto the first hash word.
  constexpr dakt::array<uint8t, 20> kDigest = {
   0x01U, 0x23U, 0x45U, 0x67U, 0x89U, 0xABU, 0xCDU, 0xEFU, 0x10U, 0x32U,
   0x54U, 0x76U, 0x98U, 0xBAU, 0xDCU, 0xFEU, 0xFFU, 0x00U, 0x00U, 0x00U,
  };

  const SwvkShaderHash Vertex(VK_SHADER_STAGE_VERTEX_BIT, kCodeSize, kDigest);
  const SwvkShaderHash Fragment(VK_SHADER_STAGE_FRAGMENT_BIT, kCodeSize, kDigest);

  checker.check(Vertex.toString() == "vs.fe23456789abcdef1032547698badcfe",
                "the name is the stage and the folded digest");
  checker.check(Fragment.toString().starts_with("fs.")
                  && SwvkShaderHash().toString()
                  == "shdr.00000000000000000000000000000000",
                "stage prefixes");
  checker.check(Vertex.stage() == VK_SHADER_STAGE_VERTEX_BIT, "stage");

  checker.check(Vertex.eq(SwvkShaderHash(VK_SHADER_STAGE_VERTEX_BIT, kCodeSize, kDigest))
                  && Vertex.hash()
                  == SwvkShaderHash(VK_SHADER_STAGE_VERTEX_BIT, kCodeSize, kDigest).hash(),
                "equal inputs give equal keys");
  checker.check(
    !Vertex.eq(Fragment)
      && !Vertex.eq(SwvkShaderHash(VK_SHADER_STAGE_VERTEX_BIT, kCodeSize + 1U, kDigest)),
    "stage and size are part of the key");

  const SwvkShaderHash WithMeta(VK_SHADER_STAGE_VERTEX_BIT, kCodeSize, kDigest, kDigest);
  checker.check(!WithMeta.eq(Vertex) && SwvkHash()(WithMeta) != SwvkHash()(Vertex),
                "metadata changes the key");
}

/// @returns A user varying
auto varying(uint8t location, uint8t components, dakt::string semantic = "TEXCOORD")
  -> SwvkShaderIoVar {
  SwvkShaderIoVar var;
  var.location       = location;
  var.componentCount = components;
  var.semanticName   = dakt::move(semantic);
  return var;
}

/// @returns A built-in variable
auto builtIn(spv::BuiltIn which, uint8t components) -> SwvkShaderIoVar {
  SwvkShaderIoVar var;
  var.builtIn        = which;
  var.componentCount = components;
  return var;
}

void checkShaderIo(test::Checker& checker) {
  constexpr uint32t kMask = 0b1011U;

  SwvkShaderIo      outputs;
  outputs.add(varying(3U, 4U));
  outputs.add(varying(0U, 4U, "POSITION"));
  outputs.add(builtIn(spv::BuiltInPosition, 4U));
  outputs.add(varying(1U, 2U));

  checker.check(outputs.getVarCount()
                  == 4U
                  && outputs.getVar(0U).builtIn
                  == spv::BuiltInPosition
                  && outputs.getVar(1U).location
                  == 0U
                  && outputs.getVar(3U).location
                  == 3U,
                "variables are kept ordered: built-ins first, then by location");
  checker.check(outputs.computeMask() == kMask, "computeMask covers the user varyings");

  const auto Matches = [&outputs](const SwvkShaderIo& inputs, bool semantics) -> bool {
    return SwvkShaderIo::checkStageCompatibility(
      VK_SHADER_STAGE_FRAGMENT_BIT, inputs, VK_SHADER_STAGE_VERTEX_BIT, outputs, semantics);
  };

  SwvkShaderIo subset;
  subset.add(varying(1U, 2U));
  subset.add(varying(3U, 3U));
  checker.check(Matches(subset, false), "an input may read fewer components than are written");

  SwvkShaderIo tooWide;
  tooWide.add(varying(1U, 3U));
  checker.check(!Matches(tooWide, false), "an input may not read more components");

  SwvkShaderIo missing;
  missing.add(varying(2U, 1U));
  checker.check(!Matches(missing, false), "an input without a matching output");

  SwvkShaderIo generated;
  generated.add(builtIn(spv::BuiltInPosition, 4U));
  generated.add(builtIn(spv::BuiltInFragCoord, 4U));
  checker.check(Matches(generated, false), "built-ins the pipeline generates need no output");

  SwvkShaderIo semantics;
  semantics.add(varying(0U, 4U, "position"));
  checker.check(Matches(semantics, true), "semantic names match without regard to case");

  SwvkShaderIo wrongSemantic;
  wrongSemantic.add(varying(0U, 4U, "NORMAL"));
  checker.check(Matches(wrongSemantic, false) && !Matches(wrongSemantic, true),
                "semantics only matter when asked for");

  const SwvkShaderIo Vertex = SwvkShaderIo::forVertexBindings(kMask);
  checker.check(Vertex.getVarCount()
                  == 3U
                  && Vertex.computeMask()
                  == kMask
                  && Vertex.getVar(2U).location
                  == 3U
                  && Vertex.getVar(2U).componentCount
                  == 4U,
                "forVertexBindings makes one four-component input per binding");

  checker.check(varying(1U, 2U).eq(varying(1U, 2U))
                  && !varying(1U, 2U).eq(varying(1U, 3U))
                  && varying(1U, 2U).hash()
                  == varying(1U, 2U).hash()
                  && varying(1U, 2U).hash()
                  != varying(1U, 2U, "COLOR").hash(),
                "variables compare and hash by every field");

  checker.check(str::compareCaseInsensitive("TexCoord", "TEXCOORD")
                  && !str::compareCaseInsensitive("TEXCOORD", "TEXCOORD0")
                  && str::compareCaseInsensitive("", ""),
                "compareCaseInsensitive");
}

auto run() -> int {
  test::Checker checker;

  checkShaderHash(checker);
  checkShaderIo(checker);

  return checker.exitCode();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::run();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
