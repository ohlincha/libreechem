#include "app/theme.h"
#include "app/plot.h"
#include <QStyleFactory>
#include <QAction>
#include <QActionGroup>
#include <QMenu>
#include <QMenuBar>
#include <QSettings>
#include <QWidget>
#include <QStyleHints>
#include <QGuiApplication>

#include <QApplication>
#include <QFile>
#include <QFontDatabase>
#include <QPalette>

static Theme g_theme = Theme::dark();
static QString g_uiFamily, g_monoFamily;

Theme Theme::dark() {
    Theme t;
    t.name = "dark";
    t.bg = QColor("#0E1013");
    t.panel = QColor("#13161A");
    t.panel2 = QColor("#171A1F");
    t.border = QColor("#23272E");
    t.border2 = QColor("#2A2F37");
    t.text = QColor("#E9ECEF");
    t.muted = QColor("#9AA3AD");
    t.faint = QColor("#5B636E");
    t.accent = QColor("#3D8BFF");
    t.accentHover = QColor("#6FA8FF");
    t.onAccent = QColor("#06101F");
    t.green = QColor("#4CC38A");
    t.second = QColor("#F2A33A");
    t.adminAccent = QColor("#B48CFF");
    t.warn = QColor("#E8C547");
    t.bad = QColor("#E5534B");
    return t;
}

Theme Theme::light() {
    Theme t;
    t.name = "light";
    t.bg = QColor("#F6F7F9");
    t.panel = QColor("#FFFFFF");
    t.panel2 = QColor("#F0F2F5");
    t.border = QColor("#E1E4E8");
    t.border2 = QColor("#D0D5DB");
    t.text = QColor("#15181C");
    t.muted = QColor("#5D6670");
    t.faint = QColor("#A9B0B8");
    t.accent = QColor("#1F64D6");
    t.accentHover = QColor("#174FAE");
    t.onAccent = QColor("#FFFFFF");
    t.green = QColor("#2E9E6A");
    t.second = QColor("#C97A12");
    t.adminAccent = QColor("#7A3FD0");
    t.warn = QColor("#C99A06");
    t.bad = QColor("#CF3A32");
    return t;
}

const Theme& Theme::current() { return g_theme; }

QColor Theme::series(int i) const {
    const QColor more[] = {accent, second, green, QColor("#E070C0"), QColor("#B7A3FF"), QColor("#E5D65B")};
    return more[i % 6];
}

static QString rgba(const QColor& c, double a) {
    return QStringLiteral("rgba(%1,%2,%3,%4)").arg(c.red()).arg(c.green()).arg(c.blue()).arg(int(a * 255));
}

QString Theme::qss() const {
    QFile f(":/theme.qss");
    if (!f.open(QIODevice::ReadOnly)) return {};
    QString s = QString::fromUtf8(f.readAll());
    const QList<QPair<QString, QString>> tokens = {
        {"bg", bg.name()}, {"panel", panel.name()}, {"panel2", panel2.name()}, {"border", border.name()},
        {"border2", border2.name()}, {"text", text.name()}, {"muted", muted.name()}, {"faint", faint.name()},
        {"accent", accent.name()}, {"accentHover", accentHover.name()}, {"onAccent", onAccent.name()},
        {"green", green.name()}, {"second", second.name()}, {"accentSoft", rgba(accent, 0.13)},
        {"accentFaint", rgba(accent, 0.07)}, {"segText", name == "dark" ? QStringLiteral("#FFFFFF") : text.name()}, {"greenSoft", rgba(green, 0.13)},
        {"adminAccent", adminAccent.name()}, {"adminSoft", rgba(adminAccent, 0.14)}, {"warn", warn.name()},
        {"ui", g_uiFamily.isEmpty() ? QStringLiteral("sans-serif") : g_uiFamily},
        {"mono", g_monoFamily.isEmpty() ? QStringLiteral("monospace") : g_monoFamily}};
    for (const auto& t : tokens) s.replace("{{" + t.first + "}}", t.second);
    return s;
}

QFont Theme::ui(int px, int weight) {
    QFont f = g_uiFamily.isEmpty() ? QFontDatabase::systemFont(QFontDatabase::GeneralFont) : QFont(g_uiFamily);
    f.setPixelSize(px);
    f.setWeight(QFont::Weight(weight));
    return f;
}

QFont Theme::mono(int px, int weight) {
    QFont f = g_monoFamily.isEmpty() ? QFontDatabase::systemFont(QFontDatabase::FixedFont) : QFont(g_monoFamily);
    f.setPixelSize(px);
    f.setWeight(QFont::Weight(weight));
    return f;
}

