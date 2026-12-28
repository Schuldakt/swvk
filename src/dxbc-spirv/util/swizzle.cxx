/// @file swizzle.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Vector components, write masks and swizzles
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <ostream>
#include <utility>

#include <dxbc-spirv/util/flags.hxx>
#include <dxbc-spirv/util/swizzle.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::util {

auto Swizzle::getReadMask(WriteMask accessMask) const noexcept -> WriteMask {
  WriteMask readMask;

  for (const ComponentBit Bit : eachFlag(accessMask)) {
    readMask.set(componentBit(map(Bit)));
  }

  return readMask;
}

auto Swizzle::compact(WriteMask accessMask) const noexcept -> Swizzle {
  uint32t swizzle = 0U;
  uint32t index   = 0U;

  for (const ComponentBit Bit : eachFlag(accessMask)) {
    swizzle |= encode(map(Bit), index++);
  }

  return Swizzle(static_cast<uint8t>(swizzle));
}

auto operator<<(dakt::ostream& os, Component component) -> dakt::ostream& {
  switch (component) {
    case Component::kX: return os << 'x';
    case Component::kY: return os << 'y';
    case Component::kZ: return os << 'z';
    case Component::kW: return os << 'w';
  }

  return os << "Component(" << uint32t{dakt::to_underlying(component)} << ")";
}

auto operator<<(dakt::ostream& os, ComponentBit component) -> dakt::ostream& {
  switch (component) {
    case ComponentBit::kX:
    case ComponentBit::kY:
    case ComponentBit::kZ:
    case ComponentBit::kW   : return os << componentFromBit(component);

    case ComponentBit::kNone:
    case ComponentBit::kAll : break;
  }

  return os << "ComponentBit(" << uint32t{dakt::to_underlying(component)} << ")";
}

auto operator<<(dakt::ostream& os, WriteMask mask) -> dakt::ostream& {
  for (const ComponentBit Bit : eachFlag(mask & WriteMask(ComponentBit::kAll))) {
    os << Bit;
  }

  return os;
}

auto operator<<(dakt::ostream& os, Swizzle swizzle) -> dakt::ostream& {
  return os << swizzle.x() << swizzle.y() << swizzle.z() << swizzle.w();
}

} // namespace dxbc_spv::util

DAKTLIB_END_NAMESPACE_SWVK
