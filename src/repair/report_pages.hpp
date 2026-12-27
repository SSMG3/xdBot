#pragma once

#include <algorithm>
#include <string>
#include <vector>

namespace macro_repair {

inline std::vector<std::string> reportPages(std::string const& body) {
    std::vector<std::string> pages;
    std::string page, color;
    size_t width = 0, word = 0;
    for (size_t i = 0; i < body.size();) {
        if (body[i] == '<') {
            auto close = body.find('>', i);
            if (close != std::string::npos) {
                auto tag = body.substr(i, close - i + 1);
                page += tag;
                if (tag == "</c>")
                    color.clear();
                else if (tag.size() == 4 && tag[1] == 'c')
                    color = tag;
                i = close + 1;
                continue;
            }
        }
        // Keep UTF-8 code points intact when breaking long file names.
        size_t bytes = 1;
        auto byte = static_cast<unsigned char>(body[i]);
        if ((byte & 0xe0) == 0xc0) bytes = 2;
        else if ((byte & 0xf0) == 0xe0) bytes = 3;
        else if ((byte & 0xf8) == 0xf0) bytes = 4;
        bytes = std::min(bytes, body.size() - i);
        bool space = body[i] == ' ' || body[i] == '\n' || body[i] == '\t';
        bool brokeWord = !space && word >= 36;
        if (brokeWord) {
            page += '\n';
            width += 35;
            word = 0;
        }
        page.append(body, i, bytes);
        if (body[i] == '\n') width += 35;
        else ++width;
        word = space ? 0 : word + 1;
        i += bytes;
        if (width >= 180 && (brokeWord || i == body.size() || body[i - 1] == ' ' || body[i - 1] == '\n')) {
            if (!color.empty())
                page += "</c>";
            pages.push_back(std::move(page));
            page = color;
            width = 0;
        }
    }
    if (!page.empty() && page != color)
        pages.push_back(std::move(page));
    if (pages.empty())
        pages.emplace_back();
    return pages;
}

} // namespace macro_repair
