#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <boost/filesystem/path.hpp>

namespace Slic3r { namespace PartialUpdate {

// An update that downloads only the files that differ from the installed ones. Each release carries
// a signed list of its package's files that says where each one sits inside the package, so the
// changed ones can be fetched from the package itself with HTTP range requests.
// See docs/HLSD/updater.md.

struct File
{
    std::string path;   // relative to the install folder, with '/' separators
    std::string sha256; // of the unpacked file, lower-case hex
    uint32_t    crc{0};
    bool        deflated{false};
    uint64_t    offset{0}; // where the file's data starts in the package
    uint64_t    packed_size{0};
    uint64_t    size{0};
};

struct FileList
{
    std::string       package;        // file name of the package the offsets belong to
    std::string       package_sha256;
    std::vector<File> files;
};

// Part of the package to download, holding the data of `files`.
struct Range
{
    uint64_t          begin{0};
    uint64_t          end{0}; // one past the last byte
    std::vector<File> files;
};

// Reads the list scripts/make_update_file_list.py writes. False when any line is malformed or a
// path could point outside the install folder.
bool parse_file_list(const std::string& text, FileList& list);

// The files of `files` that `install_dir` doesn't have with the same contents. Reads every file
// that has the right size. `cancelled` is asked before each file; once it returns true the result
// is incomplete.
std::vector<File> changed_files(const std::vector<File>& files, const boost::filesystem::path& install_dir,
                                const std::function<bool()>& cancelled);

// Groups `files` into ranges, joining files that lie close together in the package.
std::vector<Range> download_ranges(std::vector<File> files);

// Writes the package apply_update.ps1 -Partial installs: the list itself and the changed files.
// `parts` are the downloaded ranges, in the order of `ranges`. False when it could not be written.
bool write_package(const boost::filesystem::path& package, const std::string& list_text, const std::vector<Range>& ranges,
                   const std::vector<boost::filesystem::path>& parts);

// True when `package` holds every file of `files` with the contents the list gives.
bool package_has(const boost::filesystem::path& package, const std::vector<File>& files);

}} // namespace Slic3r::PartialUpdate
