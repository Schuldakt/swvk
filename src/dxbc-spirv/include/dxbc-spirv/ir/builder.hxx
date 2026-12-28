/// @file builder.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Creates and edits the instructions of a shader
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_BUILDER_HXX
#define SWVK_DXBC_SPIRV_IR_BUILDER_HXX

#include <core/config>
#include <core/flags>

#include <cassert>
#include <iterator>
#include <unordered_set>
#include <utility>

#include <dxbc-spirv/ir/container.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <util/small_vector.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Doubly-linked list of operations
struct OpList {
    SsaDef head;
    SsaDef tail;
};

/// @brief An operation, its place in the instruction list and its users
///
/// If used as part of a free list, only the next link is used.
struct OpMetadata {
    /// Number of users that are stored in the object itself
    static constexpr usize kMaxEmbeddedUses = 4U;

    using UseList                           = SmallVector<SsaDef, kMaxEmbeddedUses>;

    SsaDef  prev;
    SsaDef  next;

    Op      op;

    UseList uses;
};

/// @brief Pair of iterators that can be used in a range-based loop
///
/// Can also be taken apart with a structured binding.
template <typename Iter> struct IteratorRange {
    Iter               first;
    Iter               last;

    [[nodiscard]] auto begin() const -> Iter { return first; }
    [[nodiscard]] auto end() const -> Iter { return last; }
};

/// @brief IR builder
///
/// Owns the instructions of a shader. Instructions form a list in which all declarative ones come
/// before the code. References to instructions stay valid until the instruction is removed.
class Builder {
  public:
    /// @brief Iterator over instructions
    ///
    /// Stays valid as long as the instruction it refers to is not removed.
    class Iterator {
      public:
        // NOLINTBEGIN(readability-identifier-naming): the names are the standard iterator ones
        using iterator_category = dakt::bidirectional_iterator_tag;
        using difference_type   = ptrdifft;
        using value_type        = Op;
        using reference         = const Op&;
        using pointer           = const Op*;
        // NOLINTEND(readability-identifier-naming)

        Iterator()              = default;

        Iterator(const Builder& builder DAKTLIB_LIFETIMEBOUND, SsaDef def) noexcept
            : m_builder(&builder)
            , m_def(def) {}

        [[nodiscard]] auto operator*() const -> const Op& { return m_builder->getOp(m_def); }
        [[nodiscard]] auto operator->() const -> const Op* { return &m_builder->getOp(m_def); }

        auto               operator++() -> Iterator& {
          m_def = m_builder->getNext(m_def);
          return *this;
        }

        auto operator++(int) -> Iterator {
          const Iterator Previous = *this;
          ++(*this);
          return Previous;
        }

        auto operator--() -> Iterator& {
          m_def = m_builder->getPrev(m_def);
          return *this;
        }

        auto operator--(int) -> Iterator {
          const Iterator Previous = *this;
          --(*this);
          return Previous;
        }

        [[nodiscard]] auto operator==(const Iterator& other) const noexcept -> bool = default;

      private:
        const Builder* m_builder = nullptr;
        SsaDef         m_def;
    };

    /// @brief Iterator over the users of an instruction
    ///
    /// Adding or removing users while iterating can skip users or visit them twice. Copy the uses
    /// to a container first in that case.
    class UseIterator {
      public:
        // NOLINTBEGIN(readability-identifier-naming): the names are the standard iterator ones
        using iterator_category = dakt::bidirectional_iterator_tag;
        using difference_type   = ptrdifft;
        using value_type        = Op;
        using reference         = const Op&;
        using pointer           = const Op*;
        // NOLINTEND(readability-identifier-naming)

        UseIterator()           = default;

        UseIterator(const Builder& builder DAKTLIB_LIFETIMEBOUND, SsaDef def, usize index)
            : m_builder(&builder)
            , m_uses(&builder.m_ops.at(def).uses)
            , m_index(index) {}

        [[nodiscard]] auto operator*() const -> const Op& {
          return m_builder->getOp((*m_uses)[m_index]);
        }

        [[nodiscard]] auto operator->() const -> const Op* { return &**this; }

        auto               operator++() noexcept -> UseIterator& {
          m_index++;
          return *this;
        }

        auto operator++(int) noexcept -> UseIterator {
          const UseIterator Previous = *this;
          ++(*this);
          return Previous;
        }

        auto operator--() noexcept -> UseIterator& {
          m_index--;
          return *this;
        }

