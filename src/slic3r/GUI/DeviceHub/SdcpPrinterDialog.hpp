#pragma once

#include <atomic>
#include <memory>
#include <string>

#include <wx/string.h>
#include <wx/timer.h>

#include "slic3r/GUI/GUI_Utils.hpp"
#include "slic3r/Utils/SdcpStatus.hpp"

class Button;
class Label;
class wxWindow;

namespace Slic3r { namespace GUI {

// Status and print controls (pause, resume, stop) of an Elegoo resin printer on the network,
// which speaks SDCP and has no web page of its own.
class SdcpPrinterDialog : public DPIDialog
{
public:
    SdcpPrinterDialog(wxWindow* parent, const wxString& name, const std::string& host);
    ~SdcpPrinterDialog() override;

protected:
    void on_dpi_changed(const wxRect& suggested_rect) override;

private:
    void refresh_status();
    void show_status(bool online, const SdcpStatus& status);
    void send(SdcpCommand command);

    std::string                        m_host;
    std::shared_ptr<std::atomic<bool>> m_alive;
    std::shared_ptr<std::atomic<bool>> m_busy;
    wxTimer                            m_timer;
    Label*                             m_status{nullptr};
    Label*                             m_file{nullptr};
    Button*                            m_pause{nullptr};
    Button*                            m_resume{nullptr};
    Button*                            m_stop{nullptr};
};

}} // namespace Slic3r::GUI
