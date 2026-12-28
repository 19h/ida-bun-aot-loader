// What a user can choose with -Obun_aot:<words>, separated by commas.
//
//   no-<group>    leaves a group out:
//     comments      all comments at instructions, or only those about one topic: source, property, argument, call,
//                   control, data, note
//     pseudocode    comments at calls in the decompiler
//     handlers      functions for the handlers of exceptions, which the decompiler does not show otherwise
//     lines         extra lines, such as "try {"
//     operands      fields of structs and names of constants in instructions
//     types         a struct for each kind of object
//     prototypes    types of functions
//     registers     names of the instance and the cage in the decompiler
//     references    from code to code and data
//     folders       of the list of functions
//     strings       string literals
//     patches       ARM64: NOP instead of the numbers behind some calls, which IDA takes for traps
//   base=<hex>    loads the image at this address, a multiple of 1000h, with or without 0x in front.
//   executable    offers this loader for whole executables that contain an image; see accept_file() in loader.cpp.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bunaot {

struct Options {
    uint32_t topics { ~0u }; // a bit for each Topic
    bool pseudocode { true };
    bool handlers { true };
    bool lines { true };
    bool operands { true };
    bool types { true };
    bool prototypes { true };
    bool registers { true };
    bool references { true };
    bool folders { true };
    bool strings { true };
    bool patches { true };
    bool executable { false };
    std::optional<uint64_t> base;

    // Words that mean nothing go to `unknown`.
    static Options parse(std::string_view text, std::vector<std::string>& unknown);
};

} // namespace bunaot
