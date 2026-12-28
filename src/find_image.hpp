// Finds the image in the files that Bun writes: executables, programs without the runtime, bare images.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>

namespace bunaot {

struct EmbeddedImage {
    uint64_t offset;  // of the image in the file
    uint64_t size;    // as the container states it
    uint64_t address; // where the executable has the image; 0 if the container has no addresses
    std::string_view container; // "image", "program", "ELF", "PE", "Mach-O"
};

// Returns whether all of the bytes could be read.
using Reader = std::function<bool(uint64_t offset, void* buffer, size_t size)>;

// Reads little and only what the container leads to. Files can be hostile.
std::optional<EmbeddedImage> find_image(const Reader&, uint64_t file_size);

} // namespace bunaot
