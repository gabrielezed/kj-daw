#include "json.hpp"

#include <algorithm>

namespace kj {
namespace {

class Reader {
public:
    explicit Reader(std::string_view text) : text_(text) {}

    Json document() {
        auto value = read(0);
        space();
        if (at_ != text_.size()) fail("Unexpected text after the document");
        return value;
    }

private:
    [[noreturn]] void fail(const std::string& reason) const {
        throw Error(ErrorCode::format, "JSON byte " + std::to_string(at_) + ": " + reason);
    }
    bool digit() const { return at_ < text_.size() && text_[at_] >= '0' && text_[at_] <= '9'; }
    void space() {
        while (at_ < text_.size() && std::string_view(" \t\r\n").find(text_[at_]) != std::string_view::npos) ++at_;
    }
    bool take(char c) {
        if (at_ == text_.size() || text_[at_] != c) return false;
        ++at_;
        return true;
    }
    void word(std::string_view expected) {
        if (!text_.substr(at_).starts_with(expected)) fail("Expected a value");
        at_ += expected.size();
    }

    Json read(std::size_t depth) {
        if (depth == max_json_depth) fail("Too many nested values");
        space();
        if (at_ == text_.size()) fail("Expected a value");
        Json value;
        switch (text_[at_]) {
        case '{': object(value, depth); break;
        case '[': array(value, depth); break;
        case '"': value.kind = Json::Kind::string; value.text = string(); break;
        case 't': word("true"); value.kind = Json::Kind::boolean; value.flag = true; break;
        case 'f': word("false"); value.kind = Json::Kind::boolean; break;
        case 'n': word("null"); break;
        default: value.kind = Json::Kind::number; value.text = number();
        }
        return value;
    }

    void object(Json& value, std::size_t depth) {
        value.kind = Json::Kind::object;
        ++at_;
        space();
        if (take('}')) return;
        do {
            space();
            if (at_ == text_.size() || text_[at_] != '"') fail("Expected a quoted field name");
            auto name = string();
            if (value.find(name)) fail("Duplicate field " + json_quote(name));
            space();
            if (!take(':')) fail("Expected a colon");
            value.members.emplace_back(std::move(name), read(depth + 1));
            space();
        } while (take(','));
        if (!take('}')) fail("Expected a comma or a closing brace");
    }

    void array(Json& value, std::size_t depth) {
        value.kind = Json::Kind::array;
        ++at_;
        space();
        if (take(']')) return;
        do {
            value.items.push_back(read(depth + 1));
            space();
        } while (take(','));
        if (!take(']')) fail("Expected a comma or a closing bracket");
    }

    std::string number() {
        const auto first = at_;
        take('-');
        if (!digit()) fail("Expected a value");
        if (!take('0'))
            while (digit()) ++at_;
        const auto digits = [&] {
            if (!digit()) fail("Expected a digit");
            while (digit()) ++at_;
        };
        if (take('.')) digits();
        if (take('e') || take('E')) {
            if (!take('+')) take('-');
            digits();
        }
        return std::string(text_.substr(first, at_ - first));
    }

    unsigned unit() {
        unsigned value = 0;
        for (int i = 0; i < 4; ++i, ++at_) {
            const auto c = at_ < text_.size() ? text_[at_] : '\0';
            const auto place = std::string_view("0123456789abcdef").find(c >= 'A' && c <= 'F' ? static_cast<char>(c + 32) : c);
            if (place == std::string_view::npos) fail("Expected four hexadecimal digits");
            value = value * 16 + static_cast<unsigned>(place);
        }
        return value;
    }

    std::string string() {
        std::string out;
        ++at_;
        while (at_ < text_.size() && text_[at_] != '"') {
            const auto c = text_[at_++];
            if (static_cast<unsigned char>(c) < 0x20) fail("Control character in a string");
            if (c != '\\') {
                out += c;
                continue;
            }
            const auto escape = at_ < text_.size() ? text_[at_++] : '\0';
            const auto place = std::string_view("\"\\/bfnrt").find(escape);
            if (escape == 'u') append_utf8(out);
            else if (place != std::string_view::npos && escape) out += "\"\\/\b\f\n\r\t"[place];
            else fail("Unknown escape");
        }
        if (!take('"')) fail("Unterminated string");
        return out;
    }

    void append_utf8(std::string& out) {
        auto code = unit();
        if (code >= 0xDC00 && code < 0xE000) fail("Unpaired surrogate");
        if (code >= 0xD800 && code < 0xDC00) {
            if (!take('\\') || !take('u')) fail("Unpaired surrogate");
            const auto low = unit();
            if (low < 0xDC00 || low >= 0xE000) fail("Unpaired surrogate");
            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
        }
        const auto tail = [&](unsigned shift) { out += static_cast<char>(0x80 | ((code >> shift) & 0x3F)); };
        if (code < 0x80) out += static_cast<char>(code);
        else if (code < 0x800) out += static_cast<char>(0xC0 | (code >> 6)), tail(0);
        else if (code < 0x10000) out += static_cast<char>(0xE0 | (code >> 12)), tail(6), tail(0);
        else out += static_cast<char>(0xF0 | (code >> 18)), tail(12), tail(6), tail(0);
    }

    std::string_view text_;
    std::size_t at_{};
};

} // namespace

const Json* Json::find(std::string_view name) const noexcept {
    const auto found = std::ranges::find(members, name, &std::pair<std::string, Json>::first);
    return found == members.end() ? nullptr : &found->second;
}

Json parse_json(std::string_view text) { return Reader(text).document(); }

} // namespace kj
