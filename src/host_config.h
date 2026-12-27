#pragma once

#include <SDL3/SDL.h>
#include <cstdio>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// Host settings are parsed once, before the emulation worker starts.
// Keep ordered lines (including repeated keys) so one action can have
// multiple bindings, and SDL database records need not be rewritten.
namespace host_config
{
    struct line
    {
        unsigned number;
        std::string text;
    };

    using section = std::vector<line>;
    enum class load_result { missing, loaded, error };

    inline constexpr const char* filename =
#ifdef _WIN32
        "goodboy.ini";
#else
        "goodboy.conf";
#endif

    inline std::string trim(const std::string& value)
    {
        const auto first = value.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return {};
        return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
    }

    inline std::string section_name(std::string value)
    {
        for (auto& ch : value)
            if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
        return value;
    }

    inline bool assignment(const std::string& text, std::string& key, std::string& value)
    {
        const auto equal = text.find('=');
        if (equal == std::string::npos) return false;
        key = trim(text.substr(0, equal));
        value = trim(text.substr(equal + 1));
        return !key.empty();
    }

    inline load_result read_lines(const std::string& path, section& lines)
    {
        lines.clear();
        SDL_PathInfo info{};
        if (!SDL_GetPathInfo(path.c_str(), &info))
            return load_result::missing;
        if (info.type != SDL_PATHTYPE_FILE)
        {
            std::fprintf(stderr, "[Config] %s is not a regular file.\n", path.c_str());
            return load_result::error;
        }

        size_t size = 0;
        void* file = SDL_LoadFile(path.c_str(), &size);
        if (!file)
        {
            std::fprintf(stderr, "[Config] Cannot read %s: %s\n", path.c_str(), SDL_GetError());
            return load_result::error;
        }
        std::string text(static_cast<const char*>(file), size);
        SDL_free(file);
        if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
        std::istringstream input(text);
        std::string entry;
        unsigned number = 0;
        while (std::getline(input, entry))
        {
            ++number;
            entry = trim(entry);
            if (entry.empty() || entry[0] == '#' || entry[0] == ';') continue;
            if (entry.find('\0') != std::string::npos)
            {
                std::fprintf(stderr, "[Config] %s:%u: unexpected NUL byte.\n",
                    path.c_str(), number);
                lines.clear();
                return load_result::error;
            }
            lines.push_back({number, std::move(entry)});
        }
        return load_result::loaded;
    }

    class document
    {
        std::unordered_map<std::string, section> sections;
    public:
        load_result load(const std::string& path)
        {
            sections.clear();
            section lines;
            const auto result = read_lines(path, lines);
            if (result != load_result::loaded) return result;
            std::unordered_map<std::string, section> next;
            section* current = nullptr;
            for (auto& entry : lines)
            {
                if (entry.text.front() == '[')
                {
                    if (entry.text.back() != ']' ||
                        entry.text.find(']', 1) != entry.text.size() - 1 ||
                        entry.text.find('[', 1) != std::string::npos)
                    {
                        std::fprintf(stderr, "[Config] %s:%u: malformed section header.\n",
                            path.c_str(), entry.number);
                        return load_result::error;
                    }
                    const auto name = section_name(trim(entry.text.substr(1, entry.text.size() - 2)));
                    if (name.empty())
                    {
                        std::fprintf(stderr, "[Config] %s:%u: empty section name.\n",
                            path.c_str(), entry.number);
                        return load_result::error;
                    }
                    current = &next[name];
                }
                else if (current)
                    current->push_back(std::move(entry));
                else
                {
                    std::fprintf(stderr, "[Config] %s:%u: expected a section header.\n",
                        path.c_str(), entry.number);
                    return load_result::error;
                }
            }
            sections.swap(next);
            return load_result::loaded;
        }

        const section* find(const char* name) const
        {
            const auto it = sections.find(section_name(name));
            return it == sections.end() ? nullptr : &it->second;
        }
    };
}
