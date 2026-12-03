#pragma once
#include <functional>
#include <string>
class Node;
namespace settings_bridge {
inline std::function<void(const std::string&)> language;
inline std::function<void(Node*)> rebind;
inline std::function<std::string(const std::string&)> bindingText;
}
