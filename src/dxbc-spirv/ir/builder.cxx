/// @file builder.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Creates and edits the instructions of a shader
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <cassert>
#include <functional>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/container.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/util/hash.hxx>
#include <util/bit.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

void Builder::clear() {
  m_ops = Container<OpMetadata>();
  m_constants.clear();

  m_code             = OpList();
  m_code_block_start = SsaDef();
  m_free             = SsaDef();
  m_cursor           = SsaDef();
}

auto Builder::makeConstantZero(const Type& type) -> SsaDef {
  return add(Op(OpCode::kConstant, OpFlags(), type, type.computeFlattenedScalarCount()));
}

auto Builder::add(Op op) -> SsaDef {
  const bool bIsDeclarative      = op.isDeclarative();
  const auto [Def, bIsDuplicate] = writeOp(dakt::move(op));

  if (bIsDuplicate) {
    return Def;
  }

  auto& metadata = m_ops.at(Def);

  if (bIsDeclarative && m_code_block_start) {
    metadata.next = m_code_block_start;
    metadata.prev = m_ops.at(m_code_block_start).prev;
  } else if (m_cursor) {
    metadata.next = m_ops.at(m_cursor).next;
    metadata.prev = m_cursor;

    m_cursor      = Def;
  } else {
    metadata.next = SsaDef();
    metadata.prev = m_code.tail;
  }

  insertNodes(Def, Def);
  return Def;
}

auto Builder::addBefore(SsaDef ref, Op op) -> SsaDef {
  const auto [Def, bIsDuplicate] = writeOp(dakt::move(op));

  if (bIsDuplicate) {
    return Def;
  }

  auto& metadata = m_ops.at(Def);
  metadata.next  = ref;
  metadata.prev  = ref ? m_ops.at(ref).prev : m_code.tail;

  insertNodes(Def, Def);
  return Def;
}

auto Builder::addAfter(SsaDef ref, Op op) -> SsaDef {
  const auto [Def, bIsDuplicate] = writeOp(dakt::move(op));

  if (bIsDuplicate) {
    return Def;
  }

  auto& metadata = m_ops.at(Def);
  metadata.prev  = ref;
  metadata.next  = ref ? m_ops.at(ref).next : m_code.head;

  insertNodes(Def, Def);
  return Def;
}

auto Builder::remove(SsaDef def) -> SsaDef {
  const Op& op = getOp(def);
  assert(op);

  removeUses(op);

  if (op.isConstant() || op.isUndef()) {
    m_constants.erase(op);
  }

  return removeNode(def);
}

void Builder::rewriteOp(SsaDef def, Op op) {
  Op& dstOp = m_ops.at(def).op;

  assert(op && !op.isConstant());
  assert(dstOp && !dstOp.isConstant());

  removeUses(dstOp);

  dstOp = dakt::move(op);
  dstOp.setSsaDef(def);

  addUses(dstOp);
}

auto Builder::rewriteDef(SsaDef oldDef, SsaDef newDef) -> SsaDef {
  assert(oldDef != newDef);

  auto& oldMetadata = m_ops.at(oldDef);

  if (newDef) {
    assert(getOp(newDef));

    for (const SsaDef User : oldMetadata.uses) {
      Op&           op       = m_ops.at(User).op;
      const uint32t RefCount = op.getFirstLiteralOperandIndex();

      for (uint32t i = 0U; i < RefCount; i++) {
        if (op.getOperand(i).as<SsaDef>() == oldDef) {
          op.setOperand(i, newDef);
        }
      }

      addUse(newDef, User);
    }
  }

  oldMetadata.uses.clear();
  return remove(oldDef);
}

void Builder::reorderBefore(SsaDef ref, SsaDef first, SsaDef last) {
  assert(first && last);
  assert(getOp(first).isDeclarative() == getOp(last).isDeclarative());
  assert(!ref || getOp(ref).isDeclarative() == getOp(first).isDeclarative());

  unlinkNodes(first, last);

  m_ops.at(first).prev = ref ? m_ops.at(ref).prev : m_code.tail;
  m_ops.at(last).next  = ref;

  insertNodes(first, last);

  if (m_code_block_start == ref) {
    m_code_block_start = first;
  }
}

auto Builder::writeOp(Op&& op) -> dakt::pair<SsaDef, bool> {
  const bool bIsUnique = op.isConstant() || op.isUndef();

  if (bIsUnique) {
    if (const SsaDef Existing = lookupConstant(op)) {
      return {Existing, true};
    }
  }

  const SsaDef Def   = allocSsaDef();
  Op&          dstOp = m_ops.at(Def).op;

  dstOp              = dakt::move(op);
  dstOp.setSsaDef(Def);

  addUses(dstOp);

  if (bIsUnique) {
    m_constants.insert(dstOp);
  }

  return {Def, false};
}

