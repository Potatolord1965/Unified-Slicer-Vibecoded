#include "AboutDialog.hpp"
#include "I18N.hpp"

#include "libslic3r/Utils.hpp"
#include "libslic3r/Color.hpp"
#include "BuildCommit.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "MainFrame.hpp"
#include "format.hpp"
#include "Widgets/Button.hpp"
#include "libslic3r_version.h"

#include "slic3r/GUI/GUI_Utils.hpp"
#include "libslic3r/libslic3r.h"
#include "slic3r/GUI/wxExtensions.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include <vector>
#include <wx/clipbrd.h>
#include <wx/panel.h>
#include <wx/wx.h>
#include <wx/gdicmn.h>
#include <wx/event.h>
#include <wx/dcclient.h>
#include <wx/dialog.h>
#include <wx/toplevel.h>
#include <wx/sizer.h>
#include <wx/html/htmlwin.h>
#include <wx/string.h>
#include <wx/colour.h>
#include <wx/dataobj.h>
#include <wx/statline.h>

namespace Slic3r {
namespace GUI {

AboutDialogLogo::AboutDialogLogo(wxWindow* parent)
    : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize)
{
    this->SetBackgroundColour(*wxWHITE);
    this->logo = ScalableBitmap(this, Slic3r::var("OrcaSlicer_192px.png"), wxBITMAP_TYPE_PNG);
    this->SetMinSize(this->logo.GetBmpSize());

    this->Bind(wxEVT_PAINT, &AboutDialogLogo::onRepaint, this);
}

void AboutDialogLogo::onRepaint(wxEvent &event)
{
    wxPaintDC dc(this);
    dc.SetBackgroundMode(wxTRANSPARENT);

    wxSize size = this->GetSize();
    int logo_w = this->logo.GetBmpWidth();
    int logo_h = this->logo.GetBmpHeight();
    dc.DrawBitmap(this->logo.bmp(), (size.GetWidth() - logo_w)/2, (size.GetHeight() - logo_h)/2, true);

    event.Skip();
}


// -----------------------------------------
// CopyrightsDialog
// -----------------------------------------
CopyrightsDialog::CopyrightsDialog()
    : DPIDialog(static_cast<wxWindow*>(wxGetApp().mainframe), wxID_ANY, from_u8((boost::format("%1% - %2%")
        % (wxGetApp().is_editor() ? SLIC3R_APP_NAME : GCODEVIEWER_APP_NAME)
        % _utf8(L("License Info"))).str()),
        wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
{
    this->SetFont(wxGetApp().normal_font());
	this->SetBackgroundColour(*wxWHITE);

    wxStaticLine *staticline1 = new wxStaticLine( this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxLI_HORIZONTAL );

	auto sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add( staticline1, 0, wxEXPAND | wxALL, 5 );

    fill_entries();

    m_html = new wxHtmlWindow(this, wxID_ANY, wxDefaultPosition,
                              wxSize(40 * em_unit(), 20 * em_unit()), wxHW_SCROLLBAR_AUTO);
    m_html->SetMinSize(wxSize(FromDIP(870),FromDIP(520)));
    m_html->SetBackgroundColour(*wxWHITE);
    wxFont font = get_default_font(this);
    const int fs = font.GetPointSize();
    const int fs2 = static_cast<int>(1.2f*fs);
    int size[] = { fs, fs, fs, fs, fs2, fs2, fs2 };

    m_html->SetFonts(font.GetFaceName(), font.GetFaceName(), size);
    m_html->SetBorders(2);
    m_html->SetPage(get_html_text());

    sizer->Add(m_html, 1, wxEXPAND | wxALL, 15);
    m_html->Bind(wxEVT_HTML_LINK_CLICKED, &CopyrightsDialog::onLinkClicked, this);

    SetSizer(sizer);
    sizer->SetSizeHints(this);
    CenterOnParent();
    wxGetApp().UpdateDlgDarkUI(this);
}

void CopyrightsDialog::fill_entries()
{
    m_entries = {
        { "Admesh",                                                   "",      "https://admesh.readthedocs.io/" },
        { "ankerl::unordered_dense",                                  "",      "https://github.com/martinus/unordered_dense" },
        { "Anti-Grain Geometry",                                      "",      "http://antigrain.com" },
        { "ArcWelderLib",                                             "",      "https://plugins.octoprint.org/plugins/arc_welder" },
        { "Assimp (Open Asset Import Library)",                       "",      "https://github.com/assimp/assimp" },
        { "Boost",                                                    "",      "http://www.boost.org" },
        { "c-blosc",                                                  "",      "https://github.com/Blosc/c-blosc" },
        { "Cereal",                                                   "",      "http://uscilab.github.io/cereal" },
        { "CGAL",                                                     "",      "https://www.cgal.org" },
        { "Clipper",                                                  "",      "http://www.angusj.co" },
        { "Clipper2",                                                 "",      "https://github.com/AngusJohnson/Clipper2" },
        { "Comic Neue, OpenDyslexic, Nanum Gothic and Sarabun fonts", "",      "https://openfontlicense.org" },
        { "CPython",                                                  "",      "https://www.python.org" },
        { "Draco",                                                    "",      "https://google.github.io/draco/" },
        { "earcut.hpp",                                               "",      "https://github.com/mapbox/earcut.hpp" },
        { "Eigen3",                                                   "",      "http://eigen.tuxfamily.org" },
        { "ELEGOO LAN service web app",                               "",      "https://github.com/OrcaSlicer/OrcaSlicer" },
        { "Element Plus",                                             "",      "https://element-plus.org" },
        { "Expat",                                                    "",      "http://www.libexpat.org" },
        { "fast_float",                                               "",      "https://github.com/fastfloat/fast_float" },
        { "FFmpeg",                                                   "",      "https://ffmpeg.org" },
        { "GLAD (Multi-Language GL Loader-Generator)",                "",      "https://github.com/Dav1dde/glad" },
        { "GLFW",                                                     "",      "https://www.glfw.org" },
        { "GMP",                                                      "",      "https://gmplib.org" },
        { "GNU gettext",                                              "",      "https://www.gnu.org/software/gettext" },
        { "HarmonyOS Sans SC font",                                   "",      "https://developer.harmonyos.com/cn/docs/design/des-guides/font-0000001157868583" },
        { "HIDAPI",                                                   "",      "https://github.com/libusb/hidapi" },
        { "ImGUI",                                                    "",      "https://github.com/ocornut/imgui" },
        { "ImGuizmo",                                                 "",      "https://github.com/CedricGuillemet/ImGuizmo" },
        { "jQuery",                                                   "",      "https://jquery.com" },
        { "lib_fts",                                                  "",      "https://www.forrestthewoods.com" },
        { "libcurl",                                                  "",      "https://curl.se/libcurl" },
        { "libdatachannel",                                           "",      "https://github.com/paullouisageneau/libdatachannel" },
        { "Libigl",                                                   "",      "https://libigl.github.io" },
        { "libjpeg-turbo",                                            "",      "https://libjpeg-turbo.org" },
        { "libnest2d",                                                "",      "https://github.com/tamasmeszaros/libnest2d" },
        { "libnoise",                                                 "",      "https://github.com/SoftFever/Orca-deps-libnoise" },
        { "libpng",                                                   "",      "http://www.libpng.org/pub/png/libpng.html" },
        { "MCUT",                                                     "",      "https://github.com/cutdigital/mcut" },
        { "MD4C",                                                     "",      "https://github.com/mity/md4c" },
        { "mdns",                                                     "",      "https://github.com/mjansson/mdns" },
        { "Mesa 3D",                                                  "",      "https://mesa3d.org" },
        { "miniLZO",                                                  "",      "https://www.oberhumer.com/opensource/lzo" },
        { "Miniz",                                                    "",      "https://github.com/richgel999/miniz" },
        { "MPFR",                                                     "",      "https://www.mpfr.org" },
        { "Nanosvg",                                                  "",      "https://github.com/memononen/nanosvg" },
        { "nlohmann/json",                                            "",      "https://json.nlohmann.me" },
        { "NLopt",                                                    "",      "https://github.com/stevengj/nlopt" },
        { "Open Cascade",                                             "",      "https://www.opencascade.com" },
        { "OpenCV",                                                   "",      "https://opencv.org" },
        { "OpenEXR",                                                  "",      "https://openexr.com" },
        { "OpenGL",                                                   "",      "https://www.opengl.org" },
        { "OpenSSL",                                                  "",      "https://www.openssl.org" },
        { "OpenVDB",                                                  "",      "https://www.openvdb.org" },
        { "Pinia",                                                    "",      "https://pinia.vuejs.org" },
        { "PoEdit",                                                   "",      "https://poedit.net" },
        { "PrusaSlicer",                                              "",      "https://www.prusa3d.com" },
        { "pybind11",                                                 "",      "https://github.com/pybind/pybind11" },
        { "Qhull",                                                    "",      "http://qhull.org" },
        { "QOI",                                                      "",      "https://qoiformat.org" },
        { "QR Code generator library",                                "",      "https://www.nayuki.io/page/qr-code-generator-library" },
        { "Real-Time DXT1/DXT5 C compression library",                "",      "https://github.com/Cyan4973/RygsDXTc" },
        { "SemVer",                                                   "",      "https://semver.org" },
        { "SGI GLU tessellator (libtess)",                            "",      "https://gitlab.freedesktop.org/mesa/glu" },
        { "Shinyprofiler",                                            "",      "https://code.google.com/p/shinyprofiler" },
        { "SolveSpace",                                               "",      "https://solvespace.com" },
        { "SuperSlicer",                                              "",      "https://github.com/supermerill/SuperSlicer" },
        { "Swiper",                                                   "",      "https://swiperjs.com" },
        { "TBB",                                                      "",      "https://www.intel.cn/content/www/cn/zh/developer/tools/oneapi/onetbb.html" },
        { "uv",                                                       "",      "https://github.com/astral-sh/uv" },
        { "Viewer.js",                                                "",      "https://github.com/fengyuanchen/viewerjs" },
        { "Vue",                                                      "",      "https://vuejs.org" },
        { "vue-i18n",                                                 "",      "https://vue-i18n.intlify.dev" },
        { "WebView2 SDK",                                             "",      "https://developer.microsoft.com/microsoft-edge/webview2" },
        { "wxInspector",                                              "",      "https://github.com/Noisyfox/wxInspector" },
        { "wxWidgets",                                                "",      "https://www.wxwidgets.org" },
        { "xterm.js",                                                 "",      "https://xtermjs.org" },
        { "zlib",                                                     "",      "http://zlib.net" },

    };
}

wxString CopyrightsDialog::get_html_text()
{
    wxColour bgr_clr = wxGetApp().get_window_default_clr();//wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOW);

    const auto text_clr = wxGetApp().get_label_clr_default();// wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOWTEXT);
    const auto text_clr_str = encode_color(ColorRGB(text_clr.Red(), text_clr.Green(), text_clr.Blue()));
    const auto bgr_clr_str = encode_color(ColorRGB(bgr_clr.Red(), bgr_clr.Green(), bgr_clr.Blue()));

    const wxString copyright_str = _L("Copyright") + "&copy; ";

    wxString text = wxString::Format(
        "<html>"
            "<body bgcolor= %s link= %s>"
            "<font color=%s>"
                "<font size=\"5\">%s</font><br/>"
                "<font size=\"5\">%s</font>"
                "<a href=\"%s\">%s.</a><br/>"
                "<font size=\"5\">%s.</font><br/>"
                "<br /><br />"
                "<font size=\"5\">%s</font><br/>"
                "<font size=\"5\">%s:</font><br/>"
                "<br />"
                "<font size=\"3\">",
         bgr_clr_str, text_clr_str, text_clr_str,
        _L("License"),
        _L("Unified Slicer is licensed under "),
        "https://www.gnu.org/licenses/agpl-3.0.html",_L("GNU Affero General Public License, version 3"),
        _L("Unified Slicer is based on OrcaSlicer, which is based on PrusaSlicer and BambuStudio"),
        _L("Libraries"),
        _L("This software uses open source components whose copyright and other proprietary rights belong to their respective owners"));

    for (auto& entry : m_entries) {
        text += format_wxstr(
                    "%s<br/>"
                    , entry.lib_name);

         text += wxString::Format(
                    "<a href=\"%s\">%s</a><br/><br/>"
                    , entry.link, entry.link);
    }

    // TRN %1% is the file name THIRD_PARTY_NOTICES.txt, shown as a link.
    text += format_wxstr(_L("The licenses and notices of these components are in %1%, which comes with Unified Slicer."),
                         "<a href=\"https://github.com/Potatolord1965/Unified-Slicer-Vibecoded/blob/main/THIRD_PARTY_NOTICES.txt\">THIRD_PARTY_NOTICES.txt</a>");

    text += wxString(
                "</font>"
            "</font>"
            "</body>"
        "</html>");

    return text;
}

void CopyrightsDialog::on_dpi_changed(const wxRect &suggested_rect)
{
    const wxFont& font = GetFont();
    const int fs = font.GetPointSize();
    const int fs2 = static_cast<int>(1.2f*fs);
    int font_size[] = { fs, fs, fs, fs, fs2, fs2, fs2 };

    m_html->SetFonts(font.GetFaceName(), font.GetFaceName(), font_size);

    const int& em = em_unit();

    msw_buttons_rescale(this, em, { wxID_CLOSE });

    const wxSize& size = wxSize(40 * em, 20 * em);

    m_html->SetMinSize(size);
    m_html->Refresh();

    SetMinSize(size);
    Fit();

    Refresh();
}

void CopyrightsDialog::onLinkClicked(wxHtmlLinkEvent &event)
{
    wxGetApp().open_browser_with_warning_dialog(event.GetLinkInfo().GetHref());
    event.Skip(false);
}

void CopyrightsDialog::onCloseDialog(wxEvent &)
{
     this->EndModal(wxID_CLOSE);
}

AboutDialog::AboutDialog()
    : DPIDialog(static_cast<wxWindow *>(wxGetApp().mainframe),wxID_ANY,from_u8((boost::format(_utf8(L("About %s"))) % (wxGetApp().is_editor() ? SLIC3R_APP_NAME : GCODEVIEWER_APP_NAME)).str()),wxDefaultPosition,
        wxDefaultSize, /*wxCAPTION*/wxDEFAULT_DIALOG_STYLE)
{
    SetFont(wxGetApp().normal_font());
	SetBackgroundColour(*wxWHITE);

    wxPanel* m_panel = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxSize(FromDIP(560), FromDIP(125)), wxTAB_TRAVERSAL);

    wxBoxSizer *panel_versizer = new wxBoxSizer(wxVERTICAL);
    wxBoxSizer *vesizer  = new wxBoxSizer(wxVERTICAL);

    m_panel->SetSizer(panel_versizer);

    wxBoxSizer *ver_sizer = new wxBoxSizer(wxVERTICAL);

	auto main_sizer = new wxBoxSizer(wxVERTICAL);
    main_sizer->Add(m_panel, 1, wxEXPAND | wxALL, 0);
    // The version sits under the logo: the Unified Slicer wordmark spans the logo's whole width.
    main_sizer->Add(vesizer, 0, wxEXPAND | wxALL, 0);
    main_sizer->Add(ver_sizer, 0, wxEXPAND | wxALL, 0);

	bool is_dark = wxGetApp().app_config->get("dark_color_mode") == "1";

    // logo
    m_logo_bitmap = ScalableBitmap(this, is_dark ? "OrcaSlicer_about_dark" : "OrcaSlicer_about", 125);
    m_logo = new wxStaticBitmap(this, wxID_ANY, m_logo_bitmap.bmp(), wxDefaultPosition,wxDefaultSize, 0);

    panel_versizer->Add(m_logo, 1, wxALL | wxEXPAND, 0);

    // version
    {

        auto _build_string_font = Label::Body_12;
        // _build_string_font.SetStyle(wxFONTSTYLE_ITALIC);

        auto          version_string = GUI_App::format_display_version(); // _L("Unified Slicer ") + " " + std::string(SoftFever_VERSION);
        wxStaticText* version = new wxStaticText(this, wxID_ANY, version_string.c_str(), wxDefaultPosition, wxDefaultSize);
        // TRN %s is the commit the application was built from
        wxStaticText* credits_string = new wxStaticText(this, wxID_ANY, wxString::Format(_L("Build %s"), build_commit_label), wxDefaultPosition, wxDefaultSize);
        credits_string->SetFont(_build_string_font);
        wxFont version_font = GetFont();
        version_font = version_font.Scaled(1.85f); // SetPointSize(20) not works on macOS because it uses a 72 PPI reference
        version->SetFont(version_font);
        version->SetForegroundColour(wxColour("#949494"));
        credits_string->SetForegroundColour(wxColour("#949494"));
        version->SetBackgroundColour(wxColour("#FFFFFF"));
        credits_string->SetBackgroundColour(wxColour("#FFFFFF"));

        vesizer->Add(version, 0, wxRIGHT | wxALIGN_RIGHT, FromDIP(20));
        vesizer->AddSpacer(FromDIP(5));
        vesizer->Add(credits_string, 0, wxRIGHT | wxALIGN_RIGHT, FromDIP(20));
    }

    wxBoxSizer *text_sizer_horiz = new wxBoxSizer(wxHORIZONTAL);
    wxBoxSizer *text_sizer = new wxBoxSizer(wxVERTICAL);
    text_sizer_horiz->Add( 0, 0, 0, wxLEFT, FromDIP(20));

    std::vector<wxString> text_list;
    text_list.push_back(_L("Open-source slicing stands on a tradition of collaboration and attribution. Slic3r, created by Alessandro Ranellucci and the RepRap community, laid the foundation. PrusaSlicer by Prusa Research built on that work, Bambu Studio forked from PrusaSlicer, and SuperSlicer extended it with community-driven enhancements. Each project carried the work of its predecessors forward, crediting those who came before."));
    text_list.push_back(_L("OrcaSlicer began in that same spirit, drawing from PrusaSlicer, BambuStudio, SuperSlicer, and CuraSlicer. But it has since grown far beyond its origins — introducing advanced calibration tools, precise wall and seam control and hundreds of other features."));
    text_list.push_back(_L("Today, OrcaSlicer is the most widely used and actively developed open-source slicer in the 3D printing community. Many of its innovations have been adopted by other slicers, making it a driving force for the entire industry."));
    // TRN About dialog. Required notices: the app is a modified OrcaSlicer and is not an official vendor product.
    text_list.push_back(_L("Unified Slicer is a modified version of OrcaSlicer 2.5, changed in 2026 to add printing to more brands, non-planar slicing and filament tracking. It is unofficial free software, provided as is, with no warranty. It is not affiliated with or endorsed by OrcaSlicer, Unlayered or any printer maker or software vendor it works with; their names and trademarks belong to their owners. Check every sliced file before printing and never leave a printer unattended."));

    text_sizer->Add( 0, 0, 0, wxTOP, FromDIP(15));
    bool is_zh = wxGetApp().app_config->get("language") == "zh_CN";
    for (int i = 0; i < text_list.size(); i++)
    {
        auto staticText = new wxStaticText( this, wxID_ANY, wxEmptyString,wxDefaultPosition,wxSize(FromDIP(520), -1), wxALIGN_LEFT );
        staticText->SetForegroundColour(wxColour(107, 107, 107));
        staticText->SetBackgroundColour(*wxWHITE);
        staticText->SetMinSize(wxSize(FromDIP(520), -1));
        staticText->SetFont(Label::Body_12);
        if (is_zh) {
            wxString find_txt = "";
            wxString count_txt = "";
            for (auto  o = 0; o < text_list[i].length(); o++) {
                auto size = staticText->GetTextExtent(count_txt);
                if (size.x < FromDIP(506)) {
                    find_txt += text_list[i][o];
                    count_txt += text_list[i][o];
                } else {
                    find_txt += "\n";
                    find_txt += text_list[i][o];
                    count_txt = text_list[i][o];
                }
            }
            staticText->SetLabel(find_txt);
        } else {
            staticText->SetLabel(text_list[i]);
            staticText->Wrap(FromDIP(520));
        }

        text_sizer->Add( staticText, 0, wxUP | wxDOWN, FromDIP(3));
    }

    text_sizer_horiz->Add(text_sizer, 1, wxALL,0);
    ver_sizer->Add(text_sizer_horiz, 0, wxALL,0);
    ver_sizer->Add( 0, 0, 0, wxTOP, FromDIP(43));

    wxBoxSizer *copyright_ver_sizer = new wxBoxSizer(wxVERTICAL);
    wxBoxSizer *copyright_hor_sizer = new wxBoxSizer(wxHORIZONTAL);

    copyright_hor_sizer->Add(copyright_ver_sizer, 0, wxLEFT, FromDIP(20));

    wxStaticText *html_text = new wxStaticText(this, wxID_ANY, _L("Copyright (C) 2026 OrcaSlicer Pte Ltd and contributors. Unified Slicer changes (C) 2026 Unified Slicer contributors. Licensed under the GNU AGPL-3.0."), wxDefaultPosition, wxDefaultSize);
    html_text->SetForegroundColour(wxColour(107, 107, 107));
    html_text->Wrap(FromDIP(520));

    copyright_ver_sizer->Add(html_text, 0, wxALL , 0);

    m_html = new wxHtmlWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxHW_SCROLLBAR_NEVER /*NEVER*/);
      {
          wxFont font = get_default_font(this);
          const int fs = font.GetPointSize()-1;
          int size[] = {fs,fs,fs,fs,fs,fs,fs};
          m_html->SetFonts(font.GetFaceName(), font.GetFaceName(), size);
          m_html->SetMinSize(wxSize(FromDIP(-1), FromDIP(16)));
          m_html->SetBorders(2);
          wxColour   bgr_clr = GetBackgroundColour();
          const auto bgr_clr_str = encode_color(ColorRGB(bgr_clr.Red(), bgr_clr.Green(), bgr_clr.Blue()));
          const auto text = from_u8(
              (boost::format(
              "<html>"
              "<body bgcolor= \"" + bgr_clr_str + "\" >"
              "<p style=\"text-align:left\"><a style=\"color:#767676\" href=\"https://github.com/Potatolord1965/Unified-Slicer-Vibecoded\">Source code</a>"
              " &middot; <a style=\"color:#767676\" href=\"https://github.com/Potatolord1965/Unified-Slicer-Vibecoded/blob/main/PRIVACY.md\">Privacy</a>"
              " &middot; <a style=\"color:#767676\" href=\"https://www.orcaslicer.com\">OrcaSlicer</a></p>"
              "</body>"
              "</html>")
            ).str());
          m_html->SetPage(text);
          copyright_ver_sizer->Add(m_html, 0, wxEXPAND, 0);
          m_html->Bind(wxEVT_HTML_LINK_CLICKED, &AboutDialog::onLinkClicked, this);
      }
    //Add "Portions copyright" button
    Button* button_portions = new Button(this,_L("License Info"));
    button_portions->SetStyle(ButtonStyle::Regular, ButtonType::Window);

