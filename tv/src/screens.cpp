#include "screens.hpp"

#include <cstdio>

namespace xs::screens {

using namespace ui;
using namespace ui::colors;

namespace {

constexpr int kMargin = 120;

void header(Ui &ui) {
    ui.rounded(kMargin, 64, 44, 44, 10, kGreen);
    ui.rounded(kMargin + 12, 76, 20, 20, 10, kBackground);
    ui.text("Xbox Stream", kMargin + 64, 62, 40, kText, Weight::Bold);
}

// Hint line at the bottom right, e.g. "BACK  Exit".
void footer_hint(Ui &ui, const std::string &key, const std::string &action) {
    int x = 1920 - kMargin;
    x -= ui.text(action, x, 984, 32, kDim, Weight::Regular, Align::Right);
    x -= 16;
    int w = ui.measure(key, 24, Weight::Bold) + 24;
    ui.rounded(x - w, 986, w, 40, 8, kPanelHi);
    ui.text(key, x - w / 2, 990, 24, kText, Weight::Bold, Align::Center);
}

void step_badge(Ui &ui, int x, int y, const char *n) {
    ui.rounded(x, y, 56, 56, 28, kGreen);
    ui.text(n, x + 28, y + 6, 36, kWhite, Weight::Bold, Align::Center);
}

std::string display_uri(std::string uri) {
    for (const char *p : {"https://", "http://", "www."})
        if (uri.rfind(p, 0) == 0) uri.erase(0, std::string(p).size());
    return uri;
}

}  // namespace

std::string signin_qr_url(const std::string &uri, const std::string &code) {
    // microsoft.com/link accepts the code as ?otc=, saving typing on the phone.
    if (code.empty()) return uri;
    return uri + (uri.find('?') == std::string::npos ? "?otc=" : "&otc=") + code;
}

void sign_in(Ui &ui, const SignIn &s, double t) {
    ui.clear(kBackground);
    header(ui);
    ui.text("Sign in with your Microsoft account", kMargin, 190, 68, kText, Weight::Regular);
    ui.text("Use the account your Xbox is signed in with.", kMargin, 280, 34, kDim, Weight::Light);

    int x = kMargin, y = 400;
    step_badge(ui, x, y, "1");
    ui.text("On your phone or computer, go to", x + 84, y + 8, 36, kDim);
    ui.text(display_uri(s.uri.empty() ? "https://www.microsoft.com/link" : s.uri), x + 84, y + 62, 76, kText,
            Weight::Bold);

    y = 620;
    step_badge(ui, x, y, "2");
    ui.text("Enter this code", x + 84, y + 8, 36, kDim);
    int bx = x + 84, by = y + 66;
    if (s.code.empty()) {
        ui.rounded(bx, by, 700, 150, 20, kPanel);
        ui.spinner(bx + 350, by + 75, 36, t, kDim);
    } else {
        // Each character in its own cell, so the code reads clearly from across the room.
        constexpr int kCell = 84, kGap = 12;
        int w = static_cast<int>(s.code.size()) * (kCell + kGap) - kGap;
        ui.rounded(bx - 24, by, w + 48, 150, 20, kPanel);
        for (size_t i = 0; i < s.code.size(); i++) {
            int cx = bx + static_cast<int>(i) * (kCell + kGap);
            ui.rounded(cx, by + 20, kCell, 110, 12, kPanelHi);
            ui.text(std::string(1, s.code[i]), cx + kCell / 2, by + 28, 84, kText, Weight::Bold, Align::Center);
        }
    }

    // QR code to the sign-in page.
    constexpr int kQr = 440, qx = 1920 - kMargin - kQr, qy = 380;
    if (!s.code.empty()) ui.qr(signin_qr_url(s.uri, s.code), qx, qy, kQr);
    else ui.rounded(qx, qy, kQr, kQr, 16, kPanel);
    ui.text("Or scan with your phone", qx + kQr / 2, qy + kQr + 28, 34, kDim, Weight::Regular, Align::Center);

    if (!s.error.empty()) {
        ui.text(s.error, kMargin, 984, 32, kRed);
    } else if (!s.code.empty()) {
        ui.spinner(kMargin + 18, 1004, 16, t, kGreenHi);
        int secs = static_cast<int>(s.seconds_left);
        char line[96];
        snprintf(line, sizeof line, "Waiting for you to sign in  \xC2\xB7  code expires in %d:%02d", secs / 60,
                 secs % 60);
        ui.text(line, kMargin + 52, 984, 32, kDim);
    } else {
        ui.text("Getting a code\xE2\x80\xA6", kMargin, 984, 32, kDim);
    }
    footer_hint(ui, "BACK", "Exit");
}

void busy(Ui &ui, const std::string &title, const std::string &detail, double t) {
    ui.clear(kBackground);
    header(ui);
    ui.spinner(960, 440, 56, t, kGreenHi);
    ui.text(title, 960, 560, 60, kText, Weight::Regular, Align::Center);
    if (!detail.empty()) ui.text(detail, 960, 650, 34, kDim, Weight::Light, Align::Center);
    footer_hint(ui, "BACK", "Cancel");
}

void error(Ui &ui, const std::string &title, const std::string &message, const std::string &hint) {
    ui.clear(kBackground);
    header(ui);
    ui.rounded(960 - 48, 360, 96, 96, 48, kRed);
    ui.text("!", 960, 366, 72, kWhite, Weight::Bold, Align::Center);
    ui.text(title, 960, 500, 60, kText, Weight::Regular, Align::Center);
    // Long messages (raw errors) are cut into lines of ~90 characters at spaces.
    std::string rest = message;
    int y = 600;
    for (int line = 0; line < 4 && !rest.empty(); line++, y += 48) {
        size_t cut = rest.size() <= 90 ? rest.size() : rest.rfind(' ', 90);
        if (cut == std::string::npos || cut == 0) cut = std::min<size_t>(90, rest.size());
        ui.text(rest.substr(0, cut), 960, y, 34, kDim, Weight::Light, Align::Center);
        rest.erase(0, cut);
        while (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
    }
    ui.text(hint, 960, 984, 32, kDim, Weight::Regular, Align::Center);
}

}  // namespace xs::screens
