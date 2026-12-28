// Where the program keeps its classes. No table says it, only the code that makes them.
#pragma once

#include "aot_image.hpp"
#include "instance.hpp"

#include <map>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace bunaot {

struct Class;

// Classes go by their layout index.
struct ClassPlaces {
    std::map<uint32_t, uint32_t> class_of_slot;           // by offset in the statics
    std::unordered_map<uint32_t, std::string> name_of_class; // that code stores it under: `exports.Name = class`
    // What its constructor says that its objects are called: `this.name = "NotFound"`.
    std::unordered_map<uint32_t, std::string> name_of_objects;
    std::vector<std::string> warnings;
};

// `classes` ascend by their index.
ClassPlaces find_class_places(const Image&, const InstanceLayout&, std::span<const Class> classes);

} // namespace bunaot
