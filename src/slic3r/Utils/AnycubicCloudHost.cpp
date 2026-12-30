#include "AnycubicCloudHost.hpp"

#include <cstddef>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>
#include <wx/string.h>

#include "AnycubicCloud.hpp"
#include "AnycubicHandoff.hpp"
#include "Http.hpp"
#include "PrintHost.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/format.hpp"

namespace Slic3r {

AnycubicCloudHost::AnycubicCloudHost(DynamicPrintConfig *config)
    : m_printer_id(config != nullptr && config->has("print_host") ? config->opt_string("print_host") : std::string())
    , m_handoff(config)
{}

bool AnycubicCloudHost::test(wxString &msg) const
{
    std::string       error;
    Anycubic::Client  client(Anycubic::SessionStore::get());
    const int         code = client.user_info(error);
    if (code == Anycubic::CODE_OK)
        return true;
    msg = code == Anycubic::CODE_NO_LOGIN     ? _L("Not signed in to Anycubic Cloud. Sign in on the Device tab or the Accounts tab.") :
          code == Anycubic::CODE_UNAUTHORIZED ? _L("The Anycubic Cloud sign-in has expired. Sign in again.") :
                                                wxString::FromUTF8(error);
    return false;
}

wxString AnycubicCloudHost::get_test_ok_msg() const { return _L("Signed in to Anycubic Cloud."); }

wxString AnycubicCloudHost::get_test_failed_msg(wxString &msg) const
{
    return GUI::format_wxstr(_L("Could not use Anycubic Cloud: %1%"), msg);
}

bool AnycubicCloudHost::upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const
{
    if (!upload_data.extended(SAVE_FILE_KEY).empty())
        return m_handoff.upload(std::move(upload_data), std::move(progress_fn), std::move(error_fn), std::move(info_fn));

    Anycubic::Session session;
    if (const std::string saved = upload_data.extended(SESSION_KEY); !saved.empty())
        session = Anycubic::Session::from_json(nlohmann::json::parse(saved, nullptr, false));
    else
        session = Anycubic::SessionStore::get();
    const std::string printer_id = upload_data.extended(PRINTER_KEY, m_printer_id);
    if (!session.valid()) {
        error_fn(_L("Not signed in to Anycubic Cloud. Sign in on the Device tab or the Accounts tab."));
        return false;
    }
    if (printer_id.empty()) {
        error_fn(_L("Choose the Anycubic printer to print on."));
        return false;
    }

    Anycubic::Client  client(session);
    std::string       error;
    std::string       file_id;
    bool              cancelled = false;
    const std::string name      = upload_data.upload_path.filename().string();
    int               code      = client.upload_temp(
        upload_data.source_path.string(), name,
        [&](int percent) { progress_fn(Http::Progress(0, 0, 100, size_t(percent), std::string()), cancelled); },
        [&] { return cancelled; }, file_id, error);
    if (code == Anycubic::CODE_OK)
        code = client.start_print(printer_id, file_id, error);
    // A renewed token is kept, so the next upload doesn't renew it again.
    if (code == Anycubic::CODE_OK)
        Anycubic::SessionStore::keep_renewed(client.session());
    if (code == Anycubic::CODE_CANCELLED)
        return false;
    if (code != Anycubic::CODE_OK) {
        error_fn(code == Anycubic::CODE_UNAUTHORIZED ? _L("The Anycubic Cloud sign-in has expired. Sign in again.") :
                                                       GUI::format_wxstr(_L("Anycubic Cloud did not start the print: %1%"), wxString::FromUTF8(error)));
        return false;
    }
    return true;
}

} // namespace Slic3r
