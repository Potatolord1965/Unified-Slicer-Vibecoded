#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <ios>
#include <string>
#include <vector>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/system/error_code.hpp>
#include <miniz.h>

#include "slic3r/Utils/PartialUpdate.hpp"
#include "slic3r/Utils/UpdateSignature.hpp"

using namespace Slic3r;
namespace fs = boost::filesystem;

namespace {

struct TempDir
{
    fs::path path = fs::temp_directory_path() / fs::unique_path("partial-update-%%%%-%%%%");
    TempDir() { fs::create_directories(path); }
    ~TempDir()
    {
        boost::system::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write(const fs::path& file, const std::string& data)
{
    fs::create_directories(file.parent_path());
    boost::nowide::ofstream(file.string(), std::ios::binary) << data;
}

const std::string HASH(64, 'a');

std::string list_with(const std::string& line) { return "unified-slicer-files-1 " + HASH + " UnifiedSlicer-9.9.9-win64.zip\n" + line + "\n"; }

// A release package as bytes, with some bytes before each file standing in for the zip's headers.
struct Package
{
    std::string                      bytes;
    std::vector<PartialUpdate::File> files;

    void add(const std::string& path, const std::string& data, bool deflated)
    {
        std::string packed = data;
        if (deflated) {
            packed.resize(data.size() + 1024);
            packed.resize(tdefl_compress_mem_to_mem(&packed[0], packed.size(), data.data(), data.size(), TDEFL_DEFAULT_MAX_PROBES));
        }
        bytes += "header";
        PartialUpdate::File file;
        file.path        = path;
        file.sha256      = UpdateSignature::sha256(data);
        file.crc         = static_cast<uint32_t>(mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const unsigned char*>(data.data()), data.size()));
        file.deflated    = deflated;
        file.offset      = bytes.size();
        file.packed_size = packed.size();
        file.size        = data.size();
        files.push_back(file);
        bytes += packed;
    }
};

} // namespace

TEST_CASE("A release's file list is read", "[PartialUpdate]")
{
    PartialUpdate::FileList list;
    REQUIRE(PartialUpdate::parse_file_list(list_with(HASH + " 28fd9fb7 deflate 157 566282 1911808 resources/web/new page.html\n" + HASH +
                                                     " 00000000 store 9 0 0 empty.txt"),
                                           list));
    CHECK(list.package == "UnifiedSlicer-9.9.9-win64.zip");
    CHECK(list.package_sha256 == HASH);
    REQUIRE(list.files.size() == 2);
    CHECK(list.files[0].path == "resources/web/new page.html");
    CHECK(list.files[0].sha256 == HASH);
    CHECK(list.files[0].crc == 0x28fd9fb7);
    CHECK(list.files[0].deflated);
    CHECK(list.files[0].offset == 157);
    CHECK(list.files[0].packed_size == 566282);
    CHECK(list.files[0].size == 1911808);
    CHECK_FALSE(list.files[1].deflated);
}

TEST_CASE("A malformed file list is refused", "[PartialUpdate]")
{
    PartialUpdate::FileList list;
    CHECK_FALSE(PartialUpdate::parse_file_list("", list));
    CHECK_FALSE(PartialUpdate::parse_file_list("unified-slicer-files-1 " + HASH + " pkg.zip\n", list));
    CHECK_FALSE(PartialUpdate::parse_file_list("unified-slicer-files-2 " + HASH + " pkg.zip\n" + HASH + " 0 store 0 0 0 a\n", list));
    CHECK_FALSE(PartialUpdate::parse_file_list(list_with("abc 0 store 0 0 0 a"), list));
    CHECK_FALSE(PartialUpdate::parse_file_list(list_with(HASH + " 0 bzip2 0 0 0 a"), list));
    CHECK_FALSE(PartialUpdate::parse_file_list(list_with(HASH + " 0 store 0 0 a"), list));
    CHECK_FALSE(PartialUpdate::parse_file_list(list_with(HASH + " 0 store 18446744073709551615 9 9 a"), list));
    for (const char* path : {"", "/etc/a", "../a", "a/../../b", "a//b", "./a", "C:/a", "a\\b", "a/"})
        CHECK_FALSE(PartialUpdate::parse_file_list(list_with(HASH + " 0 store 0 0 0 " + path), list));
}

TEST_CASE("Only files that differ from the installed ones are changed", "[PartialUpdate]")
{
    TempDir dir;
    write(dir.path / "same.txt", "same");
    write(dir.path / "sub" / "edited.txt", "old!");
    write(dir.path / "sub" / "longer.txt", "old text");
    Package package;
    package.add("same.txt", "same", false);
    package.add("sub/edited.txt", "new!", false);
    package.add("sub/longer.txt", "new", false);
    package.add("missing.txt", "", false);

    const auto changed = PartialUpdate::changed_files(package.files, dir.path, []() { return false; });
    REQUIRE(changed.size() == 3);
    CHECK(changed[0].path == "sub/edited.txt");
    CHECK(changed[1].path == "sub/longer.txt");
    CHECK(changed[2].path == "missing.txt");
    CHECK(PartialUpdate::changed_files(package.files, dir.path, []() { return true; }).empty());
}

TEST_CASE("Files close together in the package share a download", "[PartialUpdate]")
{
    auto file = [](uint64_t offset, uint64_t size) {
        PartialUpdate::File f;
        f.offset      = offset;
        f.packed_size = size;
        return f;
    };
    const auto ranges = PartialUpdate::download_ranges({file(50'000'000, 10), file(1000, 500), file(1600, 100)});
    REQUIRE(ranges.size() == 2);
    CHECK(ranges[0].begin == 1000);
    CHECK(ranges[0].end == 1700);
    CHECK(ranges[0].files.size() == 2);
    CHECK(ranges[1].begin == 50'000'000);
    CHECK(ranges[1].end == 50'000'010);
    CHECK(PartialUpdate::download_ranges({}).empty());
}

TEST_CASE("The changed files are repackaged as the release packed them", "[PartialUpdate]")
{
    TempDir dir;
    Package package;
    package.add("app.dll", std::string(300'000, 'x') + "end", true);
    package.add("empty.txt", "", false);
    package.add("sub/icon.png", "stored as is", false);

    const auto ranges = PartialUpdate::download_ranges(package.files);
    REQUIRE(ranges.size() == 1);
    const std::vector<fs::path> parts{dir.path / "part"};
    write(parts[0], package.bytes.substr(size_t(ranges[0].begin), size_t(ranges[0].end - ranges[0].begin)));
    const fs::path out = dir.path / "out.zip";
    REQUIRE(PartialUpdate::write_package(out, "the list", ranges, parts));
    CHECK(PartialUpdate::package_has(out, package.files));

    SECTION("a file the package lacks or has with other contents is noticed")
    {
        auto files      = package.files;
        files[0].sha256 = HASH;
        CHECK_FALSE(PartialUpdate::package_has(out, files));
        files         = package.files;
        files[0].path = "other.dll";
        CHECK_FALSE(PartialUpdate::package_has(out, files));
        CHECK_FALSE(PartialUpdate::package_has(dir.path / "none.zip", package.files));
    }
    SECTION("a damaged download is noticed")
    {
        std::string bytes = package.bytes.substr(size_t(ranges[0].begin), size_t(ranges[0].end - ranges[0].begin));
        bytes.back() ^= 1;
        write(parts[0], bytes);
        REQUIRE(PartialUpdate::write_package(out, "the list", ranges, parts));
        CHECK_FALSE(PartialUpdate::package_has(out, package.files));
    }
    SECTION("a download cut short is noticed")
    {
        write(parts[0], "short");
        CHECK_FALSE(PartialUpdate::write_package(out, "the list", ranges, parts));
    }
}
