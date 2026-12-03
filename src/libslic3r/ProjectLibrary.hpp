#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <functional>
#include <string>
#include <vector>

#include <boost/filesystem/path.hpp>

namespace Slic3r {
// The project files listed under "All projects" on the home page: the 3MF projects in the folders the
// person chose, plus every project the slicers on this machine list as recently opened.
namespace ProjectLibrary {

// One slicer's recently opened projects, newest first.
struct RecentList
{
    std::string              app;   // the slicer's name as the person knows it ("Bambu Studio")
    std::vector<std::string> paths; // UTF-8, as the slicer saved them
};

struct Project
{
    std::string              path;              // UTF-8
    std::time_t              modified{0};
    std::time_t              created{0};        // 0 where the file system doesn't record it
    std::uintmax_t           size{0};           // bytes
    std::string              printer;           // see project_printer(); empty for cloud-only files
    std::vector<std::string> opened_in;         // the apps whose recent list names it, in RecentList order
    int                      recent_rank{-1};   // its best place in any recent list (0 = newest), -1 if in none
    bool                     cloud_only{false}; // see is_cloud_only(): don't read it
};

struct ScanLimits
{
    int         max_depth{8};         // folder levels searched below each chosen folder
    std::size_t max_projects{2000};   // projects found in the folders before the search stops
    std::size_t max_entries{200000};  // directory entries visited, so a whole drive can't stall it
};

// A 3MF saved by a slicer as a project: Orca and its forks write Metadata/project_settings.config,
// PrusaSlicer and its forks Metadata/Slic3r_PE.config. A plain model 3MF has neither, and a sliced
// ".gcode.3mf" is a print file, not a project.
bool is_project_file(const boost::filesystem::path &file);

// The printer preset a project was saved with (its printer_settings_id), or "" when the file has none
// or can't be read.
std::string project_printer(const boost::filesystem::path &file);

// True when the file's content lives only in the cloud (a OneDrive or other Files On-Demand
// placeholder on Windows), so reading it would download it. Always false on other systems.
bool is_cloud_only(const boost::filesystem::path &file);

// True when both strings name the same file, however the path is spelled (separators, "." and "..",
// and the letter case on Windows and macOS). The files need not exist.
bool same_path(const std::string &a, const std::string &b);

// True when `file` is inside `folder` or one of its subfolders (the same spelling rules as same_path).
bool is_in_folder(const std::string &file, const std::string &folder);

// True when `name` can be a file name on every system the app runs on: not empty, no path separators,
// no characters Windows forbids, and not ending in a space or a dot.
bool is_valid_file_name(const std::string &name);

enum class MoveResult { moved, target_exists, failed };

// Renames or moves a project file to `to`, which must not exist yet: an existing file is never replaced.
// Across volumes the file is copied, then the original deleted. On failure `error` gets the system's
// message and nothing has changed.
MoveResult move_project(const boost::filesystem::path &from, const boost::filesystem::path &to, std::string *error = nullptr);

// The projects in `recent` and under `folders`, each file once, newest first. A recent entry is taken
// as a project without opening it; a folder entry is opened to check (cloud-only files are kept
// unopened). Files that no longer exist are left out. Hidden folders ('.' or '$' prefix) are
// skipped. `stop` is polled while searching and ends the search early when it returns true.
std::vector<Project> collect(const std::vector<std::string> &folders,
                             const std::vector<RecentList>  &recent,
                             const ScanLimits               &limits = {},
                             const std::function<bool()>    &stop   = {});

} // namespace ProjectLibrary
} // namespace Slic3r
