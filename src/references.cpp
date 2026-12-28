#include "references.hpp"

#include "function_walk.hpp"

namespace bunaot {

References::References(const Image& image, const InstanceLayout& instance, const SharedCode& shared, const Numbers& numbers,
    const Objects& objects, const Constants& constants, const RegExps* regexps)
    : m_image(image)
    , m_instance(instance)
    , m_shared(shared)
    , m_numbers(numbers)
    , m_objects(objects)
    , m_constants(constants)
    , m_regexps(regexps)
{
    if (!m_regexps)
        m_regexps = &m_own_regexps.emplace(image);
    m_code = std::make_unique<CodeFacts>(image, instance, shared, constants);
    try {
        m_code->read_closure_cells();
    } catch (const FormatError& error) {
        m_warnings.push_back(std::format("cannot read which functions are only made once: {}", error.what()));
    }
    try {
        m_code->read_other_labels();
    } catch (const FormatError& error) {
        m_warnings.push_back(std::format("cannot find all places that handlers and tables lead to: {}", error.what()));
    }
}

References::~References() = default;

} // namespace bunaot
