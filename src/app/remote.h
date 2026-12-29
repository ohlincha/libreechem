#pragma once
// Remote driving: a program's window driven from outside (a Claude session on the same computer) while the user
// watches. Always on: the window listens from the start (main.cpp; not for screenshots). The program
// listens on a local socket (Unix socket in a folder of the user's own / Windows named pipe; remotename.h), one window
// per user (a lock); one JSON
// object per line each way, answered in order:
//   → {"cmd":"list"}                          ← {"ok":true,"window":"LibreEchem","controls":[{"type":"button",...},...]}
//   → {"cmd":"set","label":"Scan rate","value":"50"}            ← {"ok":true}
//   → {"cmd":"click","text":"Connect"}                          ← {"ok":true}
//   → {"cmd":"click","text":"Add step","item":"Impedance spectrum"}   a button with a menu
//   → {"cmd":"set","name":"stepList","value":2}                      a list: the text, or the place from 1
//   → {"cmd":"set","name":"table1","row":1,"column":2,"value":"25"}   a table's cell ("list" says which may be changed)
// Commands: status, list, texts (every label's text), click, set, menu, open, screenshot, plus the program's own (commandHook). A control is
// named by "name" (its objectName), "text" (a button's or tab's text) or "label" (the text of the label in front
// of a field). Everything goes through the window's own controls, so the user sees each step happen and every check
// and question of the program applies; clicks run after the answer, so a dialog they open never blocks the socket
// (list then shows the dialog's controls). While a client is connected or has sent a command in the last 30 s, the
// header shows "CLAUDE IS DRIVING" with Take over, which cuts off that client and gives open dialogs to the person;
// the window goes on listening, and what the old session asked for and has not happened yet does not happen.
// tools/libreremote.py is a client; libreechem-cli names every control ("cmd":"do", windowcommands.h).
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>

#include <functional>
#include <memory>
#include <optional>

class QLocalServer;
class QLockFile;
class QLocalSocket;
class QMainWindow;
class QLabel;
class QFrame;
class QTimer;
class QAction;
class QWidget;
class WindowCommands;

class RemoteControl : public QObject {
    Q_OBJECT
public:
    RemoteControl(QMainWindow *window, const QString &program);
    ~RemoteControl() override;
    // the header badge (hidden until driven): add it to the header's layout
    QWidget *badge(QWidget *parent);
    // from the start; false (and why) if another window of this user listens (it keeps listening: one lock per user)
    bool listen(QString *error = nullptr);
    bool listening() const;
    void endSession();                        // Take over: the connected client is cut off, the window still listens
    QString socketName() const;

    WindowCommands *commands() const { return commands_; }   // every control by name
    QJsonObject handle(const QJsonObject &req, QWidget *target = nullptr);   // target: the control meant, instead of a search
    QWidget *activeWindow() const;
    QJsonObject describe(QWidget *w) const;            // a control as "list" gives it
    static class QLabel *labelFor(QWidget *field);

    std::function<QJsonObject()> stateHook;                                         // extra fields for status
    std::function<bool(const QStringList &)> openHook;                              // open files as File ▸ Open
    std::function<std::optional<QJsonObject>(const QJsonObject &)> commandHook;    // the program's own commands

private:
    void dialogBadge(bool driving);
    QWidget *find(const QJsonObject &req, QString *error) const;
    void flash(QWidget *w);
    void touch();
    void updateBadge();

    QMainWindow *window_;
    QString program_;
    QLocalServer *server_ = nullptr;
    std::unique_ptr<QLockFile> lock_;   // held while listening: the one window of this user that takes commands
    WindowCommands *commands_ = nullptr;
    QPointer<QWidget> dialogBadge_;   // Take over beside a dialog that blocks the window's header
    QSet<QLocalSocket *> clients_;
    QPointer<QWidget> badge_;
    QPointer<QFrame> flash_;
    QTimer *idle_ = nullptr;
    qint64 lastCommand_ = 0;
};
