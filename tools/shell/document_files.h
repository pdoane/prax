// The files of a written document: how a writer of a format without pages, as SVG, names a file for each page, so that
// what reads the document finds them.

#pragma once

#include "pr/base.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

PR_ASSUME_NONNULL_BEGIN

namespace page_host {

// Returns the file of page `number`, from 1, of a document written to `path` as a file for each page: `path` with the
// number before its extension, as page-2.svg is for page.svg.
inline std::filesystem::path documentPageFile(const std::filesystem::path& path, uint32_t number) {
    std::filesystem::path file = path;
    file.replace_filename(path.stem().string() + "-" + std::to_string(number) + path.extension().string());
    return file;
}

// Returns the files of the document written to `path`, in order: `path` itself for a document of one file, as a format
// with pages writes, and otherwise one file for each page (documentPageFile). Returns none if neither exists.
inline std::vector<std::filesystem::path> documentFiles(const std::filesystem::path& path) {
    std::error_code error;
    if (std::filesystem::exists(path, error))
        return {path};
    std::vector<std::filesystem::path> files;
    for (uint32_t number = 1;; ++number) {
        std::filesystem::path file = documentPageFile(path, number);
        if (!std::filesystem::exists(file, error))
            break;
        files.push_back(file);
    }
    return files;
}

} // namespace page_host

PR_ASSUME_NONNULL_END
