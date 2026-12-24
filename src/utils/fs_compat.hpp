#pragma once

#include <asp/fs/Path.hpp>
#include <asp/fs/std.hpp>

#include <filesystem>
#include <string>

namespace xdfs {

inline asp::fs::Path toAsp(std::filesystem::path const& path) {
    return asp::fs::Path::fromStdPath(path);
}

inline std::filesystem::path toStd(asp::fs::PathView path) {
    return path.toStdPath().unwrapOr(std::filesystem::path{});
}

inline std::string pathToString(std::filesystem::path const& path) {
    return toAsp(path).string();
}

inline std::string pathToString(asp::fs::PathView path) {
    return path.string();
}

}
