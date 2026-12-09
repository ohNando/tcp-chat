/* The settings panel, laid out like Web/src/components/SettingsPanel.jsx:
 * a 380 px panel sliding over the right edge with a dimmed backdrop.
 * C++ only because ImGui is; written like C. */
#ifndef SETTINGS_UI_H
#define SETTINGS_UI_H

#include "imgui.h"
#include "settings.h"
#include "theme.h"
#include "wallpaper.h"

/* Panel state shared with the app; all zero when closed. */
struct SettingsUi {
    bool open;
    bool pick_image;   /* set by the panel: the user asked for a file dialog */
    bool picking;      /* set by the app while the dialog is open */
    bool no_dialog;    /* no zenity/kdialog: offer a path field instead */
    char path[SETTINGS_PATH_MAX];
    bool sign_out;     /* set by the panel: the user signed out */
};

/* Draws the panel while ui->open is true. Returns true when a setting
 * changed (the caller re-applies the look and saves). The Connection
 * section shows `account` (signed in as, with "Sign out") and `server_fp`
 * when they are not "". */
bool draw_settings_panel(struct SettingsUi* ui, struct Settings* s, const struct Palette* p, struct Wallpaper* wr,
                         const char* account, const char* server_fp);

#endif
