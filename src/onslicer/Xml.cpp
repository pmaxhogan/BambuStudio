#include "Xml.hpp"
#include "Zip.hpp"

#include <algorithm>
#include <cstdlib>

namespace Onslicer {

std::string xml_escape(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    for (const char c : text)
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\n': out += "&#10;"; break;
        case '\r': out += "&#13;"; break;
        case '\t': out += "&#9;"; break;
        default: out += c;
        }
    return out;
}

static void append_utf8(std::string &out, unsigned long c)
{
    if (c < 0x80)
        out += char(c);
    else if (c < 0x800) {
        out += char(0xC0 | (c >> 6));
        out += char(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += char(0xE0 | (c >> 12));
        out += char(0x80 | ((c >> 6) & 0x3F));
        out += char(0x80 | (c & 0x3F));
    } else {
        out += char(0xF0 | ((c >> 18) & 0x07));
        out += char(0x80 | ((c >> 12) & 0x3F));
        out += char(0x80 | ((c >> 6) & 0x3F));
        out += char(0x80 | (c & 0x3F));
    }
}

std::string xml_unescape(std::string_view text)
{
    constexpr size_t MaxEntity = 40; // a look at all of the rest for each & would take very long
    std::string      out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size();) {
        const size_t length = text[i] == '&' ? text.substr(i, MaxEntity).find(';') : std::string_view::npos;
        if (length == std::string_view::npos) {
            out += text[i++];
            continue;
        }
        const std::string_view entity = text.substr(i + 1, length - 1);
        if (entity == "amp")
            out += '&';
        else if (entity == "lt")
            out += '<';
        else if (entity == "gt")
            out += '>';
        else if (entity == "quot")
            out += '"';
        else if (entity == "apos")
            out += '\'';
        else if (entity.size() > 1 && entity[0] == '#') {
            const bool        hex = entity[1] == 'x' || entity[1] == 'X';
            const std::string digits(entity.substr(hex ? 2 : 1));
            append_utf8(out, std::strtoul(digits.c_str(), nullptr, hex ? 16 : 10));
        } else {
            out += text[i++]; // not an entity, keep it as it is
            continue;
        }
        i += length + 1;
    }
    return out;
}

const XmlAttribute *XmlElement::attribute(std::string_view wanted) const
{
    for (const XmlAttribute &a : attributes)
        if (a.name == wanted)
            return &a;
    return nullptr;
}

std::string XmlElement::value(std::string_view wanted) const
{
    const XmlAttribute *a = attribute(wanted);
    return a ? a->value : std::string();
}

const XmlElement *XmlElement::child(std::string_view wanted) const
{
    for (const auto &c : children)
        if (c->name == wanted)
            return c.get();
    return nullptr;
}

std::vector<const XmlElement *> XmlElement::all(std::string_view wanted) const
{
    std::vector<const XmlElement *> out;
    for (const auto &c : children)
        if (c->name == wanted)
            out.push_back(c.get());
    return out;
}

namespace {

struct Parser
{
    std::string_view                     text;
    const std::vector<std::string_view> &opaque;
    size_t                               pos = 0, skipped = 0; // in opaque elements
    size_t                               elements = 0;

    void check_length(size_t at) const
    {
        if (at - skipped > MaxXmlBytes)
            throw Error("the XML is too long");
    }
    [[noreturn]] void fail(const char *what) const { throw Error("invalid XML at byte " + std::to_string(pos) + ": " + what); }
    static bool       space(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }
    void              skip_space()
    {
        while (pos < text.size() && space(text[pos]))
            ++pos;
    }
    void skip_past(std::string_view token, size_t begin = 0)
    {
        const size_t at = text.find(token, pos + begin);
        if (at == std::string_view::npos)
            fail("the text ends too early");
        pos = at + token.size();
    }
    std::string_view name()
    {
        const size_t begin = pos;
        while (pos < text.size() && !space(text[pos]) && text[pos] != '=' && text[pos] != '>' && text[pos] != '/')
            ++pos;
        if (pos == begin)
            fail("a name is missing");
        check_length(pos); // before anybody makes a copy of it
        return text.substr(begin, pos - begin);
    }

