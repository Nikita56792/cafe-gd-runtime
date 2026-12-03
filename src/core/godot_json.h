#pragma once

#include "timer_queue.h"
#include <cerrno>
#include <cstdlib>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string_view>

namespace godot_json {

class Parser {
    std::string_view text_;
    std::size_t position_ = 0;

    void skipSpace() {
        while (position_ < text_.size() && std::string_view(" \r\n\t").find(text_[position_]) != std::string_view::npos)
            ++position_;
    }
    char peek() const { return position_ < text_.size() ? text_[position_] : '\0'; }
    bool take(char c) {
        if (position_ >= text_.size() || text_[position_] != c) return false;
        ++position_;
        return true;
    }
    bool literal(std::string_view value) {
        if (!text_.substr(position_).starts_with(value)) return false;
        position_ += value.size();
        return true;
    }
    static bool digit(char c) { return c >= '0' && c <= '9'; }
    bool digits() {
        const auto start = position_;
        while (digit(peek())) ++position_;
        return position_ != start;
    }
    bool hex4(uint32_t& point) {
        if (text_.size() - position_ < 4) return false;
        point = 0;
        for (unsigned i = 0; i < 4; ++i) {
            const char c = text_[position_++];
            const int digit = c >= '0' && c <= '9' ? c - '0' :
                              c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                              c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (digit < 0) return false;
            point = (point << 4) | static_cast<uint32_t>(digit);
        }
        return true;
    }
    static void appendUtf8(std::string& text, uint32_t point) {
        if (point <= 0x7f) {
            text += static_cast<char>(point);
            return;
        }
        const unsigned tails = point < 0x800 ? 1 : point < 0x10000 ? 2 : 3;
        constexpr uint8_t lead[] = {0, 0xc0, 0xe0, 0xf0};
        text += static_cast<char>(lead[tails] | (point >> (tails * 6)));
        for (unsigned i = tails; i > 0; --i)
            text += static_cast<char>(0x80 | ((point >> ((i - 1) * 6)) & 0x3f));
    }
    bool escaped(std::string& value) {
        if (position_ >= text_.size()) return false;
        switch (const char c = text_[position_++]) {
        case '"': case '\\': case '/': value += c; return true;
        case 'b': value += '\b'; return true;
        case 'f': value += '\f'; return true;
        case 'n': value += '\n'; return true;
        case 'r': value += '\r'; return true;
        case 't': value += '\t'; return true;
        case 'u': {
            uint32_t point;
            if (!hex4(point)) return false;
            if (point >= 0xd800 && point <= 0xdbff) {
                uint32_t low;
                if (!literal("\\u") || !hex4(low) || low < 0xdc00 || low > 0xdfff) return false;
                point = 0x10000 + ((point - 0xd800) << 10) + (low - 0xdc00);
            } else if (point >= 0xdc00 && point <= 0xdfff) return false;
            appendUtf8(value, point);
            return true;
        }
        default: return false;
        }
    }
    bool string(std::string& value) {
        if (!take('"')) return false;
        while (position_ < text_.size()) {
            const auto c = text_[position_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (!escaped(value)) return false;
            } else {
                if (static_cast<unsigned char>(c) < 0x20) return false;
                value += c;
            }
        }
        return false;
    }
    bool number(Variant& value) {
        const auto start = position_;
        take('-');
        if (!take('0') && !digits()) return false;
        if (take('.') && !digits()) return false;
        if (take('e') || take('E')) {
            if (!take('+')) take('-');
            if (!digits()) return false;
        }
        const std::string digitsText(text_.substr(start, position_ - start));
        std::istringstream stream(digitsText);
        stream.imbue(std::locale::classic());
        double result = 0;
        if (!(stream >> result) || !std::isfinite(result)) return false;
        value = result;
        return true;
    }
    bool object(Variant& value, unsigned depth) {
        Variant::Dictionary items;
        skipSpace();
        while (!take('}')) {
            std::string key;
            if (!string(key)) return false;
            skipSpace();
            Variant item;
            if (!take(':') || !read(item, depth + 1)) return false;
            items.insert_or_assign(std::move(key), std::move(item));
            skipSpace();
            if (take('}')) break;
            if (!take(',')) return false;
            skipSpace();
        }
        value = std::move(items);
        return true;
    }
    bool array(Variant& value, unsigned depth) {
        Variant::Array items;
        skipSpace();
        while (!take(']')) {
            Variant item;
            if (!read(item, depth + 1)) return false;
            items.push_back(std::move(item));
            skipSpace();
            if (take(']')) break;
            if (!take(',')) return false;
            skipSpace();
        }
        value = items;
        return true;
    }
    bool read(Variant& value, unsigned depth) {
        if (depth >= 64) return false;
        skipSpace();
        if (take('{')) return object(value, depth);
        if (take('[')) return array(value, depth);
        if (literal("null")) { value = nullptr; return true; }
        if (literal("true")) { value = true; return true; }
        if (literal("false")) { value = false; return true; }
        if (peek() == '"') {
            std::string item;
            if (!string(item)) return false;
            value = std::move(item);
            return true;
        }
        return number(value);
    }

public:
    explicit Parser(std::string_view text) : text_(text) {}
    bool parse(Variant& value) {
        if (!read(value, 0)) return false;
        skipSpace();
        return position_ == text_.size();
    }
    int line() const { return static_cast<int>(std::count(text_.begin(), text_.begin() + position_, '\n')); }
};

class Writer {
    std::ostringstream output_;
    const std::string& indent_;
    bool sort_;
    bool fullPrecision_;

