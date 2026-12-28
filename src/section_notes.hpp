// Annotations for the tables of the image that the other readers only use: the strings, keys and constants, and the
// section arrays that have no reader of their own.
#pragma once

#include "annotations.hpp"
#include "aot_image.hpp"
#include "instance.hpp"
#include "objects.hpp"

namespace bunaot {

class Numbers;

class SectionNotes {
public:
    SectionNotes(const Image&, const InstanceLayout&, const Objects&);

    void annotate(Annotations&) const;

private:
    void annotate_header(Annotations&) const;
    void annotate_string_headers(Annotations&) const;
    void annotate_string_words(Annotations&) const;
    void annotate_long_strings(Annotations&) const;
    void annotate_identifiers(Annotations&) const;
    void annotate_string_constants(Annotations&) const;
    void annotate_names_of_sites(Annotations&) const;
    void annotate_frames(Annotations&) const;
    void annotate_field_table(Annotations&) const;
    void annotate_identifier_tables(Annotations&) const;
    void annotate_allocation_tables(Annotations&) const;
    void annotate_object_tables(Annotations&) const;
    void annotate_position_and_fault_tables(Annotations&) const;

    const Image& m_image;
    const InstanceLayout& m_instance;
    const Objects& m_objects;
};

} // namespace bunaot