QString Theme::resolve(const QString& name) {
    if (name == "light" || name == "dark") return name;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    return QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Light ? "light" : "dark";
#else
    return QApplication::palette().color(QPalette::Window).lightness() > 128 ? "light" : "dark";
#endif
}

void Theme::apply(QApplication* app, const QString& name0) {
    // one look on every system: Windows 11's own style ignores parts of the stylesheet (selected rows, grid lines, scroll bars)
    static bool styled = false;
    if (!styled) app->setStyle(QStyleFactory::create(QStringLiteral("Fusion"))), styled = true;
    const QString name = resolve(name0);
    g_theme = name == "light" ? light() : dark();
    // bundled fonts (SIL OFL); if they can't be loaded the system fonts are used
    static bool fontsLoaded = false;
    for (const char* f : {"Inter-Regular", "Inter-Medium", "Inter-SemiBold", "Inter-Bold"}) {
        if (fontsLoaded) break;
        const int id = QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/%1.ttf").arg(f));
        if (id >= 0 && g_uiFamily.isEmpty()) g_uiFamily = QFontDatabase::applicationFontFamilies(id).value(0);
    }
    for (const char* f : {"JetBrainsMono-Regular", "JetBrainsMono-SemiBold"}) {
        if (fontsLoaded) break;
        const int id = QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/%1.ttf").arg(f));
        if (id >= 0 && g_monoFamily.isEmpty()) g_monoFamily = QFontDatabase::applicationFontFamilies(id).value(0);
    }
    fontsLoaded = true;
    app->setFont(ui(14));
    const Theme& t = g_theme;
    QPalette p;
    p.setColor(QPalette::Window, t.bg);
    p.setColor(QPalette::WindowText, t.text);
    p.setColor(QPalette::Base, t.panel2);
    p.setColor(QPalette::AlternateBase, t.panel);
    p.setColor(QPalette::Text, t.text);
    p.setColor(QPalette::Button, t.panel2);
    p.setColor(QPalette::ButtonText, t.text);
    p.setColor(QPalette::Highlight, t.accent);
    p.setColor(QPalette::HighlightedText, t.onAccent);
    p.setColor(QPalette::ToolTipBase, t.panel2);
    p.setColor(QPalette::ToolTipText, t.text);
    p.setColor(QPalette::PlaceholderText, t.faint);
    p.setColor(QPalette::Mid, t.border);
    p.setColor(QPalette::Link, t.accent);
    p.setColor(QPalette::Disabled, QPalette::Text, t.faint);
    p.setColor(QPalette::Disabled, QPalette::ButtonText, t.faint);
    p.setColor(QPalette::Disabled, QPalette::WindowText, t.faint);
    app->setPalette(p);
    app->setStyleSheet(t.qss());
}

QString Theme::saved(const char *envVar) {
    const QString env = qEnvironmentVariable(envVar);
    if (!env.isEmpty()) return env;
    return QSettings().value(QStringLiteral("gui/theme"), QStringLiteral("dark")).toString();
}

void Theme::addAppearanceMenu(QMenuBar *bar, QWidget *window) {
    QMenu *settings = bar->addMenu(QStringLiteral("&Settings"));
    QMenu *look = settings->addMenu(QStringLiteral("&Appearance"));
    auto *group = new QActionGroup(look);
    const QString cur = QSettings().value(QStringLiteral("gui/theme"), QStringLiteral("dark")).toString();
    const std::pair<const char *, const char *> items[] = {
        {"light", "&Light"}, {"dark", "&Dark"}, {"system", "Follow the &desktop"}};
    for (const auto &[id, text] : items) {
        QAction *a = look->addAction(QString::fromLatin1(text));
        a->setCheckable(true);
        a->setChecked(cur == QLatin1String(id));
        group->addAction(a);
        const QString name = QString::fromLatin1(id);
        QObject::connect(a, &QAction::triggered, window, [window, name] {
            QSettings().setValue(QStringLiteral("gui/theme"), name);
            Theme::apply(qobject_cast<QApplication *>(QCoreApplication::instance()), name);
            for (QWidget *w : QApplication::allWidgets()) w->update();
            window->update();
        });
    }
    // every plot: a marker at each measured point (on top of the line)
    QAction *pts = settings->addAction(QStringLiteral("Show measured &points"));
    pts->setCheckable(true);
    pts->setChecked(Plot::showPoints());
    QObject::connect(pts, &QAction::toggled, window, [](bool on) { Plot::setShowPoints(on); });
}
