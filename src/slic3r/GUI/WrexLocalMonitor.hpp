#pragma once

class wxWindow;

namespace Slic3r::GUI {
// Explicit Windows-only developer entry point; never launched at startup.
void show_wrex_local_monitor(wxWindow* parent);
void show_wrex_profile_review(wxWindow* parent);
}
