#include <catch2/catch_all.hpp>
#include <catch2/catch_test_macros.hpp>

#include <ctime>
#include <ios>
#include <string>
#include <utility>
#include <vector>

#include <boost/filesystem.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/system/error_code.hpp>
#include <miniz.h>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/ProjectLibrary.hpp"
#include "libslic3r/miniz_extension.hpp"

using namespace Slic3r;
using namespace Slic3r::ProjectLibrary;
namespace fs = boost::filesystem;

namespace {

struct TempTree
{
    fs::path path;
    TempTree()
    {
        path = fs::temp_directory_path() / fs::unique_path("project-library-%%%%-%%%%");
        fs::create_directories(path);
    }
    ~TempTree()
    {
        boost::system::error_code ec;
        fs::remove_all(path, ec);
    }
};

// Each entry is a name and its content.
void write_zip_files(const fs::path &file, const std::vector<std::pair<std::string, std::string>> &entries, std::time_t modified)
{
    fs::create_directories(file.parent_path());
    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    REQUIRE(open_zip_writer(&zip, file.string()));
    for (const auto &[name, content] : entries)
        REQUIRE(mz_zip_writer_add_mem(&zip, name.c_str(), content.data(), content.size(), MZ_DEFAULT_COMPRESSION));
    REQUIRE(mz_zip_writer_finalize_archive(&zip));
    REQUIRE(close_zip_writer(&zip));
    fs::last_write_time(file, modified);
}

void write_zip(const fs::path &file, const std::vector<std::string> &entries, std::time_t modified)
{
    std::vector<std::pair<std::string, std::string>> files;
    for (const std::string &name : entries)
        files.emplace_back(name, "x");
    write_zip_files(file, files, modified);
}

void write_orca_project(const fs::path &file, std::time_t modified)
{
    write_zip(file, {"3D/3dmodel.model", "Metadata/project_settings.config", "Metadata/model_settings.config"}, modified);
}

void write_text(const fs::path &file, const std::string &text)
{
    fs::create_directories(file.parent_path());
    boost::nowide::ofstream(file.string(), std::ios::binary) << text;
}

std::vector<std::string> paths_of(const std::vector<Project> &projects)
{
    std::vector<std::string> out;
    for (const Project &p : projects)
        out.push_back(fs::path(p.path).filename().string());
    return out;
}

} // namespace

TEST_CASE("Project files are 3MFs a slicer saved with its settings", "[ProjectLibrary]")
{
    TempTree tmp;
    write_orca_project(tmp.path / "orca.3mf", 1000);
    write_zip(tmp.path / "prusa.3mf", {"3D/3dmodel.model", "Metadata/Slic3r_PE.config"}, 1000);
    write_zip(tmp.path / "model.3mf", {"3D/3dmodel.model"}, 1000);
    write_orca_project(tmp.path / "plate.gcode.3mf", 1000);
    write_text(tmp.path / "broken.3mf", "not a zip");

    CHECK(is_project_file(tmp.path / "orca.3mf"));
    CHECK(is_project_file(tmp.path / "prusa.3mf"));
    CHECK_FALSE(is_project_file(tmp.path / "model.3mf"));
    CHECK_FALSE(is_project_file(tmp.path / "plate.gcode.3mf"));
    CHECK_FALSE(is_project_file(tmp.path / "broken.3mf"));
    CHECK_FALSE(is_project_file(tmp.path / "missing.3mf"));
}

TEST_CASE("All projects merges the chosen folders with the slicers' recent lists", "[ProjectLibrary]")
{
    TempTree tmp;
    const fs::path folder = tmp.path / "Projects";
    write_orca_project(folder / "a.3mf", 3000);
    write_orca_project(folder / "sub" / "deep" / "b.3mf", 1000);
    write_zip(folder / "model.3mf", {"3D/3dmodel.model"}, 5000);   // not a project
    write_orca_project(folder / ".hidden" / "c.3mf", 6000);        // hidden folder
    write_text(folder / "notes.txt", "x");
    write_orca_project(tmp.path / "Elsewhere" / "d.3mf", 2000);

    const std::vector<RecentList> recent = {
        {"Unified Slicer", {(tmp.path / "Elsewhere" / "d.3mf").string(), (folder / "a.3mf").string()}},
        // Bambu Studio lists a.3mf too, spelled differently, and a file that no longer exists.
        {"Bambu Studio", {(folder / "sub" / ".." / "a.3mf").string(), (tmp.path / "gone.3mf").string()}},
    };

    const std::vector<Project> projects = collect({folder.string()}, recent);

    // Newest first, each file once; the plain model, the hidden folder and the missing file are left out.
    REQUIRE(paths_of(projects) == std::vector<std::string>{"a.3mf", "d.3mf", "b.3mf"});
    CHECK(projects[0].modified == 3000);
    CHECK(projects[0].opened_in == std::vector<std::string>{"Unified Slicer", "Bambu Studio"});
    CHECK(projects[1].opened_in == std::vector<std::string>{"Unified Slicer"});
    CHECK(projects[2].opened_in.empty());
    // Its best place in any recent list: a.3mf is second for this app but first for Bambu Studio.
    CHECK(projects[0].recent_rank == 0);
    CHECK(projects[1].recent_rank == 0);
    CHECK(projects[2].recent_rank == -1);
    CHECK(projects[0].size == fs::file_size(folder / "a.3mf"));
}

