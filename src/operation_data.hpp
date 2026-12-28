// What the arguments of runtime operations refer to: literals and requests (runtime/AOTOperationData.h).
#pragma once

#include "annotations.hpp"
#include "aot_image.hpp"
#include "instance.hpp"

#include <unordered_map>

namespace bunaot {

class Objects;

class OperationData {
public:
    OperationData(const Image&, const InstanceLayout&, uint32_t module_count);

    // Text for a place in the tables `requests` and `data`, given in bytes. "" for a place where nothing starts.
    std::string request(uint32_t offset, const Objects&) const;
    std::string literal(uint32_t offset) const;
    // Row of table bigIntConstants.
    std::string big_int(uint32_t number) const;

    // Places in the statics that keep a literal once it is made, with the place of its request.
    const std::unordered_map<uint32_t, uint32_t>& literal_cells() const { return m_literal_cells; }

    void annotate(Annotations&) const;

    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    // image/AOTNumbering.h
    enum class RequestKind : uint8_t {
        NewClass,
        TemplateObject,
        DirectEval,
        Data,
        CollectionData,
        FormatPattern,
        ImportChecks,
        Prefetch,
        AccessorsOfLiteral,
        AccessorsInSlots,
    };
    struct Request {
        uint32_t word; // where it starts in the table
        RequestKind kind;
    };
    class RequestReader;
    class LiteralWriter;

    void read_data();
    void read_requests();

    std::string constant(uint32_t number) const;
    std::string collection(uint32_t offset) const;
    std::string prefetch(uint32_t first_word) const;
    // The first one is the locale and has no name.
    struct PatternOption {
        enum class Kind : uint8_t { String, Boolean, Number };
        Kind kind { Kind::String };
        std::string_view name {};
        std::string_view value {};
        double number { 0 };
    };
    template<typename Found> uint64_t read_pattern(uint64_t pattern, Found&&) const;
    std::string format_pattern(uint64_t pattern) const;

    const Image& m_image;
    uint32_t m_size_of_statics;
    uint32_t m_string_cells;
    uint32_t m_module_count;
    Table m_data;
    std::vector<bool> m_is_node; // by word of `data`
    Table m_request_words;
    std::vector<Request> m_requests; // ascending
    std::unordered_map<uint32_t, uint32_t> m_literal_cells;
    std::vector<std::string> m_warnings;
};

} // namespace bunaot
