#include "SdcpPrinterDialog.hpp"

#include <atomic>
#include <chrono>
#include <string>
#include <memory>
#include <thread>

#include <wx/colour.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/timer.h>
#include <wx/toplevel.h>

#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI_Utils.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/Widgets/DialogButtons.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/format.hpp"
#include "slic3r/Utils/SdcpStatus.hpp"

namespace Slic3r { namespace GUI {

namespace {
constexpr std::chrono::milliseconds SDCP_TIMEOUT{3000};
constexpr int                       REFRESH_MS = 3000;
} // namespace

SdcpPrinterDialog::SdcpPrinterDialog(wxWindow* parent, const wxString& name, const std::string& host)
    : DPIDialog(parent ? parent : static_cast<wxWindow*>(wxGetApp().mainframe), wxID_ANY, name, wxDefaultPosition, wxDefaultSize,
                wxCAPTION | wxCLOSE_BOX)
    , m_host(host)
    , m_alive(std::make_shared<std::atomic<bool>>(true))
    , m_busy(std::make_shared<std::atomic<bool>>(false))
    , m_timer(this)
{
    SetBackgroundColour(*wxWHITE);
    SetFont(Label::Body_14);

    auto* sizer   = new wxBoxSizer(wxVERTICAL);
    auto* content = new wxBoxSizer(wxVERTICAL);
    m_status      = new Label(this, Label::Head_16, _L("Connecting..."));
    m_file        = new Label(this, Label::Body_14, wxString());
    // TRN %1% is the printer's address on the network.
    auto* address = new Label(this, Label::Body_12, format_wxstr(_L("Address: %1%"), from_u8(host)));
    content->Add(m_status, 0, wxBOTTOM, FromDIP(6));
    content->Add(m_file, 0, wxBOTTOM, FromDIP(6));
    content->Add(address, 0);
    content->SetMinSize(FromDIP(wxSize(360, -1)));
    sizer->Add(content, 1, wxEXPAND | wxALL, FromDIP(16));

    auto* buttons = new DialogButtons(this, {L("Pause"), L("Resume"), "Stop", "OK"}, "", 3);
    m_pause       = buttons->GetButtonFromIndex(0);
    m_resume      = buttons->GetButtonFromIndex(1);
    m_stop        = buttons->GetButtonFromIndex(2);
    m_pause->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { send(SdcpCommand::Pause); });
    m_resume->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { send(SdcpCommand::Resume); });
    m_stop->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        if (MessageDialog(this, _L("Stop the print? It can't be resumed."), GetTitle(), wxYES_NO | wxICON_WARNING).ShowModal() == wxID_YES)
            send(SdcpCommand::Stop);
    });
    buttons->GetOK()->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_OK); });
    sizer->Add(buttons, 0, wxEXPAND);
    for (Button* b : {m_pause, m_resume, m_stop})
        b->Enable(false);

    SetSizerAndFit(sizer);
    CenterOnParent();
    wxGetApp().UpdateDlgDarkUI(this);

    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { refresh_status(); });
    m_timer.Start(REFRESH_MS);
    refresh_status();
}

SdcpPrinterDialog::~SdcpPrinterDialog()
{
    m_timer.Stop();
    *m_alive = false;
}

void SdcpPrinterDialog::refresh_status()
{
    if (m_busy->exchange(true))
        return;
    // The worker only reads values; the dialog is touched on the main thread once it is known alive.
    std::thread([this, host = m_host, alive = m_alive, busy = m_busy]() {
        SdcpStatus status;
        const bool online = sdcp_query_status(host, status, SDCP_TIMEOUT);
        *busy             = false;
        wxGetApp().CallAfter([this, alive, online, status]() {
            if (*alive)
                show_status(online, status);
        });
    }).detach();
}

void SdcpPrinterDialog::show_status(bool online, const SdcpStatus& status)
{
    if (!online)
        m_status->SetLabel(_L("Offline"));
    else if (status.paused)
        m_status->SetLabel(_L("Paused"));
    else if (status.printing && status.total_layers > 0)
        // TRN %1% is the layer being printed, %2% the number of layers, %3% the percentage done.
        m_status->SetLabel(format_wxstr(_L("Printing layer %1% of %2% (%3%%%)"), status.current_layer, status.total_layers, status.progress()));
    else if (status.printing)
        m_status->SetLabel(_L("Printing"));
    else if (status.busy)
        m_status->SetLabel(_L("Busy"));
    else
        m_status->SetLabel(_L("Idle"));
    m_file->SetLabel(online && status.printing ? from_u8(status.filename) : wxString());

    m_pause->Enable(online && status.printing && !status.paused);
    m_resume->Enable(online && status.paused);
    m_stop->Enable(online && status.printing);
    Layout();
}

void SdcpPrinterDialog::send(SdcpCommand command)
{
    for (Button* b : {m_pause, m_resume, m_stop})
        b->Enable(false);
    std::thread([this, host = m_host, alive = m_alive, command]() {
        const bool ok = sdcp_send_command(host, command, SDCP_TIMEOUT);
        wxGetApp().CallAfter([this, alive, ok]() {
            if (!*alive)
                return;
            if (!ok)
                show_error(this, _L("The printer did not accept the command."));
            refresh_status();
        });
    }).detach();
}

void SdcpPrinterDialog::on_dpi_changed(const wxRect&)
{
    for (Button* b : {m_pause, m_resume, m_stop})
        b->Rescale();
    GetSizer()->SetSizeHints(this);
    Refresh();
}

}} // namespace Slic3r::GUI
