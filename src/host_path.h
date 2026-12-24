#pragma once

#include <filesystem>
#include <string>
#include <string_view>

// SDL supplies UTF-8 bytes through both argv and its dialog callbacks.
// C++20 filesystem uses char8_t for UTF-8, while SDL and printf use char.
inline std::filesystem::path host_path_from_utf8(std::string_view text)
{
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

inline std::string host_path_to_utf8(const std::filesystem::path& path)
{
    const auto text = path.u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}
