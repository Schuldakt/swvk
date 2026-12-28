/// @file context.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief What the parts of the Direct3D 9 shader converter share
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <initializer_list>
#include <sstream>
#include <string>
#include <string_view>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/sm3/context.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/swizzle.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::sm3 {

auto ShaderContext::makeRegisterDebugName(RegisterType    type,
                                          uint32t         index,
                                          util::WriteMask mask) const -> dakt::string {
  dakt::ostringstream name;
  name << UnambiguousRegisterType{.registerType       = type,
                                  .shaderType         = info.getType(),
                                  .shaderVersionMajor = info.getVersion().major};

  // Other texture registers hold a texture coordinate and have nothing to do with a sampler
  const bool bIsConstant = type != RegisterType::kTexture || info.hasWritableTextureRegisters();

  if (options.includeDebugNames && bIsConstant) {
    if (const ConstantInfo* pInfo = constants.findConstantInfo(type, index); pInfo != nullptr) {
      name << '_' << pInfo->name;

      if (pInfo->count > 1U) {
        name << index - pInfo->index;
      }

      return name.str();
    }
  }

  // There is only one loop counter and one predicate register
  if (type != RegisterType::kLoop && type != RegisterType::kPredicate) {
    printRegisterIndex(name, type, index);
  }

  if (mask && mask != util::WriteMask(util::ComponentBit::kAll)) {
    name << '_' << mask;
  }

  return name.str();
}

void ShaderContext::addDebugName(ir::Builder&      builder,
                                 ir::SsaDef        def,
                                 dakt::string_view name) const {
  if (options.includeDebugNames) {
    builder.add(ir::Op::makeDebugName(def, name));
  }
}

void ShaderContext::addRegisterDebugName(ir::Builder&    builder,
                                         ir::SsaDef      def,
                                         RegisterType    type,
                                         uint32t         index,
                                         util::WriteMask mask) const {
  if (options.includeDebugNames) {
    builder.add(ir::Op::makeDebugName(def, makeRegisterDebugName(type, index, mask)));
  }
}

void ShaderContext::addStructDebugNames(ir::Builder&                              builder,
                                        ir::SsaDef                                def,
                                        dakt::string_view                         name,
                                        dakt::initializer_list<dakt::string_view> members) const {
  if (!options.includeDebugNames) {
    return;
  }

  builder.add(ir::Op::makeDebugName(def, name));
  uint32t index = 0U;

  for (const dakt::string_view Member : members) {
    builder.add(ir::Op::makeDebugMemberName(def, index++, Member));
  }
}

} // namespace dxbc_spv::sm3

DAKTLIB_END_NAMESPACE_SWVK
