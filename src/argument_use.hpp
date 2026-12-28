// Whether a function can take what is in a register when a direct call goes to it. The registers of arguments can also
// have something that only an earlier use left there.
#pragma once

#include "functions.hpp"
#include "register_use.hpp"
#include "shared_code.hpp"

#include <map>
#include <optional>

namespace bunaot {

// From the declaration of a stub, which has `name@<rsi>` for each parameter.
bool takes_register(std::string_view prototype, uint8_t reg);
// The register that a parameter comes in; nothing if it has no such parameter, or not in a general register.
std::optional<uint8_t> register_of(std::string_view prototype, std::string_view parameter);

class ArgumentUse {
public:
    ArgumentUse(const Image& image, const SharedCode& shared, const Functions& functions)
        : m_image(image)
        , m_shared(shared)
        , m_functions(functions)
        , m_stubs(image)
    {
    }

    // `start` is where the call goes to in the code of `source`, `position` that of the register among all for arguments.
    // A function does not read all of its parameters: what the compiler knows about them it has made a part of the code.
    // Answers can depend on earlier ones, so ask in an order that does not depend on the workers.
    bool can_take(uint32_t source, uint32_t start, unsigned position, uint8_t reg)
    {
        return position < parameters_of(source) || can_read(start, reg, 0);
    }

private:
    unsigned parameters_of(uint32_t source);
    // False if the code writes to the register before it reads it, whichever way it goes.
    bool can_read(uint32_t start, uint8_t reg, unsigned depth);
    bool reads(uint32_t start, uint8_t reg, unsigned depth);
    enum class Way : uint8_t { Reads, GoesOn, Ends };
    Way follow_stub(const CodeStep&, uint8_t reg);

    const Image& m_image;
    const SharedCode& m_shared;
    const Functions& m_functions;
    StubUses m_stubs;
    std::unordered_map<uint32_t, uint8_t> m_parameters; // by source
    std::map<std::pair<uint32_t, uint8_t>, bool> m_known;
    size_t m_steps { 0 };
};

} // namespace bunaot
