#pragma once
// Driving the window from outside: librecycler-cli COMMAND [arguments], for people, scripts and AI agents. The program only listens:
// no command sends anything to a cycler. The window has a local socket (same user, same computer) named librecycler-<user>, or
// $LIBRECYCLER_REMOTE. One JSON object per line:
//   {"cmd":"channel","args":["37-1-8"],"cwd":"/data"}  ->  {"ok":true,...}   or {"ok":false,"error":"...","choices":["..."]}
// commands() is the one list of actions. Every button, menu entry, box and table names its commands (property "commands", "|" between
// them); uncovered() lists the controls without one, and the window test fails when there are any.
#include <QJsonObject>
#include <QLockFile>
#include <QObject>
#include <QStringList>
#include <QVector>

#include <functional>
#include <memory>

class CyclerWindow;
class QLocalServer;
class QLocalSocket;
class RunView;

class CyclerRemote : public QObject {
    Q_OBJECT
public:
    explicit CyclerRemote(CyclerWindow *w);
    struct Command { QString name, args, help, example; std::function<QJsonObject(QStringList)> run; };
    const QVector<Command> &commands() const { return commands_; }
    bool listen(QString *why);   // false: another window has the socket
    QJsonObject handle(const QJsonObject &request);
    QStringList uncovered();

private:
    void add(const char *name, const char *args, const char *help, const char *example, std::function<QJsonObject(QStringList)> run);
    void addRun();
    void addSources();
    void bind();   // names the commands of every control
    void read(QLocalSocket *s);
    QString path(const QString &p) const;
    QStringList pages() const;
    RunView *run() const;   // the test shown; null on the overview
    QJsonObject state() const;
    QJsonObject channels() const;
    QJsonObject write(QStringList args, const QString &command);
    QJsonObject busy() const;   // empty: nothing runs
    CyclerWindow *w_;
    QVector<Command> commands_;
    QString cwd_;
    std::unique_ptr<QLockFile> lock_;
    QLocalServer *server_ = nullptr;
};
