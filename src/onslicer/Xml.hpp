#ifndef ONSLICER_XML_HPP
#define ONSLICER_XML_HPP

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Onslicer {

std::string xml_escape(std::string_view text);
std::string xml_unescape(std::string_view text);

// Half-open byte range in the parsed text.
struct Span
{
    size_t begin = 0;
    size_t end   = 0;
    size_t size() const { return end - begin; }
};

struct XmlAttribute
{
    std::string name;
    std::string value;      // unescaped
    Span        value_span; // between the quotes
};

struct XmlElement
{
    std::string                              name;
    std::vector<XmlAttribute>                attributes;
    std::vector<std::unique_ptr<XmlElement>> children;
    Span                                     start_tag; // from < to >, both included
    Span                                     content;   // between the tags, empty for <a/>
    Span                                     whole;

    const XmlAttribute             *attribute(std::string_view name) const;
    std::string                     value(std::string_view name) const; // empty when missing
    const XmlElement               *child(std::string_view name) const;
    std::vector<const XmlElement *> all(std::string_view name) const;
};

constexpr int    MaxXmlDepth = 64;
constexpr size_t MaxXmlBytes = 16 * 1024 * 1024;
constexpr size_t MaxXmlElements = 1000000; // each one takes much more memory than its text
// What is wrong with the text, for a message, or null. It is not parsed, so it can be no XML and still be fine here. A
// declaration is at the start and names UTF-8, if it names an encoding.
// The length is not looked at.
const char *xml_problem(std::string_view text);
inline bool is_within_xml_limits(std::string_view text) { return xml_problem(text) == nullptr; }
// Parses well-formed XML and keeps the byte position of everything, so that a value can be changed without
// touching the rest of the text. Elements named in opaque are not looked into (meshes with millions of rows), and their
// content does not count for the length and the number of elements.
std::unique_ptr<XmlElement> parse_xml(std::string_view text, const std::vector<std::string_view> &opaque = {});

// Collects replacements of byte ranges and applies them in one go. Ranges must not overlap.
class TextEdits
{
public:
    void        replace(Span span, std::string text) { m_edits.push_back({ span, std::move(text) }); }
    void        insert(size_t at, std::string text) { m_edits.push_back({ { at, at }, std::move(text) }); }
    bool        empty() const { return m_edits.empty(); }
    std::string apply(std::string_view source) const;

private:
    struct Edit
    {
        Span        span;
        std::string text;
    };
    std::vector<Edit> m_edits;
};

} // namespace Onslicer

#endif
