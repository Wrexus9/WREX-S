// WREX-S data-root selection. This is an accidental-overlap guard, not an
// OS sandbox. Never point WREX-S at an existing Orca installation/profile tree.
#pragma once

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Slic3r::WrexDataIsolation {
namespace fs = std::filesystem;

inline constexpr const char *root_marker = ".wrex-s-data-v1";

inline std::string folded(std::string value)
{
    for (auto &ch : value)
        if (ch >= 'A' && ch <= 'Z')
            ch = char(ch - 'A' + 'a');
    return value;
}

inline bool stock_component(const fs::path &component)
{
    const auto name = folded(component.u8string());
    return name == "orcaslicer" || name == ".orcaslicer" ||
           name == "orcaslicergcodeviewer" || name == "orca slicer" ||
           name == "data_dir"; // upstream portable directory
}

// On Windows, junctions and other reparse points need checking in addition
// to the portable symlink test. A missing path is fine (it may be created).
inline bool is_alias(const fs::path &path)
{
    if (fs::is_symlink(fs::symlink_status(path)))
        return true;
#ifdef _WIN32
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    return false;
#endif
}

inline void reject_stock_path(const fs::path &path)
{
    for (const auto &part : path.relative_path())
        if (stock_component(part))
            throw std::runtime_error("WREX-S will not use an OrcaSlicer data or installation directory. Choose a separate WREX-S directory.");
}

// An already marked root is WREX-owned by convention; a new arbitrary CLI
// root must be empty or contain only staged user/system presets. E2 used the
// dedicated WREX-S / wrex_data_dir names with upstream config filenames, so
// those names can retain their settings. Do not import a stock config tree.
inline fs::path check_root(const fs::path &requested)
{
    if (requested.empty())
        throw std::runtime_error("WREX-S requires a dedicated data directory.");
    fs::path absolute = fs::absolute(requested).lexically_normal();
    if (absolute != absolute.root_path() && absolute.filename().empty())
        absolute = absolute.parent_path();
    const fs::path resolved = fs::weakly_canonical(absolute);
    reject_stock_path(absolute);
    reject_stock_path(resolved);
    if (resolved == resolved.root_path() || resolved.filename().empty())
        throw std::runtime_error("WREX-S requires a dedicated data directory, not a drive root.");

    for (auto ancestor = absolute; ancestor != ancestor.root_path(); ancestor = ancestor.parent_path()) {
        if (is_alias(ancestor))
            throw std::runtime_error("WREX-S data directory must not use a symbolic link or junction.");
        if (ancestor != absolute && fs::exists(ancestor / "OrcaSlicer.conf") &&
            !fs::exists(ancestor / root_marker))
            throw std::runtime_error("WREX-S data directory overlaps an existing OrcaSlicer configuration.");
    }

    if (!fs::exists(resolved))
        return resolved;
    if (!fs::is_directory(resolved))
        throw std::runtime_error("WREX-S data path is not a directory.");

    // Admit only a dedicated root or staged profiles before walking its tree.
    // Do not descend through unrelated nonempty directories.
    const auto leaf = folded(resolved.filename().u8string());
    const auto marker = resolved / root_marker;
    if (is_alias(marker))
        throw std::runtime_error("WREX-S data directory marker must not be a link.");
    if (fs::exists(marker)) {
        std::ifstream input(marker, std::ios::binary);
        std::string line;
        if (!std::getline(input, line) || line != "WREX-S data root v1")
            throw std::runtime_error("WREX-S data directory marker is invalid.");
    } else if (leaf != "wrex-s" && leaf != "wrex_data_dir") {
        for (const auto &entry : fs::directory_iterator(resolved)) {
            const auto name = folded(entry.path().filename().u8string());
            if ((name != "user" && name != "system") || is_alias(entry.path()) || !entry.is_directory())
                throw std::runtime_error("Existing unmarked data directory is not an empty or staged WREX-S profile directory. Select a clean directory.");
        }
    }

    // Detect links within admitted profile and cache paths before any writes.
    // Do not follow them (including Windows junctions).
    for (const auto &entry : fs::recursive_directory_iterator(resolved))
        if (is_alias(entry.path()))
            throw std::runtime_error("WREX-S data directory contains a symbolic link or junction. Use an independent copy.");

    return resolved;
}

inline fs::path claim_root(const fs::path &requested)
{
    const auto root = check_root(requested);
    fs::create_directories(root);
    const auto marker = root / root_marker;
    if (!fs::exists(marker)) {
        std::ofstream output(marker, std::ios::binary);
        output << "WREX-S data root v1\n";
        output.close();
        if (!output)
            throw std::runtime_error("WREX-S could not initialize its data directory.");
    }
    return root;
}
} // namespace Slic3r::WrexDataIsolation
