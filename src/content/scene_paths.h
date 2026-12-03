#pragma once
#include <string>
#include <vector>

namespace content {
inline std::string normalizeScenePath(const std::string& path) {
    std::vector<std::string> stack;
    std::string current;
    auto flush = [&]() {
        if (current.empty() || current == ".") {
            current.clear();
            return;
        }
        if (current == "..") {
            if (!stack.empty()) {
                stack.pop_back();
            }
            current.clear();
            return;
        }
        stack.push_back(current);
        current.clear();
    };

    for (char ch : path) {
        if (ch == '/') {
            flush();
            continue;
        }
        current.push_back(ch);
    }
    flush();

    std::string out;
    for (std::size_t i = 0; i < stack.size(); ++i) {
        if (i > 0) out += "/";
        out += stack[i];
    }
    return out;
}

inline std::string resolveRelativeScenePath(const std::string& basePath, const std::string& relativePath) {
    if (relativePath.empty()) {
        return {};
    }
    if (relativePath[0] == '/') {
        return normalizeScenePath(relativePath.substr(1));
    }
    if (relativePath != "." && relativePath != ".." && relativePath.find("../") == std::string::npos && relativePath.find("./") == std::string::npos) {
        return normalizeScenePath(relativePath);
    }
    return normalizeScenePath(basePath + "/" + relativePath);
}

}
