#include "UltimakerDialogs.hpp"

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <wx/bitmap.h>
#include <wx/button.h>
#include <wx/defs.h>
#include <wx/dialog.h>
#include <wx/event.h>
#include <wx/gauge.h>
#include <wx/gdicmn.h>
#include <wx/hyperlink.h>
#include <wx/image.h>
#include <wx/mstream.h>
#include <wx/sizer.h>
#include <wx/statbmp.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/textctrl.h>
#include <wx/timer.h>
#include <wx/toplevel.h>
#include <wx/utils.h>

#include "BusyWork.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MsgDialog.hpp"
#include "format.hpp"
#include "slic3r/Utils/UltimakerCloud.hpp"

namespace Slic3r { namespace GUI {

namespace UM = Ultimaker;

bool ask_ultimaker_token(wxWindow* parent)
{
    wxDialog dlg(parent, wxID_ANY, _L("Sign in to UltiMaker Digital Factory"));
    auto*    s   = new wxBoxSizer(wxVERTICAL);
    const int gap = dlg.FromDIP(12);
    auto*    intro = new wxStaticText(&dlg, wxID_ANY,
                                      _L("Make an API token in Digital Factory (Settings > API tokens) and paste it here. "
                                         "Only a workspace admin can make one, and the workspace needs a plan that includes API access."));
    intro->Wrap(dlg.FromDIP(420));
    s->Add(intro, 0, wxALL, gap);
    auto* grid = new wxFlexGridSizer(2, dlg.FromDIP(6), dlg.FromDIP(10));
    grid->AddGrowableCol(1, 1);
    grid->Add(new wxStaticText(&dlg, wxID_ANY, _L("API token")), 0, wxALIGN_CENTER_VERTICAL);
    auto* token = new wxTextCtrl(&dlg, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(dlg.FromDIP(320), -1), wxTE_PASSWORD);
    grid->Add(token, 1, wxEXPAND);
    grid->Add(new wxStaticText(&dlg, wxID_ANY, _L("Name (optional)")), 0, wxALIGN_CENTER_VERTICAL);
    auto* label = new wxTextCtrl(&dlg, wxID_ANY, wxEmptyString);
    grid->Add(label, 1, wxEXPAND);
    s->Add(grid, 0, wxEXPAND | wxLEFT | wxRIGHT, gap);
    s->Add(new wxHyperlinkCtrl(&dlg, wxID_ANY, _L("Make an API token"), UM::api_token_page_url()), 0, wxALL, gap);
    s->Add(dlg.CreateStdDialogButtonSizer(wxOK | wxCANCEL), 0, wxEXPAND | wxALL, gap);
    dlg.SetSizerAndFit(s);
    dlg.CentreOnParent();
    wxGetApp().UpdateDlgDarkUI(&dlg);

    while (dlg.ShowModal() == wxID_OK) {
        UM::Session session;
        session.token = token->GetValue().Trim().Trim(false).ToUTF8().data();
        session.label = label->GetValue().Trim().Trim(false).ToUTF8().data();
        if (session.token.empty())
            continue;
        int         code = UM::CODE_NETWORK;
        std::string error;
        run_busy(&dlg, _L("UltiMaker"), _L("Checking the token…"), [&] {
            std::vector<UM::Cluster> clusters;
            code = UM::CloudClient(session).clusters(clusters, error);
        });
        if (code == UM::CODE_OK) {
            if (session.label.empty())
                session.label = "Digital Factory";
            UM::SessionStore::set(session);
            return true;
        }
        wxString why;
        if (code == UM::CODE_UNAUTHORIZED)
            why = _L("Digital Factory did not accept the token. Check that it is complete and has not expired.");
        else if (code == UM::CODE_FORBIDDEN || code == 402)
            why = _L("The token works, but the workspace's plan does not include API access.");
        else
            why = from_u8(error.empty() ? _u8L("Could not reach Digital Factory.") : error);
        MessageDialog(&dlg, why, _L("UltiMaker"), wxOK | wxICON_WARNING).ShowModal();
    }
    return UM::SessionStore::get().valid();
}

namespace {

// What one refresh read, handed from the worker to the dialog.
struct Snapshot
{
    std::vector<UM::Printer> printers;
    std::vector<UM::Job>     jobs;
    std::string              camera; // JPEG, or empty
    std::string              error;
};

wxString time_text(int seconds)
{
    seconds = std::max(0, seconds);
    const int h = seconds / 3600, m = (seconds % 3600) / 60;
    // TRN Remaining print time, e.g. "2 h 05 min".
    return h > 0 ? format_wxstr(_L("%1% h %2% min"), h, wxString::Format("%02d", m)) : format_wxstr(_L("%1% min"), m);
}

class UltimakerPrinterDialog : public wxDialog
{
public:
    UltimakerPrinterDialog(wxWindow* parent, UltimakerPrinterRef printer)
        : wxDialog(parent, wxID_ANY, from_u8(printer.name.empty() ? std::string("UltiMaker") : printer.name), wxDefaultPosition,
                   wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
        , m_printer(std::move(printer))
        , m_alive(std::make_shared<std::atomic<bool>>(true))
    {
        const int gap = FromDIP(10);
        auto*     s   = new wxBoxSizer(wxVERTICAL);

        m_status = new wxStaticText(this, wxID_ANY, _L("Connecting…"));
        m_status->SetFont(m_status->GetFont().Bold());
        s->Add(m_status, 0, wxALL, gap);
        m_cores = new wxStaticText(this, wxID_ANY, wxEmptyString);
        s->Add(m_cores, 0, wxLEFT | wxRIGHT, gap);

        m_camera = new wxStaticBitmap(this, wxID_ANY, wxNullBitmap, wxDefaultPosition, wxSize(FromDIP(480), FromDIP(270)));
        m_camera->SetBackgroundColour(*wxBLACK);
        s->Add(m_camera, 0, wxALL | wxALIGN_CENTER_HORIZONTAL, gap);

        m_job = new wxStaticText(this, wxID_ANY, wxEmptyString);
        s->Add(m_job, 0, wxLEFT | wxRIGHT, gap);
        m_progress = new wxGauge(this, wxID_ANY, 100);
        s->Add(m_progress, 0, wxEXPAND | wxALL, gap);
        m_queue = new wxStaticText(this, wxID_ANY, wxEmptyString);
        s->Add(m_queue, 0, wxLEFT | wxRIGHT | wxBOTTOM, gap);

        auto* buttons = new wxBoxSizer(wxHORIZONTAL);
        m_pause       = new wxButton(this, wxID_ANY, _L("Pause"));
        m_abort       = new wxButton(this, wxID_ANY, _L("Abort"));
        auto* camera  = new wxButton(this, wxID_ANY, _L("Refresh camera"));
        auto* web     = new wxButton(this, wxID_ANY, m_printer.cloud() ? _L("Open Digital Factory") : _L("Open printer page"));
        buttons->Add(m_pause, 0, wxRIGHT, gap);
        buttons->Add(m_abort, 0, wxRIGHT, gap);
        buttons->Add(camera, 0, wxRIGHT, gap);
        buttons->AddStretchSpacer();
        buttons->Add(web, 0);
        s->Add(buttons, 0, wxEXPAND | wxALL, gap);
        s->Add(CreateStdDialogButtonSizer(wxCLOSE), 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, gap);
        SetSizerAndFit(s);
        SetEscapeId(wxID_CLOSE);
        wxGetApp().UpdateDlgDarkUI(this);

        m_pause->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            if (!m_active.uuid.empty())
                act(m_active.status == "paused" ? "resume" : "pause");
        });
        m_abort->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            if (m_active.uuid.empty())
                return;
            if (MessageDialog(this, _L("Abort this print?"), GetTitle(), wxYES_NO | wxICON_QUESTION).ShowModal() == wxID_YES)
                act("abort");
        });
        camera->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { refresh(true); });
        web->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            wxLaunchDefaultBrowser(m_printer.cloud() ? UM::digital_factory_url() : UM::LanClient(m_printer.host).web_ui_url());
        });
        m_timer.SetOwner(this);
        Bind(wxEVT_TIMER, [this](wxTimerEvent&) { refresh(!m_printer.cloud()); });
        update_buttons();
        refresh(true);
        // The printer's own clients poll every few seconds; Digital Factory asks for no more than about once a minute.
        m_timer.Start(m_printer.cloud() ? 30000 : 5000);
    }

    ~UltimakerPrinterDialog() override
    {
        m_timer.Stop();
        *m_alive = false;
    }