    wxBoxSizer *copyright_button_ver = new wxBoxSizer(wxVERTICAL);
    copyright_button_ver->Add( 0, 0, 0, wxTOP, FromDIP(10));
    copyright_button_ver->Add(button_portions, 0, wxALL,0);

    copyright_hor_sizer->AddStretchSpacer();
    copyright_hor_sizer->Add(copyright_button_ver, 0, wxRIGHT, FromDIP(20));

    ver_sizer->Add(copyright_hor_sizer, 0, wxEXPAND ,0);
    ver_sizer->Add( 0, 0, 0, wxTOP, FromDIP(30));
    button_portions->Bind(wxEVT_BUTTON, &AboutDialog::onCopyrightBtn, this);

    wxGetApp().UpdateDlgDarkUI(this);
	SetSizer(main_sizer);
    Layout();
    Fit();
    CenterOnParent();
}

void AboutDialog::on_dpi_changed(const wxRect &suggested_rect)
{
    m_logo_bitmap.msw_rescale();
    m_logo->SetBitmap(m_logo_bitmap.bmp());

    const wxFont& font = GetFont();
    const int fs = font.GetPointSize() - 1;
    int font_size[] = { fs, fs, fs, fs, fs, fs, fs };
    m_html->SetFonts(font.GetFaceName(), font.GetFaceName(), font_size);

    const int& em = em_unit();

    msw_buttons_rescale(this, em, { wxID_CLOSE, m_copy_rights_btn_id });

    m_html->SetMinSize(wxSize(-1, 16 * em));
    m_html->Refresh();

    const wxSize& size = wxSize(65 * em, 30 * em);

    SetMinSize(size);
    Fit();
    Refresh();
}

void AboutDialog::onLinkClicked(wxHtmlLinkEvent &event)
{
    wxGetApp().open_browser_with_warning_dialog(event.GetLinkInfo().GetHref());
    event.Skip(false);
}

void AboutDialog::onCloseDialog(wxEvent &)
{
    this->EndModal(wxID_CLOSE);
}

void AboutDialog::onCopyrightBtn(wxEvent &)
{
    CopyrightsDialog dlg;
    dlg.ShowModal();
}

void AboutDialog::onCopyToClipboard(wxEvent&)
{
    wxTheClipboard->Open();
    wxTheClipboard->SetData(new wxTextDataObject(_L("Version") + " " + GUI_App::format_display_version()));
    wxTheClipboard->Close();
}

} // namespace GUI
} // namespace Slic3r
