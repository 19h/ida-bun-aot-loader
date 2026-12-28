#include "argument_use.hpp"

#include <algorithm>

#include <unordered_set>

namespace bunaot {

using Flow = CodeStep::Flow;

bool takes_register(std::string_view prototype, uint8_t reg)
{
    static constexpr std::array<std::string_view, 8> names { "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi" };
    const size_t parameters = prototype.find('(');
    const std::string place = !prototype.contains("@<r") ? std::format("@<X{}>", reg)
                                                         : std::format("@<{}>", reg < names.size() ? names[reg] : "");
    return parameters != prototype.npos && prototype.find(place, parameters) != prototype.npos;
}

std::optional<uint8_t> register_of(std::string_view prototype, std::string_view parameter)
{
    const size_t start = prototype.find(std::format("{}@<", parameter));
    if (start == prototype.npos)
        return std::nullopt;
    prototype.remove_prefix(start + parameter.size() + 2);
    static constexpr std::array<std::string_view, 16> names {
        "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15",
    };
    const std::string_view name = prototype.substr(0, prototype.find('>'));
    if (const auto known = std::ranges::find(names, name); known != names.end())
        return static_cast<uint8_t>(known - names.begin());
    for (uint8_t reg = 0; reg < 31; ++reg) {
        if (name == std::format("X{}", reg))
            return reg;
    }
    return std::nullopt;
}

unsigned ArgumentUse::parameters_of(uint32_t source)
{
    if (m_parameters.empty()) {
        for (uint32_t number = 0; number < m_functions.closure_count(); ++number) {
            if (const std::optional<Closure> closure = m_functions.closure(number))
                m_parameters.emplace(m_image.source_of(closure->function), closure->parameters);
        }
    }
    constexpr unsigned usual = 2; // of functions that get another one, where the image does not say it
    const auto known = m_parameters.find(source);
    return known != m_parameters.end() ? known->second : usual;
}

bool ArgumentUse::can_read(uint32_t start, uint8_t reg, unsigned depth)
{
    const auto [known, is_new] = m_known.try_emplace({ start, reg }, true); // for what calls itself
    if (!is_new)
        return known->second;
    const bool result = reads(start, reg, depth);
    return known->second = result;
}

ArgumentUse::Way ArgumentUse::follow_stub(const CodeStep& step, uint8_t reg)
{
    const StubUse& stub = m_stubs.of(step.target);
    const SharedEntry* entry = m_shared.entry(m_shared.offset_in_first_copy(step.target));
    const Registers bit = register_bit(reg);
    // A function of the runtime can take what is in the register then. The declaration knows it.
    const bool may_take = stub.taken & bit || (reg < stub.given.size() && stub.given[reg] & bit);
    if (may_take && (!entry || entry->prototype.empty() || takes_register(entry->prototype, reg)))
        return Way::Reads;
    if (step.flow == Flow::Branches)
        return Way::GoesOn;
    const bool returns = stub.returns && !(entry && entry->noreturn);
    return step.flow == Flow::Calls && returns && !(stub.changed & bit) ? Way::GoesOn : Way::Ends;
}

bool ArgumentUse::reads(uint32_t start, uint8_t reg, unsigned depth)
{
    constexpr unsigned deepest = 3;
    constexpr size_t most_steps = 2000; // ways end at the first call, so that this is enough for nearly all functions
    constexpr size_t most_steps_of_all = size_t { 1 } << 23;
    const Registers bit = register_bit(reg);
    std::vector<uint32_t> open { start };
    std::unordered_set<uint32_t> seen;
    while (!open.empty()) {
        uint32_t at = open.back();
        open.pop_back();
        while (seen.insert(at).second) {
            const std::optional<CodeStep> step = code_step_at(m_image, at);
            if (!step || seen.size() > most_steps || ++m_steps > most_steps_of_all || step->access.read & bit)
                return true;
            if (step->flow == Flow::CallsAway || step->flow == Flow::JumpsAway)
                return true;
            if (step->access.written & bit || step->flow == Flow::Returns || step->flow == Flow::Stops)
                break;
            at = step->next;
            if (step->flow == Flow::GoesOn)
                continue;
            if (m_functions.unit_at(step->target) == none) {
                const Way way = follow_stub(*step, reg);
                if (way == Way::Reads)
                    return true;
                if (way == Way::Ends)
                    break;
            } else if (step->flow == Flow::Calls) {
                if (depth == deepest || can_read(step->target, reg, depth + 1))
                    return true;
                break; // a function changes all registers for arguments
            } else if (step->flow == Flow::Jumps)
                at = step->target;
            else
                open.push_back(step->target);
        }
    }
    return false;
}

} // namespace bunaot
