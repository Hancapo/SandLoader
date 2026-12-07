#pragma once
#include "sandloader/loader.hpp"
#include <format>
#include <map>
#include <stdexcept>

// Minimal XML (content.xml / setup2.xml of unpacked DLC packs): elements, attributes, text; comments and
// declarations skipped. Shared by the live-interior and live change-set classifiers; the game parses the real files.
namespace sandloader::mini_xml {
struct Xml {
    std::string name, text;
    std::map<std::string, std::string> attributes;
    std::vector<Xml> children;
    const Xml* child(std::string_view tag) const {
        for (const auto& c : children)
            if (c.name == tag) return &c;
        return nullptr;
    }
    bool empty() const { return children.empty() && text.find_first_not_of(" \t\r\n") == std::string::npos; }
};
class XmlReader {
    std::string_view s_;
    std::size_t at_ = 0;
    [[noreturn]] void fail(std::string_view why) const {
        throw std::runtime_error(std::format("XML {} at byte {}", why, at_));
    }
    void skip_space() {
        while (at_ < s_.size() && std::string_view(" \t\r\n").find(s_[at_]) != std::string_view::npos) ++at_;
    }
    // Comments, declarations and processing instructions between elements.
    void skip_misc() {
        for (;;) {
            skip_space();
            if (s_.substr(at_, 4) == "<!--") {
                auto end = s_.find("-->", at_ + 4);
                if (end == std::string_view::npos) fail("comment is not closed");
                at_ = end + 3;
            } else if (s_.substr(at_, 2) == "<?" || s_.substr(at_, 2) == "<!") {
                auto end = s_.find('>', at_);
                if (end == std::string_view::npos) fail("declaration is not closed");
                at_ = end + 1;
            } else
                return;
        }
    }
    std::string word() {
        auto begin = at_;
        while (at_ < s_.size() && std::string_view(" \t\r\n/>=").find(s_[at_]) == std::string_view::npos) ++at_;
        if (begin == at_) fail("name is missing");
        return std::string(s_.substr(begin, at_ - begin));
    }
    Xml element(unsigned depth) {
        if (depth > 64) fail("nesting exceeds 64 levels");
        if (at_ >= s_.size() || s_[at_] != '<') fail("element expected");
        ++at_;
        Xml node;
        node.name = word();
        for (;;) {
            skip_space();
            if (at_ >= s_.size()) fail("tag is not closed");
            if (s_[at_] == '/') {
                if (s_.substr(at_, 2) != "/>") fail("bad empty tag");
                at_ += 2;
                return node;
            }
            if (s_[at_] == '>') {
                ++at_;
                break;
            }
            auto key = word();
            skip_space();
            if (at_ >= s_.size() || s_[at_] != '=') fail("attribute has no value");
            ++at_;
            skip_space();
            if (at_ >= s_.size() || (s_[at_] != '"' && s_[at_] != '\'')) fail("attribute value is not quoted");
            auto quote = s_[at_++];
            auto end = s_.find(quote, at_);
            if (end == std::string_view::npos) fail("attribute value is not closed");
            node.attributes[key] = std::string(s_.substr(at_, end - at_));
            at_ = end + 1;
        }
        for (;;) {
            auto next = s_.find('<', at_);
            if (next == std::string_view::npos) fail("element is not closed");
            node.text += s_.substr(at_, next - at_);
            at_ = next;
            if (s_.substr(at_, 4) == "<!--" || s_.substr(at_, 2) == "<?") {
                skip_misc();
                continue;
            }
            if (s_.substr(at_, 2) == "</") {
                at_ += 2;
                if (word() != node.name) fail("closing tag does not match " + node.name);
                skip_space();
                if (at_ >= s_.size() || s_[at_] != '>') fail("closing tag is not closed");
                ++at_;
                return node;
            }
            node.children.push_back(element(depth + 1));
        }
    }

public:
    explicit XmlReader(std::string_view text) : s_(text) {}
    Xml document() {
        if (s_.starts_with("\xef\xbb\xbf")) at_ = 3;
        skip_misc();
        auto root = element(0);
        skip_misc();
        if (at_ != s_.size()) fail("has content after the root element");
        return root;
    }
};
inline std::string trim(std::string_view text) {
    auto first = text.find_first_not_of(" \t\r\n"), last = text.find_last_not_of(" \t\r\n");
    return first == std::string_view::npos ? std::string{} : std::string(text.substr(first, last - first + 1));
}
// <name value="true"/> or <name>true</name>.
inline bool truthy(const Xml* node) {
    return node &&
           lower_ascii(trim(node->attributes.contains("value") ? node->attributes.at("value") : node->text)) == "true";
}
inline Xml parse(std::span<const std::uint8_t> bytes) {
    return XmlReader(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size())).document();
}
}  // namespace sandloader::mini_xml
