// Instructions of a range of the code as the steps of code_walk.hpp, for searches that x86-64 and ARM64 share.
#pragma once

#include "code_walk.hpp"

namespace bunaot {

class CodeSteps {
public:
    explicit CodeSteps(const Image& image)
        : m_decoder(image)
    {
    }

    // The steps of the instruction at `at`, which must end in front of `end`. None if there is no such instruction.
    std::span<const walk::Step> decode(uint32_t at, uint32_t end)
    {
        return { m_steps.data(), m_decoder.decode(at, end, m_steps) };
    }

    // Calls found(step) for the code from `first` to `end`, whatever the jumps in it do. Passes over what is no instruction.
    template<typename Found>
    void for_each(uint32_t first, uint32_t end, Found&& found)
    {
        for (uint32_t at = first; at < end;) {
            const std::span<const walk::Step> steps = decode(at, end);
            for (const walk::Step& step : steps)
                found(step);
            at = m_steps[0].next;
        }
    }

private:
    walk::Decoder m_decoder;
    std::array<walk::Step, 3> m_steps {};
};

} // namespace bunaot