    // Moves to the next tag. Skips text, comments, CDATA and declarations.
    void next_tag()
    {
        for (;;) {
            pos = text.find('<', pos);
            if (pos == std::string_view::npos) {
                pos = text.size();
                fail("the text ends too early");
            }
            const std::string_view rest = text.substr(pos, 9);
            if (rest.substr(0, 4) == "<!--")
                skip_past("-->", 4);
            else if (rest == "<![CDATA[")
                skip_past("]]>");
            else if (rest.substr(0, 2) == "<?")
                skip_past("?>", 2);
            else if (rest.substr(0, 2) == "<!")
                skip_past(">");
            else
                return check_length(pos);
        }
    }

    // In front of the root and behind it: only spaces, comments, and <?...?> with the declaration. False at the end of the text.
    bool skip_outside()
    {
        for (;;) {
            skip_space();
            const std::string_view rest = text.substr(pos, 4);
            if (rest == "<!--")
                skip_past("-->", 4);
            else if (rest.substr(0, 2) == "<?")
                skip_past("?>", 2);
            else
                return pos < text.size();
        }
    }

    std::unique_ptr<XmlElement> element(int depth)
    {
        if (depth >= MaxXmlDepth)
            throw Error("the XML is nested too deeply");
        if (++elements > MaxXmlElements)
            throw Error("the XML has too many elements");
        auto out         = std::make_unique<XmlElement>();
        out->whole.begin = out->start_tag.begin = pos++;
        out->name                               = std::string(name());
        bool empty                              = false;
        for (;;) {
            skip_space();
            if (pos >= text.size())
                fail("the text ends inside a tag");
            if (text[pos] == '>') {
                ++pos;
                break;
            }
            if (text[pos] == '/') {
                if (text.substr(pos, 2) != "/>")
                    fail("a stray slash");
                pos += 2;
                empty = true;
                break;
            }
            XmlAttribute a;
            a.name = std::string(name());
            skip_space();
            if (pos >= text.size() || text[pos] != '=')
                fail("an attribute has no value");
            ++pos;
            skip_space();
            if (pos >= text.size() || (text[pos] != '"' && text[pos] != '\''))
                fail("an attribute value is not quoted");
            const char quote = text[pos++];
            a.value_span     = { pos, text.find(quote, pos) };
            if (a.value_span.end == std::string_view::npos)
                fail("an attribute value has no end");
            check_length(a.value_span.end);
            a.value = xml_unescape(text.substr(a.value_span.begin, a.value_span.size()));
            pos     = a.value_span.end + 1;
            out->attributes.push_back(std::move(a));
        }
        out->start_tag.end = pos;
        out->content       = { pos, pos };
        if (empty) {
            out->whole.end = pos;
            return out;
        }
        if (std::find(opaque.begin(), opaque.end(), out->name) != opaque.end()) {
            const size_t at = text.find("</" + out->name, pos);
            if (at == std::string_view::npos)
                fail("an element has no end tag");
            skipped += at - pos;
            pos = at;
        }
        for (;;) {
            next_tag();
            if (text.substr(pos, 2) == "</") {
                out->content.end = pos;
                pos += 2;
                if (name() != out->name)
                    fail("the end tag has another name");
                skip_space();
                if (pos >= text.size() || text[pos] != '>')
                    fail("a broken end tag");
                out->whole.end = ++pos;
                return out;
            }
            out->children.push_back(element(depth + 1));
        }
    }
};

} // namespace

std::unique_ptr<XmlElement> parse_xml(std::string_view text, const std::vector<std::string_view> &opaque)
{
    if (opaque.empty() && text.size() > MaxXmlBytes)
        throw Error("the XML is too long");
    Parser parser{ text, opaque };
    if (text.substr(0, 3) == "\xef\xbb\xbf")
        parser.pos = 3;
    if (!parser.skip_outside())
        parser.fail("the text ends too early");
    if (text[parser.pos] != '<' || text.substr(parser.pos, 2) == "<!")
        throw Error("the XML is not well-formed: there is something in front of its first element");
    parser.check_length(parser.pos);
    auto root = parser.element(0);
    if (parser.skip_outside())
        throw Error("the XML is not well-formed: there is something behind its first element");
    parser.check_length(parser.pos);
    return root;
}

