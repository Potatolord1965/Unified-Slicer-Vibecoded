#include "DataDirScope.hpp"

#include <string>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/error_code.hpp>
#include <boost/uuid/basic_name_generator.hpp>
#include <boost/uuid/name_generator_sha1.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <wx/app.h>

#ifdef __linux__
#include "libslic3r/Utils.hpp"
#include "libslic3r_version.h"
#else
#include <wx/stdpaths.h>
#include <wx/string.h>
#endif
#ifdef _WIN32
#include <boost/nowide/convert.hpp>
#include <windows.h>
#endif

namespace fs = boost::filesystem;

namespace Slic3r { namespace DataDirScope {

// One spelling per folder: absolute, links resolved, no trailing separator, no case on Windows.
static std::string normalized(const std::string &dir)
{
    boost::system::error_code ec;
    const fs::path            absolute = fs::absolute(fs::path(dir));
    fs::path                  path     = fs::weakly_canonical(absolute, ec);
    if (ec)
        path = absolute.lexically_normal();
    if (path.filename() == "." || path.filename().empty())
        path = path.parent_path();
#ifdef _WIN32
    std::wstring wide = boost::nowide::widen(path.generic_string());
    ::CharLowerBuffW(&wide[0], static_cast<DWORD>(wide.size()));
    return boost::nowide::narrow(wide);
#else
    return path.generic_string();
#endif
}

std::string default_dir()
{
    // wxStandardPaths takes the folder's name from the running app.
    if (wxTheApp == nullptr)
        return {};
#ifdef __linux__
    return xdg_config_dir(SLIC3R_APP_KEY);
#else
    return wxStandardPaths::Get().GetUserDataDir().ToUTF8().data();
#endif
}

std::string id(const std::string &dir, const std::string &installed_dir)
{
    if (dir.empty() || dir == installed_dir)
        return {};
    const std::string path = normalized(dir);
    if (!installed_dir.empty() && path == normalized(installed_dir))
        return {};
    return boost::uuids::to_string(boost::uuids::name_generator_sha1(boost::uuids::ns::url())(path));
}

std::string secret_service(const std::string &service, const std::string &dir, const std::string &installed_dir)
{
    const std::string scope = id(dir, installed_dir);
    return scope.empty() ? service : service + "/" + scope;
}

std::string web_view_dir(const std::string &dir, const std::string &installed_dir)
{
    return id(dir, installed_dir).empty() ? std::string() : (fs::path(dir) / "webview").string();
}

}} // namespace Slic3r::DataDirScope
