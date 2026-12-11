// Full-screen layouts (1920x1080) drawn with ui::Ui. Pure drawing: no app state lives here.
#pragma once

#include <string>
#include <vector>

#include "ui.hpp"

namespace xs::screens {

struct SignIn {
    std::string uri;          // verification URI from Microsoft, e.g. https://www.microsoft.com/link
    std::string code;         // user code; empty while it is being requested
    double seconds_left = 0;  // until the code expires
    std::string error;        // shown instead of the waiting line, if set
};

// URL the QR code opens: the verification page with the code pre-filled where supported.
std::string signin_qr_url(const std::string &uri, const std::string &code);

void sign_in(ui::Ui &ui, const SignIn &s, double t);

// Logo for the header (app's logo.png); may be null.
void set_logo(SDL_Texture *logo);

constexpr int kConsoleColumns = 3;  // console tiles per row on the start screen

struct ConsoleTile {
    std::string name;
    std::string type;         // API value, e.g. XboxSeriesX
    std::string power_state;  // API value, e.g. On, ConnectedStandby
};

struct Home {
    std::string gamertag, real_name, email;
    SDL_Texture *avatar = nullptr;  // round gamerpic, may be null
    std::vector<ConsoleTile> consoles;
    int focus = 1;                  // -1 = Settings, 0 = Sign out, 1.. = consoles[focus - 1]
    bool confirm_sign_out = false;  // dialog shown
    int dialog_focus = 1;           // 0 = Sign out, 1 = Cancel
};

void home(ui::Ui &ui, const Home &h);

struct SettingRow {
    std::string label, value, help;
};

// Settings: rows of label / value (Left/Right changes the focused one).
void settings(ui::Ui &ui, const std::vector<SettingRow> &rows, int focus);

// In-stream menu drawn over the video (transparent elsewhere). focus: 0 Resume, 1 Disconnect, 2 Quit.
// Banner over the video after the console's idle warning.
void idle_warning(ui::Ui &ui, int seconds);
void stream_menu(ui::Ui &ui, int focus);

// Progress screen: spinner, title and detail line (e.g. "Connecting to <console>").
void busy(ui::Ui &ui, const std::string &title, const std::string &detail, double t);

// Error with a hint line for what the buttons do.
void error(ui::Ui &ui, const std::string &title, const std::string &message, const std::string &hint);

}  // namespace xs::screens