void Builder::addUses(const Op& op) {
  const uint32t RefCount = op.getFirstLiteralOperandIndex();

  for (uint32t i = 0U; i < RefCount; i++) {
    const auto Target = op.getOperand(i).as<SsaDef>();
    assert(!Target || getOp(Target));

    addUse(Target, op.getDef());
  }
}

void Builder::removeUses(const Op& op) {
  const uint32t RefCount = op.getFirstLiteralOperandIndex();

  for (uint32t i = 0U; i < RefCount; i++) {
    removeUse(op.getOperand(i).as<SsaDef>(), op.getDef());
  }
}

void Builder::addUse(SsaDef target, SsaDef user) {
  if (!target) {
    return;
  }

  auto& uses = m_ops.at(target).uses;

  if (!dakt::ranges::contains(uses, user)) {
    uses.push_back(user);
  }
}

void Builder::removeUse(SsaDef target, SsaDef user) {
  if (!target) {
    return;
  }

  // Every user is only in the list once, even if it has the definition in multiple operands
  auto& uses = m_ops.at(target).uses;

  if (const auto Entry = dakt::ranges::find(uses, user); Entry != uses.end()) {
    uses.erase(Entry);
  }
}

void Builder::insertNodes(SsaDef first, SsaDef last) {
  const SsaDef Prev = m_ops.at(first).prev;
  const SsaDef Next = m_ops.at(last).next;

  assert((!Prev && Next == m_code.head) || m_ops.at(Prev).next == Next);
  assert((!Next && Prev == m_code.tail) || m_ops.at(Next).prev == Prev);

  if (!getOp(first).isDeclarative()) {
    assert(!Next || !getOp(Next).isDeclarative());

    if (m_code_block_start == Next) {
      m_code_block_start = first;
    }
  } else {
    assert(!Prev || getOp(Prev).isDeclarative());
  }

  (Prev ? m_ops.at(Prev).next : m_code.head) = first;
  (Next ? m_ops.at(Next).prev : m_code.tail) = last;
}

void Builder::unlinkNodes(SsaDef first, SsaDef last) {
  const SsaDef Prev                          = dakt::exchange(m_ops.at(first).prev, SsaDef());
  const SsaDef Next                          = dakt::exchange(m_ops.at(last).next, SsaDef());

  (Prev ? m_ops.at(Prev).next : m_code.head) = Next;
  (Next ? m_ops.at(Next).prev : m_code.tail) = Prev;

  if (m_code_block_start == first) {
    m_code_block_start = Next;
  }
}

auto Builder::removeNode(SsaDef def) -> SsaDef {
  auto&        metadata = m_ops.at(def);
  const SsaDef Prev     = metadata.prev;

  if (m_cursor == def) {
    // Code cannot be inserted between declarations
    m_cursor = Prev && !getOp(Prev).isDeclarative() ? Prev : SsaDef();
  }

  const SsaDef Next = metadata.next;
  unlinkNodes(def, def);

  // The entry becomes the head of the list of unused definitions
  metadata      = OpMetadata();
  metadata.next = dakt::exchange(m_free, def);
  return Next;
}

auto Builder::allocSsaDef() -> SsaDef {
  if (!m_free) {
    return m_ops.allocSsaDef();
  }

  assert(!getOp(m_free));
  return dakt::exchange(m_free, dakt::exchange(m_ops.at(m_free).next, SsaDef()));
}

auto Builder::lookupConstant(const Op& op) const -> SsaDef {
  const auto Entry = m_constants.find(op);
  return Entry != m_constants.end() ? Entry->getDef() : SsaDef();
}

auto Builder::ConstantHash::operator()(const Op& op) const noexcept -> usize {
  usize hash = dakt::to_underlying(op.getOpCode());
  hash       = util::hashCombine(hash, op.getFlags().raw());
  hash       = util::hashCombine(hash, dakt::hash<Type>()(op.getType()));

  for (uint32t i = 0U; i < op.getOperandCount(); i++) {
    const auto Literal = op.getOperand(i).as<uint64t>();

    hash = util::hashCombine(hash, static_cast<uint32t>(Literal >> bit::kBitsPerDword));
    hash = util::hashCombine(hash, static_cast<uint32t>(Literal));
  }

  return hash;
}

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK
