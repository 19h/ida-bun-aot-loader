// What the code of the functions refers to: a walk over all instructions that recognizes numbers of properties,
// strings, closures, shapes and so on by where they are used.
#pragma once

#include "annotations.hpp"
#include "aot_image.hpp"
#include "constants.hpp"
#include "functions.hpp"
#include "instance.hpp"
#include "modules.hpp"
#include "numbers.hpp"
#include "objects.hpp"
#include "regexps.hpp"
#include "shared_code.hpp"

#include <memory>
#include <unordered_map>

namespace bunaot {

struct CodeFacts; // how to walk over it
struct Findings;  // what the first walk brings

class References {
public:
    // Without `regexps` it reads them again.
    References(const Image&, const InstanceLayout&, const SharedCode&, const Numbers&, const Objects&, const Constants&,
        const RegExps* regexps = nullptr);
    ~References();

    // First: names of functions and variables that only the code gives away, before Functions::finish_names().
    void collect_names(Functions&, Modules&);
    // Then: comments, references and operands of all functions.
    void annotate(const Functions&, const Modules&, Annotations&) const;

    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    void check_numbers(std::span<const Findings>);
    std::string text_of_base(const SharedEntry&) const;
    void describe_bases(Annotations&) const;
    void suggest_names(std::span<const Findings>, Functions&, Modules&);

    const Image& m_image;
    const InstanceLayout& m_instance;
    const SharedCode& m_shared;
    const Numbers& m_numbers;
    const Objects& m_objects;
    const Constants& m_constants;
    std::optional<RegExps> m_own_regexps;
    const RegExps* m_regexps;
    std::unique_ptr<CodeFacts> m_code;
    uint64_t m_wrong_spaces { ~uint64_t { 0 } }; // bits of the kinds of numbers that are not what they are taken for
    bool m_names_boxed_constants { false }; // where code compares with one
    std::unordered_map<uint32_t, uint32_t> m_owners; // module by offset in the statics; `none` if several write it
    std::unordered_map<uint32_t, std::string> m_bases; // "the builtin Map", by layout index; empty if code differs about it
    std::vector<std::string> m_warnings;
};

} // namespace bunaot
