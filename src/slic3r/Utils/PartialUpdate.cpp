#include "PartialUpdate.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <ios>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/system/error_code.hpp>
#include <miniz.h>
#include <openssl/evp.h>
#include <openssl/ossl_typ.h> // IWYU pragma: keep

#include "libslic3r/miniz_extension.hpp"
#include "UpdateSignature.hpp"

namespace fs = boost::filesystem;

namespace Slic3r { namespace PartialUpdate {

namespace {

constexpr const char* LIST_MAGIC = "unified-slicer-files-1";
// The list's name inside the package. apply_update.ps1 reads it.
constexpr const char* LIST_ENTRY = ".update-files.txt";
// Files closer together than this are fetched with one request.
constexpr uint64_t JOIN_GAP = 256 * 1024;

bool is_sha256(const std::string& s)
{
    return s.size() == 64 && std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

// A plain relative path. The list is signed, but it decides what is written with administrator
// rights, so a path that could leave the install folder is refused all the same.
bool is_safe_path(const std::string& path)
{
    if (path.empty() || path.find_first_of("\\:*?\"<>|") != std::string::npos ||
        std::any_of(path.begin(), path.end(), [](unsigned char c) { return std::iscntrl(c) != 0; }))
        return false;
    std::istringstream parts(path + "/");
    std::string        part;
    while (std::getline(parts, part, '/'))
        if (part.empty() || part == "." || part == "..")
            return false;
    return true;
}

size_t hash_chunk(void* opaque, mz_uint64 /*offset*/, const void* data, size_t size)
{
    return EVP_DigestUpdate(static_cast<EVP_MD_CTX*>(opaque), data, size) == 1 ? size : 0;
}

std::string sha256_of_entry(mz_zip_archive& zip, mz_uint index)
{
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int  len = 0;
    if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1 ||
        !mz_zip_reader_extract_to_callback(&zip, index, hash_chunk, ctx.get(), 0) || EVP_DigestFinal_ex(ctx.get(), digest, &len) != 1)
        return {};
    static const char* hex = "0123456789abcdef";
    std::string        out;
    for (unsigned int i = 0; i < len; ++i) {
        out.push_back(hex[digest[i] >> 4]);
        out.push_back(hex[digest[i] & 0xf]);
    }
    return out;
}

} // namespace

bool parse_file_list(const std::string& text, FileList& list)
{
    list = FileList();
    std::istringstream lines(text);
    std::string        line, magic;
    if (!std::getline(lines, line))
        return false;
    std::istringstream header(line);
    if (!(header >> magic >> list.package_sha256 >> list.package) || magic != LIST_MAGIC || !is_sha256(list.package_sha256))
        return false;
    while (std::getline(lines, line)) {
        std::istringstream fields(line);
        File               file;
        std::string        method;
        fields >> file.sha256 >> std::hex >> file.crc >> std::dec >> method >> file.offset >> file.packed_size >> file.size;
        if (!fields || fields.get() != ' ' || !std::getline(fields, file.path) || !is_sha256(file.sha256) || !is_safe_path(file.path) ||
            (method != "deflate" && method != "store") || file.offset > UINT64_MAX - file.packed_size)
            return false;
        file.deflated = method == "deflate";
        list.files.push_back(std::move(file));
    }
    return !list.files.empty();
}

std::vector<File> changed_files(const std::vector<File>& files, const fs::path& install_dir, const std::function<bool()>& cancelled)
{
    std::vector<File> changed;
    for (const File& file : files) {
        if (cancelled())
            break;
        const fs::path            installed = install_dir / file.path;
        boost::system::error_code ec;
        const auto                size = fs::file_size(installed, ec);
        if (ec || size != file.size || UpdateSignature::sha256_of_file(installed.string()) != file.sha256)
            changed.push_back(file);
    }
    return changed;
}

std::vector<Range> download_ranges(std::vector<File> files)
{
    std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.offset < b.offset; });
    std::vector<Range> ranges;
    for (File& file : files) {
        const uint64_t end = file.offset + file.packed_size;
        if (ranges.empty() || file.offset > ranges.back().end + JOIN_GAP)
            ranges.push_back({file.offset, end, {}});
        ranges.back().end = std::max(ranges.back().end, end);
        ranges.back().files.push_back(std::move(file));
    }
    return ranges;
}

bool write_package(const fs::path& package, const std::string& list_text, const std::vector<Range>& ranges, const std::vector<fs::path>& parts)
{
    if (parts.size() != ranges.size())
        return false;
    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    if (!open_zip_writer(&zip, package.string()))
        return false;
    bool ok = mz_zip_writer_add_mem(&zip, LIST_ENTRY, list_text.data(), list_text.size(), MZ_BEST_SPEED) != 0;
    for (size_t i = 0; ok && i < ranges.size(); ++i) {
        boost::nowide::ifstream in(parts[i].string(), std::ios::binary);
        for (const File& file : ranges[i].files) {
            std::string data(static_cast<size_t>(file.packed_size), '\0');
            in.seekg(static_cast<std::streamoff>(file.offset - ranges[i].begin));
            ok = in && in.read(&data[0], static_cast<std::streamsize>(data.size()));
            // The data goes in as the release packed it, so nothing is unpacked or packed again.
            ok = ok && (file.deflated ? mz_zip_writer_add_mem_ex(&zip, file.path.c_str(), data.data(), data.size(), nullptr, 0,
                                                                 MZ_ZIP_FLAG_COMPRESSED_DATA, file.size, file.crc) :
                                        mz_zip_writer_add_mem(&zip, file.path.c_str(), data.data(), data.size(), MZ_NO_COMPRESSION)) != 0;
            if (!ok)
                break;
        }
    }
    ok = ok && mz_zip_writer_finalize_archive(&zip);
    return close_zip_writer(&zip) && ok;
}

bool package_has(const fs::path& package, const std::vector<File>& files)
{
    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    if (!open_zip_reader(&zip, package.string()))
        return false;
    const bool ok = std::all_of(files.begin(), files.end(), [&zip](const File& file) {
        const int index = mz_zip_reader_locate_file(&zip, file.path.c_str(), nullptr, MZ_ZIP_FLAG_CASE_SENSITIVE);
        return index >= 0 && sha256_of_entry(zip, static_cast<mz_uint>(index)) == file.sha256;
    });
    close_zip_reader(&zip);
    return ok;
}

}} // namespace Slic3r::PartialUpdate
