// Where coroutines leave the stack, and where they go on (runtime/AOTSavedFrame.h, codegen/AOTSavedFrameEmitter.cpp).
#pragma once

#include "annotations.hpp"
#include "aot_image.hpp"
#include "functions.hpp"

namespace bunaot {

// A place at which a coroutine stops. It goes on in a later turn of the event loop or at the next request.
struct Suspension {
    enum class Kind : uint8_t { Unknown, Await, Yield };

    uint32_t unit;
    uint32_t at;             // code offset of the call that saves the frame, or of the return if there is none
    Kind kind { Kind::Unknown };
    uint32_t map { none };   // word of section FrameMaps: the slots that are copied; `none` if the values are in an object
    uint32_t entry { none }; // code offset at which it goes on then; with a map, that is right behind the call
};

class Suspensions {
public:
    // Throws if the maps of the frames cannot be read.
    Suspensions(const Image&, const Functions&);

    // Lines for the comment of a function: where it awaits, where it yields, where it goes on.
    std::string describe(uint32_t unit) const;
    void annotate(Annotations&) const;

    // Ascending by unit and address.
    const std::vector<Suspension>& all() const { return m_all; }

    const std::vector<std::string>& warnings() const { return m_warnings; }

private:
    std::string kept_values(const Suspension&) const;

    const Image& m_image;
    std::vector<Suspension> m_all;
    // Units whose values are in an object, and the code of the first next().
    std::vector<std::pair<uint32_t, uint32_t>> m_starts;
    std::vector<std::string> m_warnings;
};

} // namespace bunaot