        auto operator--(int) noexcept -> UseIterator {
          const UseIterator Previous = *this;
          --(*this);
          return Previous;
        }

        [[nodiscard]] auto operator==(const UseIterator& other) const noexcept -> bool = default;

      private:
        const Builder*             m_builder = nullptr;
        const OpMetadata::UseList* m_uses    = nullptr;
        usize                      m_index   = 0U;
    };

    Builder()                                  = default;
    ~Builder()                                 = default;

    // Iterators and passes keep a pointer to the builder
    Builder(const Builder&)                    = delete;
    Builder(Builder&&)                         = delete;
    auto operator=(const Builder&) -> Builder& = delete;
    auto operator=(Builder&&) -> Builder&      = delete;

    /// @brief Removes all instructions and starts with the first SSA definition again
    void clear();

    /// @returns Instruction for an SSA definition, or an unknown instruction for the null
    ///          definition
    [[nodiscard]] auto getOp(SsaDef def) const -> const Op& { return m_ops.at(def).op; }

    /// @returns Instruction that an operand of another instruction refers to. The operand must be
    ///          an SSA definition.
    [[nodiscard]] auto getOpForOperand(const Op& op, uint32t operandIndex) const -> const Op& {
      assert(operandIndex < op.getFirstLiteralOperandIndex());
      return getOp(op.getOperand(operandIndex).as<SsaDef>());
    }

    [[nodiscard]] auto getOpForOperand(SsaDef def, uint32t operandIndex) const -> const Op& {
      return getOpForOperand(getOp(def), operandIndex);
    }

    /// @returns Definition of the next instruction, or a null definition
    [[nodiscard]] auto getNext(SsaDef def) const -> SsaDef {
      return def ? m_ops.at(def).next : SsaDef();
    }

    /// @returns Definition of the previous instruction, or a null definition
    [[nodiscard]] auto getPrev(SsaDef def) const -> SsaDef {
      return def ? m_ops.at(def).prev : SsaDef();
    }

    /// @returns Number of users of an instruction
    [[nodiscard]] auto getUseCount(SsaDef def) const -> uint32t {
      return static_cast<uint32t>(m_ops.at(def).uses.size());
    }

    /// @returns Range over all users of an instruction. See @ref UseIterator.
    [[nodiscard]] auto getUses(SsaDef def) const -> IteratorRange<UseIterator> {
      return {.first = UseIterator(*this, def, 0U),
              .last  = UseIterator(*this, def, m_ops.at(def).uses.size())};
    }

    /// @brief Appends the users of an instruction to a container
    ///
    /// Creates a local copy of the use list for when iterators cannot be used.
    template <typename Uses> void getUses(SsaDef def, Uses& container) const {
      for (const SsaDef Use : m_ops.at(def).uses) {
        container.push_back(Use);
      }
    }

    /// @returns Iterator to the first instruction
    [[nodiscard]] auto begin() const noexcept -> Iterator { return iter(m_code.head); }

    /// @returns Iterator past the last instruction
    [[nodiscard]] auto end() const noexcept -> Iterator { return iter(SsaDef()); }

    /// @returns Iterator to the given instruction
    [[nodiscard]] auto iter(SsaDef def) const noexcept -> Iterator { return {*this, def}; }

    /// @returns Range over all declarative instructions
    [[nodiscard]] auto getDeclarations() const noexcept -> IteratorRange<Iterator> {
      return {.first = begin(), .last = iter(m_code_block_start)};
    }

    /// @returns Range over all instructions that are not declarative
    [[nodiscard]] auto getCode() const noexcept -> IteratorRange<Iterator> {
      return {.first = iter(m_code_block_start), .last = end()};
    }

    /// @returns Number of SSA definitions, including the null definition
    ///
    /// Not all definitions within the range are necessarily used, but passes can use this to
    /// allocate look-up tables from SSA IDs to their own metadata.
    [[nodiscard]] auto getDefCount() const noexcept -> uint32t {
      return m_ops.getMaxValidDef().getId() + 1U;
    }

    /// @returns Definition with the highest valid ID. Useful to allocate memory for containers.
    [[nodiscard]] auto getMaxValidDef() const noexcept -> SsaDef { return m_ops.getMaxValidDef(); }

    /// @brief Adds a constant. See @ref Op::makeConstant.
    template <typename... Args> auto makeConstant(Args... args) -> SsaDef {
      return add(Op::makeConstant(args...));
    }

