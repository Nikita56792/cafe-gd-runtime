#pragma once
#include <cstdint>
#include <fstream>
#include <string>
#include <unordered_map>

namespace localization {
inline std::string locale = "EN";
inline std::unordered_map<std::string, std::string> messages;

inline std::string canonicalLocale(std::string language) {
    for (char& ch : language) if (ch >= 'a' && ch <= 'z') ch -= 'a' - 'A';
    // The original CSV uses its own identifiers; accept saved standard codes
    // as well, but expose the source identifier to language-specific scripts.
    if (language == "ET") return "EE";
    if (language == "UK") return "UA";
    if (language == "ES_419" || language == "ES-419") return "ES LATAM";
    if (language == "PT_BR" || language == "PT-BR") return "BR";
    if (language == "PT_PT" || language == "PT-PT") return "PT";
    return language;
}

inline bool readSize(std::istream& stream, std::uint32_t& value) {
    unsigned char bytes[4];
    if (!stream.read(reinterpret_cast<char*>(bytes), 4)) return false;
    value = std::uint32_t(bytes[0]) | std::uint32_t(bytes[1]) << 8 |
            std::uint32_t(bytes[2]) << 16 | std::uint32_t(bytes[3]) << 24;
    return true;
}
inline bool load(const std::string& file, const std::string& language) {
    std::ifstream stream(file, std::ios::binary);
    char magic[6];
    if (!stream.read(magic, 6) || std::string(magic, 6) != "BRLOC1") return false;
    std::uint32_t count;
    if (!readSize(stream, count) || count > 100000) return false;
    std::unordered_map<std::string, std::string> next;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::string fields[2];
        for (auto& field : fields) {
            std::uint32_t length;
            if (!readSize(stream, length) || length > 1024 * 1024) return false;
            field.resize(length);
            if (!stream.read(field.data(), length)) return false;
        }
        next[fields[0]] = fields[1];
    }
    messages = std::move(next);
    locale = language;
    return true;
}
inline bool select(const std::string& language) {
    const std::string catalog = canonicalLocale(language);
    // Locale is a catalog identifier, never a filesystem path.
    if (catalog.empty() || catalog.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ _-") != std::string::npos)
        return false;
    for (const char* root : {"/vol/content/localization/", "content/localization/",
                             "ports/wiiu/content/localization/"})
        if (load(std::string(root) + catalog + ".loc", catalog)) return true;
    return false;
}
inline std::string translate(const std::string& key) {
    const auto it = messages.find(key);
    return it == messages.end() ? key : it->second;
}
}
