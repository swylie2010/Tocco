#pragma once

#include <cctype>
#include <string>
#include <vector>

namespace MusiqueBox {

inline bool sfzOpcodeStartsAt(const std::string& line, size_t at)
{
    size_t i = at;
    while (i < line.size() && (std::isalnum(static_cast<unsigned char>(line[i])) || line[i] == '_'))
        ++i;
    return i > at && i < line.size() && line[i] == '=';
}

// The sample value ends at the next opcode, not the next space: imported
// instruments commonly name samples such as "Button Accordion B3.flac".
inline std::vector<std::string> sfzSamplePathsInLine(const std::string& line)
{
    std::vector<std::string> paths;
    size_t pos = 0;
    while ((pos = line.find("sample=", pos)) != std::string::npos) {
        if (pos != 0 && !std::isspace(static_cast<unsigned char>(line[pos - 1]))) {
            pos += 7;
            continue;
        }
        const size_t start = pos + 7;
        size_t end = line.size();
        for (size_t i = start; i < line.size(); ++i) {
            if (std::isspace(static_cast<unsigned char>(line[i])) && sfzOpcodeStartsAt(line, i + 1)) {
                end = i;
                break;
            }
        }
        std::string value = line.substr(start, end - start);
        while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.pop_back();
        if (!value.empty()) paths.push_back(std::move(value));
        pos = end;
    }
    return paths;
}

inline std::string extractSFZSamplePath(const std::string& line)
{
    const auto paths = sfzSamplePathsInLine(line);
    return paths.empty() ? std::string{} : paths.front();
}

} // namespace MusiqueBox
