/// @file rc_ptr_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks Rc<T> against the reference-counting behavior of the DXVK Rc class
/// @version 0.1
/// @date 2026-12-24

#include <core/config>

#include <cstdlib>
#include <functional>
#include <utility>

#include <rc/rc_ptr.hxx>
#include <support/check.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// @brief Counts references and destructions, like an RcObject that reports what happens to it
class Counted {
  public:
    explicit Counted(int& destroyed) noexcept
        : m_destroyed(&destroyed) {}

    Counted(const Counted&)                    = delete;
    Counted(Counted&&)                         = delete;
    auto operator=(const Counted&) -> Counted& = delete;
    auto operator=(Counted&&) -> Counted&      = delete;
    virtual ~Counted() { ++*m_destroyed; }

    auto               incRef() noexcept -> uint32t { return ++m_refs; }
    auto               decRef() noexcept -> uint32t { return --m_refs; }

    [[nodiscard]] auto refs() const noexcept -> uint32t { return m_refs; }

  private:
    int*    m_destroyed;
    uint32t m_refs = 0U;
};

class Derived final : public Counted {
  public:
    using Counted::Counted;
};

auto returnsNull() -> Rc<Counted> {
  return nullptr;
}

auto takesBase(const Rc<Counted>& base) -> uint32t {
  return base->refs();
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    using dakt::swvk::Counted;
    using dakt::swvk::Derived;
    using dakt::swvk::makeRc;
    using dakt::swvk::Rc;

    dakt::swvk::test::Checker checker;

    int                       destroyed = 0;

    {
      Rc<Counted> a = makeRc<Counted>(destroyed);
      checker.check(a->refs() == 1U, "makeRc takes one reference");

      Rc<Counted> b = a;
      checker.check(a->refs() == 2U && a == b, "copy takes a reference");

      // Self-assignment and self-move keep exactly one reference per pointer
      Rc<Counted>& bRef = b;
      b                 = bRef;
      checker.check(a->refs() == 2U, "self-assignment keeps the count");

      {
        // Only a's count is inspected: a self-move that dropped the reference would show here
        Rc<Counted>  s    = a;
        Rc<Counted>& sRef = s;
        s                 = dakt::move(sRef);
        checker.check(a->refs() == 3U, "self-move keeps the reference");
      }
      checker.check(a->refs() == 2U, "self-moved pointer still releases");

      Rc<Counted> c = dakt::move(b);
      checker.check(a->refs() == 2U && c == a, "move transfers the reference");

      c = nullptr;
      checker.check(!c && a->refs() == 1U && destroyed == 0, "assigning nullptr releases");
    }
    checker.check(destroyed == 1, "last reference destroys");

    {
      Rc<Derived> derived = makeRc<Derived>(destroyed);
      Rc<Counted> base    = derived;
      checker.check(base == derived && derived->refs() == 2U, "implicit upcast copy");
      checker.check(dakt::swvk::takesBase(derived) == 3U, "implicit upcast argument");

      Rc<Counted> moved = dakt::move(derived);
      checker.check(moved->refs() == 2U, "implicit upcast move transfers the reference");
      checker.check(moved.ptr() == base.ptr() && base != nullptr, "same object");
    }
    checker.check(destroyed == 2, "derived destroyed through base");

    checker.check(dakt::swvk::returnsNull() == nullptr, "return nullptr converts");

    {
      Rc<Counted> raw(new Counted(destroyed));
      Counted*    pObj = raw.unsafeExtract();
      checker.check(raw == nullptr && pObj->refs() == 1U, "unsafeExtract keeps the reference");

      Rc<Counted> adopted = Rc<Counted>::unsafeCreate(pObj);
      checker.check(adopted == pObj && pObj == adopted && adopted->refs() == 1U,
                    "unsafeCreate adopts without a reference");

      checker.check(dakt::swvk::RcHash{}(adopted) == dakt::hash<Counted*>{}(pObj),
                    "RcHash hashes the address");
    }
    checker.check(destroyed == 3, "adopted object destroyed");

    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