// Each time that the declaration has the word, or somebody could put another one in front of the real one.
static bool names_only_utf8(std::string_view declaration)
{
    constexpr std::string_view Key = "encoding";
    for (size_t at = declaration.find(Key); at != std::string_view::npos; at = declaration.find(Key, at + 1)) {
        const size_t quote = declaration.find_first_not_of(" \t\r\n=", at + Key.size());
        if (quote == std::string_view::npos)
            return false;
        const std::string_view name = declaration.substr(quote + 1, declaration.find(declaration[quote], quote + 1) - quote - 1);
        if (name != "UTF-8" && name != "utf-8")
            return false;
    }
    return true;
}

const char *xml_problem(std::string_view text)
{
    static const char *const Broken = "is not well-formed XML";
    const size_t             start  = text.substr(0, 3) == "\xef\xbb\xbf" ? 3 : 0;
    // No position, too, is a place behind the end.
    const auto past = [text](std::string_view token, size_t from) {
        const size_t at = text.find(token, from);
        return at == std::string_view::npos ? at : at + token.size();
    };
    const std::string_view space = " \n\r\t";
    int                    depth = 0;
    for (size_t at = text.find('<'); at < text.size(); at = text.find('<', at)) {
        const std::string_view rest = text.substr(at, 9);
        if (rest.substr(0, 4) == "<!--")
            at = past("-->", at + 4);
        else if (rest == "<![CDATA[")
            at = past("]]>", at);
        else if (rest.substr(0, 2) == "<?") {
            const size_t end = past("?>", at + 2);
            if (rest.size() > 5 && (rest.substr(2, 3) == "xml" || rest.substr(2, 3) == "XML") && std::string_view(" \t\r\n?").find(rest[5]) != std::string_view::npos) {
                if (at != start)
                    return "has an XML declaration that is not at its start";
                if (!names_only_utf8(text.substr(at, end == std::string_view::npos ? end : end - at)))
                    return "names an encoding that this tool does not read";
            }
            at = end;
        } else if (rest.substr(0, 2) == "<!")
            return "has a DOCTYPE, which this tool does not read"; // what is in it follows other rules, and no project has one
        else if (rest.substr(0, 2) == "</") {
            if (--depth < 0)
                return Broken;
            at += 2;
        } else {
            if (++depth > MaxXmlDepth)
                return "is nested too deeply";
            // Only a value of an attribute can have a > in it. A quote can also be a part of a name.
            at = text.find_first_of(" \n\r\t/>", at);
            while (at < text.size() && text[at] != '>') {
                const size_t quote = text[at] == '=' ? text.find_first_not_of(space, at + 1) : std::string_view::npos;
                if (quote != std::string_view::npos && text[quote] != '"' && text[quote] != '\'')
                    return Broken; // nobody knows where the value ends
                at = quote == std::string_view::npos ? at + 1 : past(text.substr(quote, 1), quote + 1);
            }
            if (at < text.size() && text[at - 1] == '/')
                --depth;
        }
    }
    return nullptr;
}

std::string TextEdits::apply(std::string_view source) const
{
    std::vector<const Edit *> sorted;
    for (const Edit &e : m_edits)
        sorted.push_back(&e);
    std::stable_sort(sorted.begin(), sorted.end(), [](const Edit *a, const Edit *b) { return a->span.begin < b->span.begin; });
    std::string out;
    size_t      at = 0;
    for (const Edit *e : sorted) {
        if (e->span.begin < at || e->span.end < e->span.begin || e->span.end > source.size())
            throw Error("internal error: text edits overlap");
        out += source.substr(at, e->span.begin - at);
        out += e->text;
        at = e->span.end;
    }
    out += source.substr(at);
    return out;
}

} // namespace Onslicer
