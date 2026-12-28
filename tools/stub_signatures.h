// Minimal stand-ins for the parts of WTF and JavaScriptCore that the signature functions of the stubs use.
#include <algorithm>
#include <array>
#include <bit>
#include <climits>
#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#define CPU(x) SHIM_CPU_##x
#ifdef SHIM_ARM64
#define SHIM_CPU_ARM64 1
#define SHIM_CPU_X86_64 0
#else
#define SHIM_CPU_ARM64 0
#define SHIM_CPU_X86_64 1
#endif
#define ENABLE(x) 1
#define OS(x) 0
#define COMPILER(x) 0
#define USE(x) 0
#define ASSERT_ENABLED 0
#define RELEASE_ASSERT(...) do { if (!(__VA_ARGS__)) std::abort(); } while (0)
#define ASSERT(...) ((void)0)
#define RELEASE_ASSERT_UNDER_CONSTEXPR_CONTEXT(...) RELEASE_ASSERT(__VA_ARGS__)
#define ASSERT_UNDER_CONSTEXPR_CONTEXT(...) ((void)0)
#define RELEASE_ASSERT_NOT_REACHED() std::abort()
#define RELEASE_ASSERT_NOT_REACHED_UNDER_CONSTEXPR_CONTEXT() std::abort()
#define UNUSED_PARAM(x) (void)(x)
#define ALWAYS_INLINE inline
#define NEVER_INLINE
constexpr bool isX86_64() { return CPU(X86_64); }
constexpr bool isARM64() { return CPU(ARM64); }
using ASCIILiteral = std::string_view;
constexpr ASCIILiteral operator""_s(const char* s, size_t n) { return { s, n }; }
template<typename T> struct OptionSet {
    unsigned bits = 0;
    constexpr OptionSet() = default;
    constexpr OptionSet(T t) : bits(static_cast<unsigned>(t)) { }
    constexpr OptionSet(std::initializer_list<T> l) { for (T t : l) bits |= static_cast<unsigned>(t); }
    constexpr bool contains(T t) const { return bits & static_cast<unsigned>(t); }
    constexpr bool containsAll(OptionSet o) const { return (bits & o.bits) == o.bits; }
    constexpr bool isEmpty() const { return !bits; }
    friend constexpr OptionSet operator|(OptionSet a, OptionSet b) { a.bits |= b.bits; return a; }
};
namespace JSC {
#if CPU(ARM64)
namespace ARM64Registers {
enum RegisterID : int8_t { x0, x1, x2, x3, x4, x5, x6, x7, x8, x9, x10, x11, x12, x13, x14, x15, x16, x17, x18, x19, x20, x21, x22, x23, x24, x25, x26, x27, x28, fp, lr, sp, ip0 = 16, ip1 = 17, InvalidGPRReg = -1 };
enum FPRegisterID : int8_t { q0, q1, q2, q3, q4, q5, q6, q7, q8, q9, q10, q11, q12, q13, q14, q15, q16, q17, q18, q19, q20, q21, q22, q23, q24, q25, q26, q27, q28, q29, q30, q31, InvalidFPRReg = -1 };
}
using GPRReg = ARM64Registers::RegisterID; using FPRReg = ARM64Registers::FPRegisterID;
constexpr GPRReg InvalidGPRReg = ARM64Registers::InvalidGPRReg; constexpr FPRReg InvalidFPRReg = ARM64Registers::InvalidFPRReg;
#else
namespace X86Registers {
enum RegisterID : int8_t { eax, ecx, edx, ebx, esp, ebp, esi, edi, r8, r9, r10, r11, r12, r13, r14, r15, InvalidGPRReg = -1 };
enum XMMRegisterID : int8_t { xmm0, xmm1, xmm2, xmm3, xmm4, xmm5, xmm6, xmm7, xmm8, xmm9, xmm10, xmm11, xmm12, xmm13, xmm14, xmm15, InvalidFPRReg = -1 };
}
using GPRReg = X86Registers::RegisterID; using FPRReg = X86Registers::XMMRegisterID;
constexpr GPRReg InvalidGPRReg = X86Registers::InvalidGPRReg; constexpr FPRReg InvalidFPRReg = X86Registers::InvalidFPRReg;
#endif
struct MacroAssembler {
#if CPU(ARM64)
    enum ResultCondition { Overflow = 6, Signed = 4, PositiveOrZero = 5, Zero = 0, NonZero = 1 };
    static constexpr GPRReg dataTempRegister = ARM64Registers::ip0, memoryTempRegister = ARM64Registers::ip1, linkRegister = ARM64Registers::lr;
    static constexpr unsigned numberOfRegisters() { return 32; }
#else
    enum ResultCondition { Overflow = 0, Signed = 8, PositiveOrZero = 9, Zero = 4, NonZero = 5 };
    static constexpr GPRReg s_scratchRegister = X86Registers::r11;
    static constexpr unsigned numberOfRegisters() { return 16; }
#endif
};
using CCallHelpers = MacroAssembler;
struct GPRInfo {
#if CPU(ARM64)
    static constexpr unsigned numberOfArgumentRegisters = 8;
    static constexpr GPRReg callFrameRegister = ARM64Registers::fp, numberTagRegister = ARM64Registers::x27, notCellMaskRegister = ARM64Registers::x28, jitDataRegister = ARM64Registers::x26;
    static constexpr GPRReg argumentGPR0 = ARM64Registers::x0, argumentGPR1 = ARM64Registers::x1, argumentGPR2 = ARM64Registers::x2, argumentGPR3 = ARM64Registers::x3, argumentGPR4 = ARM64Registers::x4, argumentGPR5 = ARM64Registers::x5, argumentGPR6 = ARM64Registers::x6, argumentGPR7 = ARM64Registers::x7;
    static constexpr GPRReg returnValueGPR = ARM64Registers::x0, returnValueGPR2 = ARM64Registers::x1;
    static constexpr GPRReg toArgumentRegister(unsigned i) { return static_cast<GPRReg>(i); }
#else
    static constexpr unsigned numberOfArgumentRegisters = 6;
    static constexpr GPRReg callFrameRegister = X86Registers::ebp, numberTagRegister = X86Registers::r14, notCellMaskRegister = X86Registers::r15, jitDataRegister = X86Registers::r13;
    static constexpr GPRReg argumentGPR0 = X86Registers::edi, argumentGPR1 = X86Registers::esi, argumentGPR2 = X86Registers::edx, argumentGPR3 = X86Registers::ecx, argumentGPR4 = X86Registers::r8, argumentGPR5 = X86Registers::r9;
    static constexpr GPRReg returnValueGPR = X86Registers::eax, returnValueGPR2 = X86Registers::edx;
    static constexpr GPRReg toArgumentRegister(unsigned i) { constexpr GPRReg r[6] = { argumentGPR0, argumentGPR1, argumentGPR2, argumentGPR3, argumentGPR4, argumentGPR5 }; return r[i]; }
#endif
};
struct FPRInfo {
    static constexpr unsigned numberOfArgumentRegisters = 8;
    static constexpr FPRReg fpRegT0 = FPRReg(0), fpRegT1 = FPRReg(1), fpRegT2 = FPRReg(2), argumentFPR0 = FPRReg(0), argumentFPR1 = FPRReg(1), argumentFPR2 = FPRReg(2), argumentFPR3 = FPRReg(3), returnValueFPR = FPRReg(0);
    static constexpr FPRReg toArgumentRegister(unsigned i) { return static_cast<FPRReg>(i); }
};
class Reg {
public:
    constexpr Reg() = default;
    constexpr Reg(GPRReg r) : m(r) { }
    constexpr Reg(FPRReg r) : m(MacroAssembler::numberOfRegisters() + r) { }
    static constexpr Reg fromIndex(unsigned i) { Reg r; r.m = i; return r; }
    static constexpr Reg first() { return fromIndex(0); }
    constexpr Reg next() const { return fromIndex(m + 1); }
    constexpr bool isSet() const { return m != 0xff; }
    constexpr explicit operator bool() const { return isSet(); }
    constexpr unsigned index() const { return m; }
    constexpr bool isGPR() const { return m < MacroAssembler::numberOfRegisters(); }
    constexpr bool isFPR() const { return isSet() && !isGPR(); }
    constexpr GPRReg gpr() const { return static_cast<GPRReg>(m); }
    constexpr FPRReg fpr() const { return static_cast<FPRReg>(m - MacroAssembler::numberOfRegisters()); }
    friend constexpr bool operator==(const Reg&, const Reg&) = default;
private:
    uint8_t m { 0xff };
};
template<typename... R> constexpr bool noOverlap(R... r) { Reg a[] = { Reg(r)... }; for (size_t i = 0; i < sizeof...(R); ++i) for (size_t j = 0; j < i; ++j) if (a[i] == a[j]) return false; return true; }
} // namespace JSC