    /// @brief Adds an undefined value
    auto makeUndef(const Type& type) -> SsaDef { return add(Op::makeUndef(type)); }

    /// @brief Adds a constant with all scalars set to zero
    auto makeConstantZero(const Type& type) -> SsaDef;

    /// @brief Changes the type of an instruction without having to rewrite all of it
    void setOpType(SsaDef def, const Type& type) {
      assert(def);
      m_ops.at(def).op.setType(type);
    }

    /// @brief Changes the flags of an instruction without having to rewrite all of it
    void setOpFlags(SsaDef def, OpFlags flags) {
      assert(def);
      m_ops.at(def).op.setFlags(flags);
    }

    /// @brief Adds an instruction
    ///
    /// Declarative instructions go to the end of the declarative block. Other ones go after the
    /// insertion cursor, which moves to the new instruction, or to the end of the code if there is
    /// no cursor. Constants and undefined values are deduplicated.
    /// @returns Definition of the instruction
    auto add(Op op) -> SsaDef;

    /// @brief Inserts an instruction before another one, or at the end if @p ref is null
    /// @returns Definition of the instruction
    auto addBefore(SsaDef ref, Op op) -> SsaDef;

    /// @brief Inserts an instruction after another one, or at the start if @p ref is null
    /// @returns Definition of the instruction
    auto addAfter(SsaDef ref, Op op) -> SsaDef;

    /// @brief Removes an instruction, which no other instruction may refer to
    /// @returns Definition of the next instruction
    auto remove(SsaDef def) -> SsaDef;

    /// @copydoc remove
    auto removeOp(const Op& op) -> SsaDef { return remove(op.getDef()); }

    /// @brief Replaces an instruction but keeps its definition
    ///
    /// Useful when a 1:1 replacement is required, or when changing operands. This must not be used
    /// on constants, which would change all their uses.
    void rewriteOp(SsaDef def, Op op);

    /// @brief Replaces all uses of a definition with another one, and removes the instruction
    /// @param oldDef Definition to replace
    /// @param newDef The replacement. If null, the instruction is only removed.
    /// @returns Definition of the instruction after the removed one
    auto rewriteDef(SsaDef oldDef, SsaDef newDef) -> SsaDef;

    /// @brief Moves a block of instructions before another instruction
    ///
    /// This only changes the order of instructions.
    /// @param ref The reference, which must not be part of the block. If null, the block moves to
    ///            the end.
    /// @param first First instruction of the block
    /// @param last Last instruction of the block
    void reorderBefore(SsaDef ref, SsaDef first, SsaDef last);

    /// @brief Sets the instruction after which @ref add inserts
    /// @param def The instruction, or null to append to the end of the code
    /// @returns The previous cursor, so that it can be set back after modifying code at a
    ///          different location
    auto setCursor(SsaDef def) noexcept -> SsaDef { return dakt::exchange(m_cursor, def); }

  private:
    struct ConstantHash {
        [[nodiscard]] auto operator()(const Op& op) const noexcept -> usize;
    };

    struct ConstantEqual {
        [[nodiscard]] auto operator()(const Op& a, const Op& b) const noexcept -> bool {
          return a.isEquivalent(b);
        }
    };

    Container<OpMetadata> m_ops;

    /// Copies of all constants and undefined values
    dakt::unordered_set<Op, ConstantHash, ConstantEqual> m_constants;

    OpList                                               m_code;
    /// First instruction that is not declarative
    SsaDef m_code_block_start;
    /// First entry in the list of unused definitions
    SsaDef m_free;
    SsaDef m_cursor;

    /// @brief Stores an instruction without adding it to the list
    /// @returns Its definition, and whether it is an existing constant that is already in the list
    auto writeOp(Op&& op) -> dakt::pair<SsaDef, bool>;

    void addUses(const Op& op);
    void removeUses(const Op& op);

    void addUse(SsaDef target, SsaDef user);
    void removeUse(SsaDef target, SsaDef user);

    /// @brief Links a block of instructions into the list. The outer links of the block are set.
    void               insertNodes(SsaDef first, SsaDef last);
    void               unlinkNodes(SsaDef first, SsaDef last);
    auto               removeNode(SsaDef def) -> SsaDef;

    auto               allocSsaDef() -> SsaDef;

    [[nodiscard]] auto lookupConstant(const Op& op) const -> SsaDef;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_BUILDER_HXX
