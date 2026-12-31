// Everything that this knows about an image, put together for a database.
#pragma once

#include "annotations.hpp"
#include "aot_image.hpp"
#include "pseudocode.hpp"

#include <functional>

namespace bunaot {

struct Analysis {
    // `progress` is called in front of each step with what it does. `topics` has a bit for each Topic to have comments on.
    // `separates_handlers`: see CodeParts.
    explicit Analysis(const Image&, const std::function<void(std::string_view)>& progress = {}, uint32_t topics = ~uint32_t { 0 },
        bool separates_handlers = true);

    // Ascending, one for each address. The end is known except for stubs, whose limit is the next item.
    std::vector<CodeItem> code;
    std::vector<CodeTail> tails;             // ascending
    std::vector<CodeExit> exits;             // of functions, in no order
    std::vector<uint32_t> numbers_in_code;   // words between instructions that are none, ascending; see CodeParts
    std::vector<uint32_t> hidden_code;       // instructions that no other one names, in no order
    Annotations notes;
    std::vector<PseudocodeComment> pseudocode; // ascending by function
    std::vector<StackArray> stack_arrays;  // see arrays_for_pseudocode()
    std::vector<std::string> declarations; // C, in the order to parse them
    std::vector<EnumType> enums;           // to be made behind the declarations
    std::vector<StructType> types;         // to be made behind the enums

    // Where an item of `code` is over at the latest: its end, or the next item and the padding in front of that.
    uint32_t end_of(const Image&, size_t index) const;

    struct EntryPoint {
        uint32_t code_start;
        std::string module;
    };
    std::vector<EntryPoint> entry_points;

    std::vector<std::string> warnings;

    struct Step {
        std::string_view name;
        double seconds;
    };
    std::vector<Step> steps;

private:
    void finish_code(const Image&);
};

} // namespace bunaot