    void quote(std::string_view text) {
        output_ << '"';
        constexpr std::string_view hex = "0123456789abcdef";
        for (unsigned char c : text) {
            switch (c) {
            case '"': output_ << "\\\""; break;
            case '\\': output_ << "\\\\"; break;
            case '\n': output_ << "\\n"; break;
            case '\r': output_ << "\\r"; break;
            case '\t': output_ << "\\t"; break;
            default:
                if (c < 0x20) output_ << "\\u00" << hex[c >> 4] << hex[c & 15];
                else output_ << static_cast<char>(c);
            }
        }
        output_ << '"';
    }
    void indent(unsigned depth) {
        if (indent_.empty()) return;
        output_ << '\n';
        for (unsigned i = 0; i < depth; ++i) output_ << indent_;
    }
    void object(const Variant::Dictionary& items, unsigned depth) {
        std::vector<const Variant::Dictionary::value_type*> entries;
        entries.reserve(items.size());
        for (const auto& item : items) entries.push_back(&item);
        if (sort_) std::sort(entries.begin(), entries.end(), [](auto* a, auto* b) { return a->first < b->first; });
        output_ << '{';
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (i) output_ << ',';
            indent(depth + 1);
            quote(entries[i]->first);
            output_ << (indent_.empty() ? ":" : ": ");
            write(entries[i]->second, depth + 1);
        }
        if (!entries.empty()) indent(depth);
        output_ << '}';
    }
    void array(const Variant::Array& items, unsigned depth) {
        output_ << '[';
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (i) output_ << ',';
            indent(depth + 1);
            write(items[i], depth + 1);
        }
        if (!items.empty()) indent(depth);
        output_ << ']';
    }
    void write(const Variant& value, unsigned depth) {
        if (depth >= 64) { output_ << "null"; return; }
        std::visit([&](const auto& item) {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, std::monostate>) output_ << "null";
            else if constexpr (std::is_same_v<T, bool>) output_ << (item ? "true" : "false");
            else if constexpr (std::is_integral_v<T>) output_ << item;
            else if constexpr (std::is_floating_point_v<T>) {
                if (std::isfinite(item))
                    output_ << std::setprecision(fullPrecision_ ? std::numeric_limits<T>::max_digits10 : 14) << item;
                else output_ << "null";
            } else if constexpr (std::is_same_v<T, std::string>) quote(item);
            else if constexpr (std::is_same_v<T, Variant::ArrayRef>) {
                if (item) array(*item, depth);
                else output_ << "null";
            } else if constexpr (std::is_same_v<T, Variant::DictionaryRef>) {
                if (item) object(*item, depth);
                else output_ << "null";
            }
            else quote(value.toStr());
        }, value.value);
    }
public:
    Writer(const std::string& indentation, bool sortKeys, bool fullPrecision)
        : indent_(indentation), sort_(sortKeys), fullPrecision_(fullPrecision) {
        output_.imbue(std::locale::classic());
    }
    std::string stringify(const Variant& data) {
        write(data, 0);
        return output_.str();
    }
};

} // namespace godot_json

struct JSON {
    Variant data;
    std::string error;
    int errorLine = 0;

    static Variant parse_string(const std::string& text) {
        JSON parser;
        parser.parse(text);
        return std::move(parser.data);
    }
    static std::string stringify(const Variant& data, const std::string& indentation = "",
                                 bool sortKeys = true, bool fullPrecision = false) {
        return godot_json::Writer(indentation, sortKeys, fullPrecision).stringify(data);
    }
    int parse(const std::string& text) {
        godot_json::Parser parser(text);
        Variant result;
        if (!parser.parse(result)) {
            error = "Invalid JSON";
            errorLine = parser.line();
            data = nullptr;
            return 43; // ERR_PARSE_ERROR
        }
        error.clear();
        errorLine = 0;
        data = std::move(result);
        return 0;
    }
    std::string get_error_message() const { return error; }
    int get_error_line() const { return errorLine; }
};