TEST_CASE("A project's printer is the printer preset it was saved with", "[ProjectLibrary]")
{
    TempTree tmp;
    write_zip_files(tmp.path / "orca.3mf",
                    {{"Metadata/project_settings.config",
                      "{\n    \"print_settings_id\": \"0.20mm Standard\",\n    \"printer_settings_id\": \"Bambu Lab X1 \\\"Carbon\\\" 0.4 nozzle\"\n}"}},
                    1000);
    write_zip_files(tmp.path / "prusa.3mf",
                    {{"Metadata/Slic3r_PE.config", "; print_settings_id = 0.20mm QUALITY\r\n; printer_settings_id = Original Prusa MK4\r\n"}}, 1000);
    write_orca_project(tmp.path / "unknown.3mf", 1000);

    CHECK(project_printer(tmp.path / "orca.3mf") == "Bambu Lab X1 \"Carbon\" 0.4 nozzle");
    CHECK(project_printer(tmp.path / "prusa.3mf") == "Original Prusa MK4");
    CHECK(project_printer(tmp.path / "unknown.3mf").empty());
    CHECK(project_printer(tmp.path / "missing.3mf").empty());

    const std::vector<Project> projects = collect({tmp.path.string()}, {});
    REQUIRE(projects.size() == 3);
    for (const Project &p : projects)
        if (fs::path(p.path).filename() == "prusa.3mf")
            CHECK(p.printer == "Original Prusa MK4");
}

TEST_CASE("The folder search respects its limits", "[ProjectLibrary]")
{
    TempTree tmp;
    write_orca_project(tmp.path / "top.3mf", 2000);
    write_orca_project(tmp.path / "l1" / "l2" / "deep.3mf", 1000);

    ScanLimits shallow;
    shallow.max_depth = 2; // the chosen folder and the folders directly in it
    CHECK(paths_of(collect({tmp.path.string()}, {}, shallow)) == std::vector<std::string>{"top.3mf"});

    ScanLimits few;
    few.max_projects = 1;
    CHECK(collect({tmp.path.string()}, {}, few).size() == 1);

    CHECK(collect({tmp.path.string()}, {}, {}, [] { return true; }).empty());
    CHECK(collect({(tmp.path / "missing").string()}, {}).empty());
}

TEST_CASE("The project folders are kept in the app config in order", "[ProjectLibrary][AppConfig]")
{
    AppConfig config;
    CHECK(config.get_project_folders().empty());
    config.set_project_folders({"/b", "/a", "/c"});
    CHECK(config.get_project_folders() == std::vector<std::string>{"/b", "/a", "/c"});
    config.set_project_folders({"/a"});
    CHECK(config.get_project_folders() == std::vector<std::string>{"/a"});
}

TEST_CASE("Project file names are checked for every system", "[ProjectLibrary]")
{
    CHECK(is_valid_file_name("Benchy v2"));
    CHECK(is_valid_file_name("Gear (spare).3mf"));
    CHECK_FALSE(is_valid_file_name(""));
    CHECK_FALSE(is_valid_file_name(".."));
    CHECK_FALSE(is_valid_file_name("a/b"));
    CHECK_FALSE(is_valid_file_name("a\\b"));
    CHECK_FALSE(is_valid_file_name("what?"));
    CHECK_FALSE(is_valid_file_name("ends with dot."));
    CHECK_FALSE(is_valid_file_name("ends with space "));

    CHECK(same_path("/a/b/../c.3mf", "/a/c.3mf"));
    CHECK_FALSE(same_path("/a/c.3mf", "/a/d.3mf"));
    CHECK(is_in_folder("/a/b/c.3mf", "/a"));
    CHECK(is_in_folder("/a/b/c.3mf", "/a/"));
    CHECK_FALSE(is_in_folder("/ab/c.3mf", "/a"));
}

TEST_CASE("A project is renamed or moved without replacing another file", "[ProjectLibrary]")
{
    TempTree tmp;
    write_orca_project(tmp.path / "a.3mf", 1000);
    write_orca_project(tmp.path / "taken.3mf", 1000);
    fs::create_directories(tmp.path / "Moved");

    CHECK(move_project(tmp.path / "a.3mf", tmp.path / "taken.3mf") == MoveResult::target_exists);
    CHECK(fs::exists(tmp.path / "a.3mf"));

    CHECK(move_project(tmp.path / "a.3mf", tmp.path / "b.3mf") == MoveResult::moved);
    CHECK_FALSE(fs::exists(tmp.path / "a.3mf"));
    CHECK(is_project_file(tmp.path / "b.3mf"));

    CHECK(move_project(tmp.path / "b.3mf", tmp.path / "Moved" / "b.3mf") == MoveResult::moved);
    CHECK(fs::exists(tmp.path / "Moved" / "b.3mf"));

    std::string error;
    CHECK(move_project(tmp.path / "missing.3mf", tmp.path / "c.3mf", &error) == MoveResult::failed);
    CHECK_FALSE(error.empty());
}
