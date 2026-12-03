#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "ProjectLibrary.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <exception>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/file_status.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/error_code.hpp>
#include <miniz.h>
#include "nlohmann/json.hpp"

#include "miniz_extension.hpp"

namespace Slic3r {
namespace ProjectLibrary {

namespace fs = boost::filesystem;

namespace {

bool has_project_extension(const fs::path &file)
{
    const std::string name = boost::algorithm::to_lower_copy(file.filename().string());
    return boost::algorithm::ends_with(name, ".3mf") && !boost::algorithm::ends_with(name, ".gcode.3mf");
}

// The same file however its path was spelled: separators, "." and "..", and the case on the
// case-insensitive file systems Windows and macOS use by default.
std::string identity(const fs::path &file)
{
    fs::path normal = file.lexically_normal();
    std::string key = normal.make_preferred().string();
#if defined(_WIN32) || defined(__APPLE__)
    boost::algorithm::to_lower(key);
#endif
    return key;
}

constexpr const char *orca_config  = "Metadata/project_settings.config";
constexpr const char *prusa_config = "Metadata/Slic3r_PE.config";

std::time_t modified_time(const fs::path &file)
{
    boost::system::error_code ec;
    const std::time_t t = fs::last_write_time(file, ec);
    return ec ? 0 : t;
}

// The value of printer_settings_id in a project config: JSON in the Orca family
// ("printer_settings_id": "..."), "; printer_settings_id = ..." lines in the PrusaSlicer family.
std::string printer_from_config(const std::string &text, bool json)
{
    const std::string key = json ? "\"printer_settings_id\"" : "; printer_settings_id =";
    const size_t      at  = text.find(key);
    if (at == std::string::npos)
        return {};
    size_t pos = at + key.size();
    if (!json) {
        const size_t end = text.find_first_of("\r\n", pos);
        std::string  value = text.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        const size_t first = value.find_first_not_of(' ');
        return first == std::string::npos ? std::string() : value.substr(first);
    }
    pos = text.find_first_not_of(" \t\r\n", pos);
    if (pos == std::string::npos || text[pos] != ':')
        return {};
    pos = text.find_first_not_of(" \t\r\n", pos + 1);
    if (pos == std::string::npos || text[pos] != '"')
        return {};
    size_t end = pos + 1;
    while (end < text.size() && text[end] != '"')
        end += text[end] == '\\' ? 2 : 1;
    if (end >= text.size())
        return {};
    try {
        return nlohmann::json::parse(text.substr(pos, end - pos + 1)).get<std::string>();
    } catch (const std::exception &) {
        return {};
    }
}

// project_printer() decompresses a config entry, so a search that runs again (every refresh) reuses
// what it read for a file that hasn't changed since.
std::string cached_printer(const fs::path &file, const std::string &key, std::time_t modified)
{
    static std::mutex                                                          mutex;
    static std::unordered_map<std::string, std::pair<std::time_t, std::string>> cache;
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto it = cache.find(key);
        if (it != cache.end() && it->second.first == modified)
            return it->second.second;
    }
    std::string printer = project_printer(file);
    std::lock_guard<std::mutex> lock(mutex);
    cache[key] = {modified, printer};
    return printer;
}

// What the sort options on the home page need: dates, size and printer. Cloud-only files are not read.
Project make_project(const fs::path &file, const std::string &key, bool cloud_only)
{
    Project project;
    project.path       = file.string();
    project.modified   = modified_time(file);
    project.cloud_only = cloud_only;
    boost::system::error_code ec;
    const std::time_t created = fs::creation_time(file, ec);
    project.created = ec ? 0 : created;
    const std::uintmax_t size = fs::file_size(file, ec);
    project.size = ec ? 0 : size;
    if (!cloud_only)
        project.printer = cached_printer(file, key, project.modified);
    return project;
}

} // namespace

bool is_project_file(const fs::path &file)
{
    if (!has_project_extension(file))
        return false;
    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    if (!open_zip_reader(&zip, file.string()))
        return false;
    // Reads only the archive's central directory; entry names are matched case-insensitively.
    const bool project = mz_zip_reader_locate_file(&zip, orca_config, nullptr, 0) >= 0 ||
                         mz_zip_reader_locate_file(&zip, prusa_config, nullptr, 0) >= 0;
    close_zip_reader(&zip);
    return project;
}

std::string project_printer(const fs::path &file)
{
    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    if (!open_zip_reader(&zip, file.string()))
        return {};
    std::string printer;
    bool        json  = true;
    int         index = mz_zip_reader_locate_file(&zip, orca_config, nullptr, 0);
    if (index < 0) {
        json  = false;
        index = mz_zip_reader_locate_file(&zip, prusa_config, nullptr, 0);
    }
    mz_zip_archive_file_stat stat;
    // A project's config is well under a megabyte; the bound guards against a damaged archive.
    if (index >= 0 && mz_zip_reader_file_stat(&zip, mz_uint(index), &stat) && stat.m_uncomp_size < (16u << 20)) {
        size_t size = 0;
        if (void *data = mz_zip_reader_extract_to_heap(&zip, mz_uint(index), &size, 0)) {
            printer = printer_from_config(std::string(static_cast<const char *>(data), size), json);
            mz_free(data);
        }
    }
    close_zip_reader(&zip);
    return printer;
}

bool is_cloud_only(const fs::path &file)
{
#ifdef _WIN32
    // Older SDKs lack the Files On-Demand attributes.
    constexpr DWORD recall_on_open        = 0x00040000; // FILE_ATTRIBUTE_RECALL_ON_OPEN
    constexpr DWORD recall_on_data_access = 0x00400000; // FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
    const DWORD attributes = ::GetFileAttributesW(file.wstring().c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & (FILE_ATTRIBUTE_OFFLINE | recall_on_open | recall_on_data_access)) != 0;
#else
    (void) file;
    return false;
#endif
}

bool same_path(const std::string &a, const std::string &b)
{
    return identity(fs::path(a)) == identity(fs::path(b));
}

bool is_in_folder(const std::string &file, const std::string &folder)
{
    // Without trailing separators, which some Boost versions normalise to a trailing ".".
    std::string trimmed = folder;
    while (trimmed.size() > 1 && (trimmed.back() == '/' || trimmed.back() == '\\'))
        trimmed.pop_back();
    if (trimmed.empty())
        return false;
    std::string dir = identity(fs::path(trimmed));
    const char  sep = char(fs::path::preferred_separator);
    if (dir.back() != sep)
        dir += sep;
    return boost::algorithm::starts_with(identity(fs::path(file)), dir);
}

bool is_valid_file_name(const std::string &name)
{
    if (name.empty() || name == "." || name == ".." || name.back() == ' ' || name.back() == '.')
        return false;
    for (const unsigned char c : name)
        if (c < 0x20 || std::string("<>:\"/\\|?*").find(char(c)) != std::string::npos)
            return false;
    return true;
}

MoveResult move_project(const fs::path &from, const fs::path &to, std::string *error)
{
    boost::system::error_code ec;
    // A rename that only changes the letter case is the same file on Windows and macOS.
    if (fs::exists(to, ec) && !(same_path(from.string(), to.string()) && from != to))
        return MoveResult::target_exists;
    fs::rename(from, to, ec);
    if (!ec)
        return MoveResult::moved;
    // Another volume: copy, then delete the original, undoing the copy if the original stays.
    boost::system::error_code copy_ec;
    fs::copy_file(from, to, fs::copy_options::none, copy_ec);
    if (!copy_ec) {
        fs::remove(from, copy_ec);
        if (!copy_ec)
            return MoveResult::moved;
        boost::system::error_code ignored;
        fs::remove(to, ignored);
    }
    if (error != nullptr)
        *error = (copy_ec ? copy_ec : ec).message();
    return MoveResult::failed;
}

std::vector<Project> collect(const std::vector<std::string> &folders,
                             const std::vector<RecentList>  &recent,
                             const ScanLimits               &limits,
                             const std::function<bool()>    &stop)
{
    std::vector<Project>                    out;
    std::unordered_map<std::string, size_t> index; // identity() -> position in `out`
    auto stopped = [&stop]() { return stop && stop(); };

    for (const RecentList &list : recent) {
        for (size_t rank = 0; rank < list.paths.size(); ++rank) {
            const std::string &path = list.paths[rank];
            const fs::path file(path);
            boost::system::error_code ec;
            if (!has_project_extension(file) || !fs::is_regular_file(file, ec))
                continue;
            const std::string key = identity(file);
            const auto [it, added] = index.emplace(key, out.size());
            if (added) {
                out.push_back(make_project(file, key, is_cloud_only(file)));
                out.back().path = path;
            }
            Project &project = out[it->second];
            if (project.recent_rank < 0 || int(rank) < project.recent_rank)
                project.recent_rank = int(rank);
            if (std::find(project.opened_in.begin(), project.opened_in.end(), list.app) == project.opened_in.end())
                project.opened_in.push_back(list.app);
        }
    }

    size_t found = 0, visited = 0;
    for (const std::string &folder : folders) {
        boost::system::error_code ec;
        fs::recursive_directory_iterator it(fs::path(folder), fs::directory_options::skip_permission_denied, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            if (++visited > limits.max_entries || found >= limits.max_projects || stopped())
                break;
            const fs::path    &path = it->path();
            const std::string  name = path.filename().string();
            boost::system::error_code status_ec;
            const fs::file_status status = it->status(status_ec);
            if (status_ec)
                continue;
            if (fs::is_directory(status)) {
                if (name.empty() || name.front() == '.' || name.front() == '$' || it.depth() + 1 >= limits.max_depth)
                    it.disable_recursion_pending();
                continue;
            }
            if (!fs::is_regular_file(status) || !has_project_extension(path))
                continue;
            const std::string key = identity(path);
            if (index.count(key) != 0)
                continue;
            // A cloud-only file can't be checked without downloading it; in a projects folder it most
            // likely is one.
            const bool cloud_only = is_cloud_only(path);
            if (!cloud_only && !is_project_file(path))
                continue;
            index.emplace(key, out.size());
            out.push_back(make_project(path, key, cloud_only));
            ++found;
        }
    }

    std::stable_sort(out.begin(), out.end(), [](const Project &a, const Project &b) { return a.modified > b.modified; });
    return out;
}

} // namespace ProjectLibrary
} // namespace Slic3r
