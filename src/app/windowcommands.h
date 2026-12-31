#pragma once
// Everything the window can do, by name: libreechem-cli --remote PAGE.CONTROL [VALUE].
// A control's name is its property "command", set at the control (nameCommand) or once from its label, text or object name;
// it stays when the caption changes. The page is the property "commandPage" of the nearest parent that has one, or the
// dialog's title. General commands (state, page, answer, stop, ...) come on top. RemoteControl carries the commands and
// does the setting and clicking, through the window's own controls: every limit and question of the program applies.
//
// A real instrument: remote control is shown while it is used, and a person ends the session with Take over (remote.h). In
// addition, a dialog that a person opened is only finished by a person; from outside it can be read, stopped or closed.
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <QTimer>

#include <functional>

class QAction;
class QDialog;
class QMainWindow;
class QWidget;
class RemoteControl;

inline void nameCommand(QObject *o, const char *name) { o->setProperty("command", QString::fromLatin1(name)); }
inline void namePage(QObject *o, const QString &page) { o->setProperty("commandPage", page); }

class WindowCommands : public QObject {
    Q_OBJECT
public:
    using Reply = std::function<void(const QJsonObject &)>;
    WindowCommands(QMainWindow *window, RemoteControl *remote);

    void run(const QJsonObject &request, const Reply &reply);   // {"name", "args", "cwd"}; replies once, perhaps later
    QStringList names();
    static QStringList generalNames();          // the commands of every window (state, open, quit, ...)
    QStringList unclear();                      // controls without a clear name of their own
    void noteStop() { ++stops_; }           // Stop pressed in the window
    int stops() const { return stops_; }   // counted: a click asked for before a stop is not carried out after it
    // Take over begins a new session: what the old one asked for and has not happened yet does not happen
    void newSession() { ++session_; }
    int session() const { return session_; }
    template <class F> void later(QObject *context, F f, int ms = 0) {   // an action after the answer, in this session only
        QTimer::singleShot(ms, context, [this, s = session_, f] {
            if (s == session_) f();
        });
    }
    void acting() { person_ = false, acted_ = true; }   // a command from outside does something now
    void forget();                              // remote control on or off: open dialogs belong to the person
    QString refusal(QWidget *w) const;          // why a control may not be used from outside now
    static QString slug(QString s);

    std::function<bool()> real;                 // a real instrument is connected
    std::function<void()> stop;                 // the run and a calibration: stopped, cell off
    std::function<QString()> cell;              // after stop: empty while still stopping, then "off", ...
    std::function<QString(bool)> simulator;     // the instrument menu: Simulator on or off; the reason when refused
    std::function<QString()> busy;              // why the instrument cannot change, connect or disconnect now; empty when it can
    std::function<QStringList()> pages;
    std::function<bool(const QString &)> goTo;
    std::function<void(QWidget *)> show;        // the page a control is on, to the front

protected:
    bool eventFilter(QObject *o, QEvent *e) override;

private:
    struct Entry { QString name; QObject *object; };
    QList<Entry> bind();
    QJsonObject describe(const Entry &e) const;
    QJsonObject question() const;
    QJsonObject answer(const QString &text, const QString &cwd);
    QJsonObject state() const;
    QJsonObject use(const Entry &e, const QStringList &args);

    QMainWindow *window_;
    RemoteControl *remote_;
    bool person_ = true, acted_ = false;
    int stops_ = 0;
    int session_ = 0;
};
