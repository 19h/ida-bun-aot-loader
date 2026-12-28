// The types that an analysis asks for, in the type library of a database.
#pragma once

#include "analysis.hpp"

#include <ida.hpp>
#include <bytes.hpp>
#include <typeinf.hpp>

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bunaot {

class DatabaseTypes {
public:
    // C. Each text can use the ones in front of it.
    void declare(const std::vector<std::string>& declarations);
    void create(const EnumType&);
    // False if IDA refuses it.
    bool create(const StructType&);

    // Of a declaration without a name, such as "JSValue *"; empty if it cannot be parsed.
    const tinfo_t& parse(const std::string& text);
    // By its name; empty if there is none.
    const tinfo_t& named(std::string_view name);
    tid_t id_of(std::string_view name);
    // The names that named() was asked for in vain.
    const std::vector<std::string_view>& missing() const { return m_missing; }

    // What a data item consists of: a name for a number, or C.
    struct Element {
        tinfo_t type;
        uint64_t size { 0 };   // 0 if there is no such type
        flags64_t flags { 0 }; // for create_data(), which is several times as fast as a type; 0 if only the type will do
        tid_t id { BADADDR };
    };
    const Element& element(std::string_view name);

private:
    std::unordered_map<std::string, tinfo_t> m_parsed;
    std::unordered_map<std::string_view, tinfo_t> m_named;
    std::vector<std::string_view> m_missing;
    std::unordered_map<std::string_view, tid_t> m_ids;
    std::unordered_map<std::string_view, Element> m_elements;
};

} // namespace bunaot