private:
    // Reads the printer on a worker thread; the result comes back on the GUI thread.
    void refresh(bool with_camera)
    {
        if (m_busy.exchange(true))
            return;
        std::shared_ptr<std::atomic<bool>> alive = m_alive;
        const UltimakerPrinterRef          ref   = m_printer;
        std::thread([this, alive, ref, with_camera] {
            auto snap = std::make_shared<Snapshot>();
            if (ref.cloud()) {
                UM::CloudClient   client(UM::SessionStore::get());
                UM::ClusterStatus status;
                if (client.cluster_status(ref.cluster_id, status, snap->error) == UM::CODE_OK) {
                    snap->printers = std::move(status.printers);
                    snap->jobs     = std::move(status.jobs);
                }
                std::string url, ignored;
                if (with_camera && !ref.printer_uuid.empty() &&
                    client.webcam_snapshot_url(ref.cluster_id, ref.printer_uuid, url, ignored) == UM::CODE_OK)
                    UM::CloudClient::download(url, snap->camera, ignored);
            } else {
                UM::LanClient client(ref.host);
                if (client.printers(snap->printers, snap->error) == UM::CODE_OK)
                    client.jobs(snap->jobs, snap->error);
                std::string ignored;
                if (with_camera && client.snapshot(snap->camera, ignored) != UM::CODE_OK)
                    snap->camera.clear();
            }
            wxGetApp().CallAfter([this, alive, snap] {
                if (!*alive)
                    return;
                m_busy = false;
                show(*snap);
            });
        }).detach();
    }

    void act(const std::string& action)
    {
        int         code = UM::CODE_NETWORK;
        std::string error;
        const UM::Job job = m_active;
        run_busy(this, GetTitle(), _L("Sending to the printer…"), [&] {
            code = m_printer.cloud() ? UM::CloudClient(UM::SessionStore::get()).job_action(m_printer.cluster_id, job.uuid, action, error) :
                                       UM::LanClient(m_printer.host).job_action(job.uuid, action, error);
        });
        if (code != UM::CODE_OK)
            MessageDialog(this, from_u8(error.empty() ? _u8L("The printer did not accept the command.") : error), GetTitle(),
                          wxOK | wxICON_WARNING)
                .ShowModal();
        refresh(false);
    }

    void show(const Snapshot& snap)
    {
        if (!snap.error.empty() && snap.printers.empty()) {
            m_status->SetLabel(format_wxstr(_L("Could not reach the printer: %1%"), from_u8(snap.error)));
            Layout();
            return;
        }
        // The group's host printer, or the first one.
        const UM::Printer* printer = nullptr;
        for (const UM::Printer& p : snap.printers)
            if (printer == nullptr || (!m_printer.printer_uuid.empty() && p.uuid == m_printer.printer_uuid))
                printer = &p;
        wxString status = printer ? from_u8(UM::status_label(printer->status)) : _L("Unknown");
        if (snap.printers.size() > 1)
            // TRN %1% is the status of the main printer, %2% how many printers the group has.
            status = format_wxstr(_L("%1% (group of %2% printers)"), status, snap.printers.size());
        m_status->SetLabel(status);

        wxString cores;
        if (printer != nullptr)
            for (const UM::Core& c : printer->cores) {
                if (!cores.empty())
                    cores += "   ";
                // TRN Extruder slot: number, print core and material, e.g. "1: AA 0.4, PLA".
                cores += format_wxstr(_L("%1%: %2%, %3%"), c.extruder + 1, from_u8(c.print_core.empty() ? "-" : c.print_core),
                                      from_u8(c.material.type.empty() ? "-" : c.material.type));
            }
        m_cores->SetLabel(cores);

        m_active = UM::Job();
        int queued = 0;
        for (const UM::Job& j : snap.jobs) {
            if (j.active() && m_active.uuid.empty())
                m_active = j;
            else if (j.status == "queued")
                ++queued;
        }
        if (m_active.uuid.empty()) {
            m_job->SetLabel(_L("No print running."));
            m_progress->SetValue(0);
        } else {
            const int pct = std::max(0, m_active.progress());
            // TRN Current print: job name, status, time left, e.g. "cube: Printing, 12 min left".
            m_job->SetLabel(format_wxstr(_L("%1%: %2%, %3% left"), from_u8(m_active.name), from_u8(UM::status_label(m_active.status)),
                                         time_text(m_active.time_total - m_active.time_elapsed)));
            m_progress->SetValue(pct);
        }
        m_queue->SetLabel(queued > 0 ? format_wxstr(_L_PLURAL("%1% print waiting in the queue", "%1% prints waiting in the queue", queued), queued) :
                                       wxString());

        if (!snap.camera.empty()) {
            wxMemoryInputStream in(snap.camera.data(), snap.camera.size());
            wxImage             image;
            if (image.LoadFile(in, wxBITMAP_TYPE_ANY) && image.IsOk()) {
                const wxSize box = m_camera->GetSize();
                const double scale = std::min(double(box.x) / image.GetWidth(), double(box.y) / image.GetHeight());
                image.Rescale(std::max(1, int(image.GetWidth() * scale)), std::max(1, int(image.GetHeight() * scale)), wxIMAGE_QUALITY_HIGH);
                m_camera->SetBitmap(wxBitmap(image));
            }
        }
        update_buttons();
        Layout();
    }

    void update_buttons()
    {
        const bool has_job = !m_active.uuid.empty();
        m_pause->Enable(has_job && (m_active.status == "printing" || m_active.status == "paused"));
        m_pause->SetLabel(m_active.status == "paused" ? _L("Resume") : _L("Pause"));
        m_abort->Enable(has_job);
    }

    UltimakerPrinterRef                m_printer;
    std::shared_ptr<std::atomic<bool>> m_alive;
    std::atomic<bool>                  m_busy{false};
    UM::Job                            m_active;
    wxTimer                            m_timer;
    wxStaticText*                      m_status{nullptr};
    wxStaticText*                      m_cores{nullptr};
    wxStaticText*                      m_job{nullptr};
    wxStaticText*                      m_queue{nullptr};
    wxGauge*                           m_progress{nullptr};
    wxStaticBitmap*                    m_camera{nullptr};
    wxButton*                          m_pause{nullptr};
    wxButton*                          m_abort{nullptr};
};

} // namespace

void show_ultimaker_printer(wxWindow* parent, const UltimakerPrinterRef& printer)
{
    UltimakerPrinterDialog dlg(parent, printer);
    dlg.ShowModal();
}

}} // namespace Slic3r::GUI
