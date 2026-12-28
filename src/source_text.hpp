// What the text of a function says about its parameters. Only images that were not obfuscated have the texts.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bunaot {

struct SourceParameter {
    std::string_view text; // as it is written: a, b = 1, { p, q }, ...rest
    std::string_view name; // empty for a pattern
    bool is_rest { false };
    bool has_default { false };
};

// The parameters of the function whose text this is, or of the constructor if it is that of a class. Nothing if the
// text has no such list where one can find it without a parser.
std::optional<std::vector<SourceParameter>> parameters_in(std::string_view text, bool is_class);

} // namespace bunaot
