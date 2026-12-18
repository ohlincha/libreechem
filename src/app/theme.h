#pragma once
// Colours, fonts and the stylesheet. Dark graphite is the default; a light theme uses the same tokens
// (resources/theme.qss has {{token}} placeholders), so the painters (plots) and the stylesheet always agree.
#include <QColor>
#include <QFont>
#include <QString>

class QApplication;
class QMenuBar;
class QWidget;

struct Theme {
    QString name = "dark";
    QColor bg, panel, panel2, border, border2, text, muted, faint, accent, accentHover, onAccent, green, second,   // second: the second series (amber)
        adminAccent,   // admin-only controls (violet: blue is the accent, red is for faults)
        warn, bad;     // the bench's health: yellow (warning), red (fault)
    QColor series(int i) const;   // one colour per series: blue (the accent), amber, green, then more
    QString qss() const;

    static Theme dark();
    static Theme light();
    static const Theme& current();
    // Loads the bundled fonts (Inter, JetBrains Mono; system fonts if that fails), sets the stylesheet and palette.
    // name: "dark", "light" or "system" (follow the desktop). Can be called again to switch while running.
    static void apply(QApplication* app, const QString& name = "dark");
    static QString resolve(const QString& name);   // "system" -> "dark" or "light"
    static QFont ui(int px, int weight = QFont::Normal);   // Inter (or the system UI font)
    static QFont mono(int px, int weight = QFont::Normal); // JetBrains Mono (or the system fixed font)
    // the theme chosen in Settings ▸ Appearance (QSettings gui/theme; an environment variable overrides it)
    static QString saved(const char *envVar);
    // Settings ▸ Appearance: Light, Dark, Follow the desktop; switches at once, remembered between starts
    static void addAppearanceMenu(QMenuBar *bar, QWidget *window);
};
