#include "screens.hpp"

#include <algorithm>
#include <cstdio>

namespace xs::screens {

using namespace ui;
using namespace ui::colors;

namespace {

constexpr int kMargin = 120;
SDL_Texture *g_logo = nullptr;

void header(Ui &ui) {
    if (g_logo) {
        ui.image(g_logo, kMargin - 12, 50, 76, 76);
    } else {
        ui.rounded(kMargin, 64, 44, 44, 10, kGreen);
        ui.rounded(kMargin + 12, 76, 20, 20, 10, kBackground);
    }
    ui.text("xbStreamTV", kMargin + 74, 62, 40, kText, Weight::Bold);
}

// Hints at the bottom right, e.g. {{"OK", "Select"}, {"BACK", "Exit"}}.
void footer_hints(Ui &ui, const std::vector<std::pair<std::string, std::string>> &hints) {
    int x = 1920 - kMargin;
    for (auto it = hints.rbegin(); it != hints.rend(); ++it) {
        x -= ui.text(it->second, x, 984, 32, kDim, Weight::Regular, Align::Right);
        x -= 16;
        int w = ui.measure(it->first, 24, Weight::Bold) + 24;
        ui.rounded(x - w, 986, w, 40, 8, kPanelHi);
        ui.text(it->first, x - w / 2, 990, 24, kText, Weight::Bold, Align::Center);
        x -= w + 48;
    }
}

void footer_hint(Ui &ui, const std::string &key, const std::string &action) { footer_hints(ui, {{key, action}}); }

// Text that shrinks (down to `min_size`) to fit `max_w`.
void fit_text(Ui &ui, const std::string &s, int x, int y, int size, int min_size, int max_w, Color c, Weight w,
              Align a) {
    while (size > min_size && ui.measure(s, size, w) > max_w) size -= 2;
    ui.text(s, x, y, size, c, w, a);
}

void button(Ui &ui, const std::string &label, int x, int y, int w, int h, bool focused) {
    if (focused) ui.focus_ring(x, y, w, h, 14, 5, kWhite);
    ui.rounded(x, y, w, h, 14, focused ? Color{78, 78, 78} : kPanelHi);
    ui.text(label, x + w / 2, y + (h - 44) / 2, 34, kText, Weight::Regular, Align::Center);
}

std::string pretty_type(const std::string &t) {
    if (t == "XboxSeriesX") return "Xbox Series X";
    if (t == "XboxSeriesS") return "Xbox Series S";
    if (t == "XboxOneX") return "Xbox One X";
    if (t == "XboxOneS") return "Xbox One S";
    if (t == "XboxOne") return "Xbox One";
    return t;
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

void set_logo(SDL_Texture *logo) { g_logo = logo; }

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

void home(Ui &ui, const Home &h) {
    ui.clear(kBackground);
    header(ui);

    // Account card.
    constexpr int cx = kMargin, cy = 190, cw = 540, ch = 740, mid = cx + cw / 2;
    ui.rounded(cx, cy, cw, ch, 24, kPanel);
    constexpr int av = 220;
    if (h.avatar) {
        ui.image(h.avatar, mid - av / 2, cy + 60, av, av);
    } else {
        ui.rounded(mid - av / 2, cy + 60, av, av, av / 2, kPanelHi);
        if (!h.gamertag.empty())
            ui.text(h.gamertag.substr(0, 1), mid, cy + 60 + 50, 110, kDim, Weight::Bold, Align::Center);
    }
    fit_text(ui, h.gamertag, mid, cy + 320, 52, 32, cw - 60, kText, Weight::Bold, Align::Center);
    if (!h.real_name.empty()) fit_text(ui, h.real_name, mid, cy + 400, 36, 26, cw - 60, kText, Weight::Regular, Align::Center);
    if (!h.email.empty()) fit_text(ui, h.email, mid, cy + 452, 30, 22, cw - 60, kDim, Weight::Light, Align::Center);
    button(ui, "Settings", cx + 70, cy + ch - 230, cw - 140, 80, h.focus == -1 && !h.confirm_sign_out);
    button(ui, "Sign out", cx + 70, cy + ch - 130, cw - 140, 80, h.focus == 0 && !h.confirm_sign_out);

    // Consoles.
    constexpr int gx = cx + cw + 100, gy = 190;
    ui.text("Your consoles", gx, gy, 48, kText);
    constexpr int tw = 252, th = 340, gap = 48;
    if (h.consoles.empty()) {
        ui.text("No consoles found on this account.", gx, gy + 110, 36, kDim);
        ui.text("On your Xbox, turn on Settings \xE2\x80\xBA Devices & connections \xE2\x80\xBA Remote features.", gx,
                gy + 166, 30, kDim, Weight::Light);
    }
    for (size_t i = 0; i < h.consoles.size() && i < 2 * kConsoleColumns; i++) {
        const auto &c = h.consoles[i];
        int col = static_cast<int>(i) % kConsoleColumns, row = static_cast<int>(i) / kConsoleColumns;
        int x = gx + col * (tw + gap), y = gy + 100 + row * (th + gap), mx = x + tw / 2;
        bool focused = h.focus == static_cast<int>(i) + 1 && !h.confirm_sign_out;
        bool on = c.power_state == "On";
        bool standby = c.power_state.find("Standby") != std::string::npos;
        ui.focus_ring(x, y, tw, th, 18, focused ? 6 : 4, focused ? kWhite : Color{90, 90, 90});
        ui.rounded(x, y, tw, th, 18, focused ? kPanelHi : kPanel);
        // Series X-style tower: tall black box, power light in the top corner.
        ui.fill(mx - 48, y + 24, 96, 140, {18, 18, 18});
        ui.rounded(mx - 48 + 12, y + 24 + 12, 18, 18, 9, on ? kWhite : Color{95, 95, 95});
        fit_text(ui, c.name, mx, y + 186, 40, 26, tw - 24, kText, Weight::Bold, Align::Center);
        ui.text(pretty_type(c.type), mx, y + 238, 28, kDim, Weight::Regular, Align::Center);
        const char *state = on ? "Online" : standby ? "Standby" : "Offline";
        Color sc = on ? Color{40, 210, 40} : standby ? Color{230, 160, 30} : Color{230, 50, 50};
        ui.text(state, mx, y + 290, 28, sc, Weight::Regular, Align::Center);
    }

    footer_hints(ui, {{"OK", h.focus == 0 ? "Sign out" : h.focus < 0 ? "Settings" : "Stream"}, {"BACK", "Exit"}});

    if (h.confirm_sign_out) {
        ui.fill(0, 0, 1920, 1080, {0, 0, 0, 190});
        constexpr int dw = 900, dh = 400, dx = (1920 - dw) / 2, dy = (1080 - dh) / 2;
        ui.rounded(dx, dy, dw, dh, 24, kPanel);
        ui.text("Sign out?", 960, dy + 50, 56, kText, Weight::Regular, Align::Center);
        ui.text("This removes your sign-in from this TV.", 960, dy + 140, 34, kDim, Weight::Light, Align::Center);
        button(ui, "Sign out", dx + 90, dy + 250, 340, 84, h.dialog_focus == 0);
        button(ui, "Cancel", dx + dw - 90 - 340, dy + 250, 340, 84, h.dialog_focus == 1);
    }
}

void settings(Ui &ui, const std::vector<SettingRow> &rows, int focus) {
    ui.clear(kBackground);
    header(ui);
    ui.text("Settings", kMargin, 190, 68, kText);
    constexpr int w = 1920 - 2 * kMargin, h = 150;
    for (size_t i = 0; i < rows.size(); i++) {
        int y = 330 + static_cast<int>(i) * (h + 30);
        bool f = static_cast<int>(i) == focus;
        if (f) ui.focus_ring(kMargin, y, w, h, 18, 5, kWhite);
        ui.rounded(kMargin, y, w, h, 18, f ? kPanelHi : kPanel);
        ui.text(rows[i].label, kMargin + 40, y + 26, 40, kText);
        ui.text(rows[i].help, kMargin + 40, y + 86, 28, kDim, Weight::Light);
        // value with arrows: <  value  >
        int vx = kMargin + w - 40;
        Color arrow = f ? kText : Color{90, 90, 90};
        vx -= ui.text("\xE2\x80\xBA", vx, y + 38, 52, arrow, Weight::Regular, Align::Right) + 24;
        vx -= ui.text(rows[i].value, vx, y + 44, 40, kText, Weight::Bold, Align::Right) + 24;
        ui.text("\xE2\x80\xB9", vx, y + 38, 52, arrow, Weight::Regular, Align::Right);
    }
    footer_hints(ui, {{"\xE2\x80\xB9 \xE2\x80\xBA", "Change"}, {"BACK", "Save"}});
}

void idle_warning(Ui &ui, int seconds) {
    ui.clear({0, 0, 0, 0});
    constexpr int w = 1000, h = 130, x = (1920 - w) / 2, y = 60;
    ui.rounded(x, y, w, h, 24, {28, 28, 28, 235});
    ui.text("Still there?", 960, y + 18, 40, kText, Weight::Bold, Align::Center);
    char line[96];
    snprintf(line, sizeof line, "Your Xbox will end the stream in %d:%02d. Press any button to stay.", seconds / 60,
             seconds % 60);
    ui.text(line, 960, y + 76, 30, kDim, Weight::Light, Align::Center);
}

void stream_menu(Ui &ui, int focus) {
    ui.clear({0, 0, 0, 0});
    ui.fill(0, 0, 1920, 1080, {0, 0, 0, 150});
    constexpr int w = 640, h = 520, x = (1920 - w) / 2, y = (1080 - h) / 2;
    ui.rounded(x, y, w, h, 24, {28, 28, 28, 240});
    if (g_logo) ui.image(g_logo, x + 40, y + 34, 64, 64);
    ui.text("xbStreamTV", x + (g_logo ? 118 : 40), y + 42, 40, kText, Weight::Bold);
    const char *items[] = {"Resume", "Disconnect", "Quit app"};
    for (int i = 0; i < 3; i++) button(ui, items[i], x + 60, y + 140 + i * 110, w - 120, 84, focus == i);
    footer_hints(ui, {{"OK", "Select"}, {"BACK", "Resume"}});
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
    // Long messages (raw errors) are cut into lines of ~90 characters at spaces; '\n' starts a new
    // line and a blank line adds a small gap.
    std::string rest = message;
    int y = 600;
    for (int line = 0; line < 5 && !rest.empty() && y < 900;) {
        if (rest[0] == '\n') {
            rest.erase(0, 1);
            y += 20;
            continue;
        }
        size_t limit = std::min<size_t>({90, rest.size(), rest.find('\n')});
        size_t cut = limit;
        if (limit == 90 && rest.size() > 90 && rest[90] != ' ' && rest[90] != '\n') {
            cut = rest.rfind(' ', 90);
            if (cut == std::string::npos || cut == 0) cut = 90;
        }
        ui.text(rest.substr(0, cut), 960, y, 34, kDim, Weight::Light, Align::Center);
        rest.erase(0, cut);
        if (!rest.empty() && rest[0] == '\n') rest.erase(0, 1);  // the break that ended this line
        while (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
        y += 48;
        line++;
    }
    ui.text(hint, 960, 984, 32, kDim, Weight::Regular, Align::Center);
}

}  // namespace xs::screens
