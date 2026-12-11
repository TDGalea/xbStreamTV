// Full-screen layouts (1920x1080) drawn with ui::Ui. Pure drawing: no app state lives here.
#pragma once

#include <string>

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

// Progress screen: spinner, title and detail line (e.g. "Connecting to <console>").
void busy(ui::Ui &ui, const std::string &title, const std::string &detail, double t);

// Error with a hint line for what the buttons do.
void error(ui::Ui &ui, const std::string &title, const std::string &message, const std::string &hint);

}  // namespace xs::screens
