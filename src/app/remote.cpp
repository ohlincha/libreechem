#include "app/remote.h"
#include "app/remotename.h"
#include "app/windowcommands.h"

#include "app/instrumentmenu.h"
#include "app/plot.h"
#include "app/sispinbox.h"

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QTableWidget>
#include <QTextDocumentFragment>
#include <QLocalServer>
#include <QLockFile>
#include <QLocalSocket>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSpinBox>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTextEdit>
#include <QTimer>

#include <cstdio>
#include <utility>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {
constexpr qint64 kDrivingMs = 30000;   // the badge stays this long after the last command

// "&Open…:" → "open": what a person reads, for matching
QString plain(QString s) {
    s.remove(QLatin1Char('&'));
    s.remove(QChar(0x2026));
    s.remove(QStringLiteral("..."));
    s = s.trimmed();
    while (s.endsWith(QLatin1Char(':'))) s.chop(1);
    s = s.simplified().toLower();
    // a numbered step ("1  Set up") answers to its name alone
    static const QRegularExpression step(QStringLiteral("^\\d+\\s+(?=\\D)"));
    s.remove(step);
    return s;
}

// a tick box that is really there: Qt marks every new cell as checkable, also those without a box
bool mayTick(const QTableWidgetItem *it) {
    return (it->flags() & Qt::ItemIsEnabled) && (it->flags() & Qt::ItemIsUserCheckable) && it->data(Qt::CheckStateRole).isValid();
}
bool mayType(const QTableWidget *t, const QTableWidgetItem *it) {
    return (it->flags() & Qt::ItemIsEnabled) && (it->flags() & Qt::ItemIsEditable) && t->editTriggers() != QAbstractItemView::NoEditTriggers;
}
bool mayEdit(const QTableWidget *t, const QTableWidgetItem *it) { return mayTick(it) || mayType(t, it); }
// a list's item as read on the screen: its text, or that of the labels it is made of
QString itemText(const QListWidget *l, int k) {
    if (!l->item(k)->text().isEmpty()) return l->item(k)->text();
    QStringList t;
    if (const QWidget *w = l->itemWidget(l->item(k))) {
        QList<const QLabel *> labels;
        if (const auto *one = qobject_cast<const QLabel *>(w)) labels << one;
        for (const QLabel *x : w->findChildren<QLabel *>()) labels << x;
        for (const QLabel *x : labels) t << (x->textFormat() == Qt::RichText ? QTextDocumentFragment::fromHtml(x->text()).toPlainText() : x->text()).simplified();
    }
    return t.join(QLatin1Char(' '));
}
QString kind(const QWidget *w) {
    if (qobject_cast<const QCheckBox *>(w)) return QStringLiteral("check");
    if (qobject_cast<const QRadioButton *>(w)) return QStringLiteral("radio");
    if (qobject_cast<const QAbstractButton *>(w)) return QStringLiteral("button");
    if (qobject_cast<const QComboBox *>(w)) return QStringLiteral("choice");
    if (qobject_cast<const QAbstractSpinBox *>(w)) return QStringLiteral("number");
    if (qobject_cast<const QLineEdit *>(w)) return QStringLiteral("text");
    if (qobject_cast<const QPlainTextEdit *>(w) || qobject_cast<const QTextEdit *>(w)) return QStringLiteral("textarea");
    if (qobject_cast<const QTabBar *>(w)) return QStringLiteral("tabs");
    if (qobject_cast<const QListWidget *>(w)) return QStringLiteral("list");
    if (qobject_cast<const QTableWidget *>(w)) return QStringLiteral("table");
    return {};
}

QString valueOf(const QWidget *w) {
    if (auto *c = qobject_cast<const QComboBox *>(w)) return c->currentText();
    if (auto *s = qobject_cast<const QAbstractSpinBox *>(w)) return s->text();
    if (auto *e = qobject_cast<const QLineEdit *>(w)) return e->text();
    if (auto *p = qobject_cast<const QPlainTextEdit *>(w)) return p->toPlainText();
    if (auto *t = qobject_cast<const QTextEdit *>(w)) return t->toPlainText();
    if (auto *b = qobject_cast<const QTabBar *>(w)) return b->tabText(b->currentIndex());
    if (auto *l = qobject_cast<const QListWidget *>(w)) return l->currentItem() ? itemText(l, l->currentRow()) : QString();
    return {};
}

// the label in front of a field: its buddy, or the label beside it in a form or grid
QLabel *labelOf(QWidget *field) {
    QWidget *parent = field->parentWidget();
    if (!parent) return nullptr;
    for (QLabel *l : parent->findChildren<QLabel *>(Qt::FindDirectChildrenOnly))
        if (l->buddy() == field) return l;
    for (QLayout *lay : parent->findChildren<QLayout *>()) {
        if (auto *f = qobject_cast<QFormLayout *>(lay)) {
            int row = -1;
            QFormLayout::ItemRole role;
            f->getWidgetPosition(field, &row, &role);
            if (row >= 0 && role == QFormLayout::FieldRole)
                if (QLayoutItem *it = f->itemAt(row, QFormLayout::LabelRole))
                    if (auto *l = qobject_cast<QLabel *>(it->widget())) return l;
        }
        if (auto *g = qobject_cast<QGridLayout *>(lay)) {
            const int idx = g->indexOf(field);
            if (idx < 0) continue;
            int r, c, rs, cs;
            g->getItemPosition(idx, &r, &c, &rs, &cs);
            for (int k = c - 1; k >= 0; --k)
                if (QLayoutItem *it = g->itemAtPosition(r, k))
                    if (auto *l = qobject_cast<QLabel *>(it->widget())) return l;
        }
        if (auto *b = qobject_cast<QBoxLayout *>(lay)) {   // "Label  [field]" in a row
            // only the item right before it, a plain label (not a badge or the program's name)
            const int idx = b->indexOf(field);
            QWidget *x = idx > 0 && b->itemAt(idx - 1) ? b->itemAt(idx - 1)->widget() : nullptr;
            if (auto *l = qobject_cast<QLabel *>(x); l && l->objectName().isEmpty() && !l->property("role").isValid() &&
                                                       l->pixmap().isNull()) return l;
        }
    }
    return nullptr;
}

QString textOf(const QWidget *w) {
    if (auto *b = qobject_cast<const QAbstractButton *>(w)) return b->text().isEmpty() ? b->toolTip() : b->text();
    if (auto *c = qobject_cast<const QComboBox *>(w)) return c->currentText();   // a choice answers to what it shows
    return {};
}

QAction *findAction(QMenuBar *bar, const QStringList &path) {
    if (!bar || path.isEmpty()) return nullptr;
    QList<QAction *> actions = bar->actions();
    for (int k = 0; k < path.size(); ++k) {
        QAction *hit = nullptr;
        for (QAction *a : actions)
            if (!a->isSeparator() && plain(a->text()) == plain(path[k])) hit = a;
        if (!hit) return nullptr;
        if (k == path.size() - 1) return hit;
        if (!hit->menu()) return nullptr;
        actions = hit->menu()->actions();
    }
    return nullptr;
}

QJsonArray menuTree(const QList<QAction *> &actions) {
    QJsonArray out;
    for (QAction *a : actions) {
        if (a->isSeparator() || !a->isVisible()) continue;
        QJsonObject o{{QStringLiteral("text"), QString(a->text()).remove(QLatin1Char('&'))}};
        if (!a->isEnabled()) o[QStringLiteral("enabled")] = false;
        if (a->isCheckable()) o[QStringLiteral("checked")] = a->isChecked();
        if (a->menu()) o[QStringLiteral("items")] = menuTree(a->menu()->actions());
        out << o;
    }
    return out;
}

QJsonObject fail(const QString &e) { return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), e}}; }
QJsonObject ok() { return {{QStringLiteral("ok"), true}}; }
}  // namespace

RemoteControl::RemoteControl(QMainWindow *window, const QString &program)
    : QObject(window), window_(window), program_(program) {
    commands_ = new WindowCommands(window, this);
    idle_ = new QTimer(this);
    idle_->setInterval(2000);
    connect(idle_, &QTimer::timeout, this, &RemoteControl::updateBadge);
}

RemoteControl::~RemoteControl() {
    if (server_) server_->close();   // the socket goes before the lock is let go
}

QString RemoteControl::socketName() const {
    return remoteSocketName(program_);
}

bool RemoteControl::listening() const { return server_ && server_->isListening(); }

// Take over: the client connected now is cut off, what it asked for and has not happened yet does not happen, open
// dialogs become the person's; the window goes on listening
void RemoteControl::endSession() {
    commands_->newSession();
    const QSet<QLocalSocket *> old = std::exchange(clients_, {});   // (a disconnect may come back here while we go through them)
    for (QLocalSocket *s : old) {
        s->disconnect(this);   // no more commands from it
        s->abort();
        s->deleteLater();
    }
    lastCommand_ = 0;
    commands_->forget();
    updateBadge();
    if (window_->statusBar()) window_->statusBar()->showMessage(QStringLiteral("Remote session ended."), 5000);
}

bool RemoteControl::listen(QString *error) {
    if (listening()) return true;
    QString why;
    auto refuse = [&](const QString &e) {
        if (error) *error = e;
        lock_.reset();
        updateBadge();
        return false;
    };
    const QString name = remoteSocketName(program_, &why, true);
    if (name.isEmpty()) return refuse(why);
    const QString another = QStringLiteral("another %1 window has remote control").arg(program_);
    // one window per user: the lock first, before anything at the socket is touched
    if (!lock_) {
        auto lock = std::make_unique<QLockFile>(remoteLockPath(name));
        // stale only when its program is gone. Not covered (Qt's QLockFile): two windows started in the same moment
        // right after a crash may both take over the stale lock; the probe of the name below then refuses the later one
        // once the first listens.
        lock->setStaleLockTime(0);
        if (!lock->tryLock(0))
            return refuse(lock->error() == QLockFile::LockFailedError ? another : QStringLiteral("cannot lock %1").arg(remoteLockPath(name)));
        lock_ = std::move(lock);
    }
    if (!server_) {
        server_ = new QLocalServer(this);
#ifdef Q_OS_WIN
        server_->setSocketOptions(QLocalServer::UserAccessOption);   // the pipe: this user only
#else
        // the socket's folder is this user's alone (remotename.h); no options: Qt would put a new socket over an old one
        server_->setSocketOptions(QLocalServer::NoOptions);
#endif
        connect(server_, &QLocalServer::newConnection, this, [this] {
            while (QLocalSocket *s = server_->nextPendingConnection()) {
                clients_.insert(s);
                touch();
                connect(s, &QLocalSocket::disconnected, this, [this, s] {
                    clients_.remove(s);
                    s->deleteLater();
                    updateBadge();
                });
                connect(s, &QLocalSocket::readyRead, this, [this, s] {
                    while (s->canReadLine()) {
                        const QByteArray line = s->readLine().trimmed();
                        if (line.isEmpty()) continue;
                        QJsonParseError pe;
                        const QJsonObject req = QJsonDocument::fromJson(line, &pe).object();
                        touch();
                        if (pe.error == QJsonParseError::NoError && req.value(QStringLiteral("cmd")).toString() == QLatin1String("do")) {
                            commands_->run(req, [this, p = QPointer<QLocalSocket>(s)](const QJsonObject &o) {
                                if (!p || !clients_.contains(p.data())) return;
                                p->write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n');
                                p->flush();
                            });
                            if (!clients_.contains(s)) return;
                            continue;
                        }
                        const QJsonObject ans = pe.error == QJsonParseError::NoError
                                                    ? handle(req)
                                                    : fail(QStringLiteral("not JSON: ") + pe.errorString());
                        if (!clients_.contains(s)) return;   // Take over during the command
                        s->write(QJsonDocument(ans).toJson(QJsonDocument::Compact) + '\n');
                        s->flush();
                    }
                });
            }
        });
    }
#ifdef Q_OS_UNIX
    // something at the socket's place while we hold the lock: removed only when it is our own socket and nobody answers
    // (left by a crash); a live one (an older version without the lock) or anything else stays, and we refuse
    const QByteArray path = QFile::encodeName(name);
    struct stat st;
    if (::lstat(path.constData(), &st) == 0) {
        if (!S_ISSOCK(st.st_mode) || st.st_uid != ::getuid()) return refuse(QStringLiteral("%1 is in the way").arg(name));
        QLocalSocket probe;
        probe.connectToServer(name);
        if (probe.waitForConnected(1000)) return refuse(another);
        if (probe.error() != QLocalSocket::ConnectionRefusedError) return refuse(QStringLiteral("%1: %2").arg(name, probe.errorString()));
        QLocalServer::removeServer(name);
    }
#else
    // whoever answers at the name already (an older version without the lock, another TEMP folder): we refuse.
    // Windows lets a second listener share a pipe name, so this is the check there.
    {
        QLocalSocket probe;
        probe.connectToServer(name);
        if (probe.waitForConnected(300)) return refuse(another);
        // busy or refused: something is there all the same
        if (probe.error() != QLocalSocket::ServerNotFoundError) return refuse(QStringLiteral("%1: %2").arg(name, probe.errorString()));
    }
#endif
    if (!server_->listen(name)) return refuse(server_->errorString());
    idle_->start();
    updateBadge();
    return true;
}

QWidget *RemoteControl::badge(QWidget *parent) {
    auto *b = new QFrame(parent);
    auto *l = new QHBoxLayout(b);
    l->setContentsMargins(0, 0, 0, 0);
    l->setSpacing(6);
    auto *text = new QLabel(QStringLiteral("CLAUDE IS DRIVING"), b);
    text->setObjectName(QStringLiteral("simBanner"));   // the header's mode badge style
    text->setToolTip(QStringLiteral("Another program on this computer is operating this window."));
    auto *take = new QPushButton(QStringLiteral("Take over"), b);
    take->setObjectName(QStringLiteral("remoteTakeOver"));
    take->setToolTip(QStringLiteral("Ends the session of the program operating this window."));
    connect(take, &QPushButton::clicked, this, &RemoteControl::endSession);
    l->addWidget(text);
    l->addWidget(take);
    b->hide();
    badge_ = b;
    return b;
}

void RemoteControl::touch() {
    lastCommand_ = QDateTime::currentMSecsSinceEpoch();
    updateBadge();
}

void RemoteControl::updateBadge() {
    const bool driving = listening() && (!clients_.isEmpty() ||
                                       QDateTime::currentMSecsSinceEpoch() - lastCommand_ < kDrivingMs);
    if (badge_ && badge_->isVisible() != driving) badge_->setVisible(driving);
    const QString mark = QStringLiteral(" — Claude is driving");
    dialogBadge(driving);
    QString title = window_->windowTitle();
    if (driving && !title.endsWith(mark)) window_->setWindowTitle(title + mark);
    if (!driving && title.endsWith(mark)) window_->setWindowTitle(title.chopped(mark.size()));
}

// an open dialog blocks the header: the same badge and Take over just above the dialog (a window of the dialog's own)
void RemoteControl::dialogBadge(bool driving) {
    QWidget *m = driving ? QApplication::activeModalWidget() : nullptr;
    if (dialogBadge_ && (!m || dialogBadge_->parentWidget() != m)) {
        dialogBadge_->hide();
        dialogBadge_->deleteLater();
        dialogBadge_ = nullptr;
    }
    if (!m || !m->isVisible() || dialogBadge_) return;
    auto *b = new QFrame(m, Qt::Tool | Qt::FramelessWindowHint);
    b->setAttribute(Qt::WA_ShowWithoutActivating);
    auto *l = new QHBoxLayout(b);
    l->setContentsMargins(8, 4, 8, 4);
    auto *text = new QLabel(QStringLiteral("CLAUDE IS DRIVING"), b);
    text->setObjectName(QStringLiteral("simBanner"));
    auto *take = new QPushButton(QStringLiteral("Take over"), b);
    take->setObjectName(QStringLiteral("remoteTakeOverDialog"));
    connect(take, &QPushButton::clicked, this, &RemoteControl::endSession);
    l->addWidget(text);
    l->addWidget(take);
    b->adjustSize();
    const QPoint at = m->frameGeometry().topLeft() - QPoint(0, b->height() + 4);
    b->move(at.x(), std::max(0, at.y()));
    dialogBadge_ = b;
    b->show();
}

QWidget *RemoteControl::activeWindow() const {
    if (QWidget *m = QApplication::activeModalWidget()) return m;
    // a dialog of ours that is open (not modal) and on top
    QWidget *top = QApplication::activeWindow();
    return top && top->isVisible() ? top : window_;
}

QWidget *RemoteControl::find(const QJsonObject &req, QString *error) const {
    QWidget *root = activeWindow();
    const QString name = req.value(QStringLiteral("name")).toString();
    const QString text = plain(req.value(QStringLiteral("text")).toString());
    const QString label = plain(req.value(QStringLiteral("label")).toString());
    const int nth = req.value(QStringLiteral("index")).toInt(0);
    QList<QWidget *> hits;
    for (QWidget *w : root->findChildren<QWidget *>()) {
        if (!w->isVisible() || kind(w).isEmpty()) continue;
        if (!name.isEmpty() && w->objectName() != name) continue;
        if (!text.isEmpty()) {
            bool match = plain(textOf(w)) == text;
            if (auto *tb = qobject_cast<QTabBar *>(w))
                for (int k = 0; k < tb->count() && !match; ++k) match = plain(tb->tabText(k)) == text;
            if (!match) continue;
        }
        if (!label.isEmpty()) {
            const QLabel *l = labelOf(w);   // a control's label, or its name ("set methodList ...")
            if ((!l || plain(l->text()) != label) && w->objectName().toLower() != label) continue;
        }
        if (name.isEmpty() && text.isEmpty() && label.isEmpty()) continue;
        hits << w;
    }
    if (hits.isEmpty()) {
        if (error) *error = QStringLiteral("no visible control matches (window \"%1\")").arg(root->windowTitle());
        return nullptr;
    }
    if (nth >= hits.size()) {
        if (error) *error = QStringLiteral("only %1 controls match").arg(hits.size());
        return nullptr;
    }
    if (hits.size() > 1 && !req.contains(QStringLiteral("index"))) {
        if (error) *error = QStringLiteral("%1 controls match; add \"index\"").arg(hits.size());
        return nullptr;
    }
    return hits[nth];
}

void RemoteControl::flash(QWidget *w) {
    // a short outline round the control acted on, so the user sees where
    QWidget *top = w->window();
    if (!flash_ || flash_->parentWidget() != top) {
        delete flash_;
        flash_ = new QFrame(top);
        flash_->setAttribute(Qt::WA_TransparentForMouseEvents);
        flash_->setStyleSheet(QStringLiteral("border: 3px solid #f5a524; border-radius: 6px; background: transparent;"));
    }
    const QRect r(w->mapTo(top, QPoint(0, 0)), w->size());
    flash_->setGeometry(r.adjusted(-4, -4, 4, 4));
    flash_->show();
    flash_->raise();
    QPointer<QFrame> f = flash_;
    QTimer::singleShot(900, this, [f] {
        if (f) f->hide();
    });
}

QLabel *RemoteControl::labelFor(QWidget *field) { return labelOf(field); }

QJsonObject RemoteControl::describe(QWidget *w) const {
    QWidget *root = w->window();
    QJsonObject c{{QStringLiteral("type"), kind(w)}};
    if (!w->objectName().isEmpty() && !w->objectName().startsWith(QLatin1String("qt_")))
        c[QStringLiteral("name")] = w->objectName();
    if (const QString t = textOf(w); !t.isEmpty()) c[QStringLiteral("text")] = QString(t).remove(QLatin1Char('&'));
    if (QLabel *l = labelOf(w)) c[QStringLiteral("label")] = QString(l->text()).remove(QLatin1Char('&'));
    if (const QString v = valueOf(w); !v.isEmpty()) c[QStringLiteral("value")] = v.left(200);
    if (auto *b = qobject_cast<QAbstractButton *>(w); b && b->isCheckable()) c[QStringLiteral("checked")] = b->isChecked();
    if (auto *cb = qobject_cast<QComboBox *>(w)) {
        QJsonArray items;
        for (int k2 = 0; k2 < cb->count() && k2 < 60; ++k2) items << cb->itemText(k2);
        c[QStringLiteral("items")] = items;
    }
    if (auto *tb = qobject_cast<QTabBar *>(w)) {
        QJsonArray items;
        for (int k2 = 0; k2 < tb->count(); ++k2) items << tb->tabText(k2);
        c[QStringLiteral("items")] = items;
    }
    if (auto *lw = qobject_cast<QListWidget *>(w)) {   // selectable items only (headings left out)
        QJsonArray items;
        for (int k2 = 0; k2 < lw->count() && k2 < 200; ++k2)
            if (lw->item(k2)->flags() & Qt::ItemIsSelectable) items << itemText(lw, k2);
        c[QStringLiteral("items")] = items;
    }
    if (auto *b = qobject_cast<QPushButton *>(w); b && b->menu()) c[QStringLiteral("items")] = menuTree(b->menu()->actions());
    if (auto *t = qobject_cast<QTableWidget *>(w)) {
        if (t->objectName().isEmpty()) {   // a name to set its cells by
            int no = 1;
            while (root->findChild<QWidget *>(QStringLiteral("table%1").arg(no))) ++no;
            t->setObjectName(QStringLiteral("table%1").arg(no));
            c[QStringLiteral("name")] = t->objectName();
        }
        QJsonArray columns, rows, editable;
        for (int x = 0; x < t->columnCount(); ++x) columns << (t->horizontalHeaderItem(x) ? t->horizontalHeaderItem(x)->text() : QString());
        for (int y = 0; y < t->rowCount() && y < 200; ++y) {
            QJsonArray row;
            for (int x = 0; x < t->columnCount(); ++x) {
                const QTableWidgetItem *it = t->item(y, x);
                row << (it ? it->text() : QString());
                if (it && mayEdit(t, it)) editable << QJsonArray{y + 1, x + 1};
            }
            rows << row;
        }
        c[QStringLiteral("columns")] = columns, c[QStringLiteral("rows")] = rows;
        if (!editable.isEmpty()) c[QStringLiteral("editable")] = editable;   // [row, column], from 1
    }
    if (auto *si = qobject_cast<SiSpinBox *>(w); si && !si->warning().isEmpty()) c[QStringLiteral("warning")] = si->warning();
    if (!w->isEnabled()) c[QStringLiteral("enabled")] = false;
    return c;
}

QJsonObject RemoteControl::handle(const QJsonObject &req, QWidget *target) {
    const QString cmd = req.value(QStringLiteral("cmd")).toString();
    static const QStringList acts{QStringLiteral("click"), QStringLiteral("set"), QStringLiteral("menu"), QStringLiteral("open"), QStringLiteral("connect")};
    if (acts.contains(cmd)) commands_->acting();
    if (cmd == QLatin1String("status")) {
        QJsonObject o = ok();
        QWidget *a = activeWindow();
        o[QStringLiteral("program")] = program_;
        o[QStringLiteral("version")] = QApplication::applicationVersion();
        o[QStringLiteral("window")] = a->windowTitle();
        o[QStringLiteral("dialog")] = a != window_;
        if (window_->statusBar()) o[QStringLiteral("statusBar")] = window_->statusBar()->currentMessage();
        if (stateHook) {
            const QJsonObject extra = stateHook();
            for (auto it = extra.begin(); it != extra.end(); ++it) o[it.key()] = it.value();
        }
        return o;
    }
    if (cmd == QLatin1String("list")) {
        QWidget *root = activeWindow();
        QJsonArray controls;
        for (QWidget *w : root->findChildren<QWidget *>()) {
            const QString k = kind(w);
            if (k.isEmpty() || !w->isVisible()) continue;
            if (qobject_cast<QTabBar *>(w) == nullptr && qobject_cast<QAbstractSpinBox *>(w->parentWidget())) continue;
            if (qobject_cast<QLineEdit *>(w) && (qobject_cast<QAbstractSpinBox *>(w->parentWidget()) ||
                                                  qobject_cast<QComboBox *>(w->parentWidget()))) continue;
            QJsonObject c = describe(w);
            controls << c;
        }
        QJsonObject o = ok();
        o[QStringLiteral("window")] = root->windowTitle();
        o[QStringLiteral("dialog")] = root != window_;
        o[QStringLiteral("controls")] = controls;
        if (root == window_) o[QStringLiteral("menus")] = menuTree(window_->menuBar()->actions());
        return o;
    }
    if (cmd == QLatin1String("click") || cmd == QLatin1String("set")) {
        QString e;
        QWidget *w = target ? target : find(req, &e);
        if (!w) return fail(e);
        if (const QString why = commands_->refusal(w); !why.isEmpty()) return fail(why);
        if (!w->isEnabled()) return fail(QStringLiteral("that control is disabled"));
        flash(w);
        QPointer<QWidget> p = w;
        const QString text = req.value(QStringLiteral("text")).toString();
        if (cmd == QLatin1String("click")) {
            if (auto *tb = qobject_cast<QTabBar *>(w)) {
                for (int k = 0; k < tb->count(); ++k)
                    if (plain(tb->tabText(k)) == plain(text)) tb->setCurrentIndex(k);
                return ok();
            }
            auto *b = qobject_cast<QAbstractButton *>(w);
            if (!b) return fail(QStringLiteral("not a button"));
            if (auto *pb = qobject_cast<QPushButton *>(w); pb && pb->menu()) {   // its menu's entry, without opening the menu
                const QString item = plain(req.value(QStringLiteral("item")).toString());
                for (QAction *a : pb->menu()->actions())
                    if (!a->isSeparator() && !a->menu() && !item.isEmpty() && plain(a->text()) == item) {
                        if (!a->isEnabled()) return fail(QStringLiteral("that menu item is disabled"));
                        commands_->later(this, [pa = QPointer<QAction>(a)] {
                            if (pa) pa->trigger();
                        });
                        return ok();
                    }
                return fail(QStringLiteral("this button has a menu: name one of its items in \"item\""));
            }
            // after the answer: a dialog it opens must not hold the socket
            commands_->later(this, [this, p, stops = commands_->stops()] {
                if (stops != commands_->stops()) return;   // a stop has come in between: it wins
                if (auto *b2 = qobject_cast<QAbstractButton *>(p.data())) b2->click();
            });
            return ok();
        }
        const QJsonValue v = req.value(QStringLiteral("value"));
        if (v.isUndefined()) return fail(QStringLiteral("set needs \"value\""));
        if (auto *b = qobject_cast<QAbstractButton *>(w); b && b->isCheckable()) {
            if (b->isChecked() != v.toBool()) commands_->later(this, [p] {
                if (auto *b2 = qobject_cast<QAbstractButton *>(p.data())) b2->click();
            });
            return ok();
        }
        if (auto *t = qobject_cast<QTableWidget *>(w)) {
            QTableWidgetItem *it = t->item(req.value(QStringLiteral("row")).toInt() - 1, req.value(QStringLiteral("column")).toInt() - 1);
            if (!it) return fail(QStringLiteral("no such cell; \"row\" and \"column\" count from 1"));
            if (v.isBool() ? !mayTick(it) : !mayType(t, it)) return fail(QStringLiteral("that cell cannot be changed"));
            if (v.isBool()) it->setCheckState(v.toBool() ? Qt::Checked : Qt::Unchecked);
            else it->setText(v.isDouble() ? QString::number(v.toDouble(), 'g', 12) : v.toString());
            return ok();
        }
        if (auto *lw = qobject_cast<QListWidget *>(w)) {
            for (int j = 0; j < lw->count(); ++j)   // by its text, or its place from 1 (two steps may read the same)
                if ((lw->item(j)->flags() & Qt::ItemIsSelectable) && (v.isDouble() ? j + 1 == v.toInt() : plain(itemText(lw, j)) == plain(v.toString()))) {
                    if (!(lw->item(j)->flags() & Qt::ItemIsEnabled)) return fail(QStringLiteral("that item is disabled"));
                    QPointer<QListWidget> pl = lw;
                    commands_->later(this, [pl, j] {
                        if (!pl) return;
                        pl->setCurrentRow(j);
                        emit pl->itemClicked(pl->item(j));
                    });
                    return ok();
                }
            return fail(QStringLiteral("no such item"));
        }
        if (auto *c = qobject_cast<QComboBox *>(w)) {
            int k = v.isDouble() ? v.toInt() : -1;
            if (k < 0)
                for (int j = 0; j < c->count(); ++j)
                    if (plain(c->itemText(j)) == plain(v.toString())) k = j;
            if (k < 0 && c->isEditable()) {
                c->setEditText(v.toString());
                return ok();
            }
            if (k < 0 || k >= c->count()) return fail(QStringLiteral("no such item"));
            if (!(c->model()->flags(c->model()->index(k, c->modelColumn())) & Qt::ItemIsEnabled)) return fail(QStringLiteral("that item is disabled"));
            commands_->later(this, [p, k] {
                if (auto *c2 = qobject_cast<QComboBox *>(p.data())) {
                    c2->setCurrentIndex(k);
                    emit c2->activated(k);
                }
            });
            return ok();
        }
        if (auto *s = qobject_cast<QAbstractSpinBox *>(w)) {
            const QString t = v.isDouble() ? QString::number(v.toDouble(), 'g', 12) : v.toString();
            if (auto *si = qobject_cast<SiSpinBox *>(s)) {   // read as typed: "100k", "50 kHz", "1e5", "500m"
                if (!si->typeText(t)) return fail(QStringLiteral("not accepted: %1").arg(si->warning().isEmpty() ? t : si->warning()));
                if (!si->warning().isEmpty()) {   // taken, with a warning (an unusual value, a likely m/M slip)
                    emit s->editingFinished();
                    QJsonObject o = ok();
                    o[QStringLiteral("warning")] = si->warning();
                    return o;
                }
            } else if (auto *d = qobject_cast<QDoubleSpinBox *>(s)) {
                bool good = false;
                const double x = QLocale().toDouble(t, &good);
                const double y = good ? x : t.toDouble(&good);
                if (!good) return fail(QStringLiteral("not a number"));
                if (y < d->minimum() || y > d->maximum())
                    return fail(QStringLiteral("outside %1 to %2").arg(d->minimum()).arg(d->maximum()));
                d->setValue(y);
            } else if (auto *i = qobject_cast<QSpinBox *>(s)) {
                bool good = false;
                const int y = t.toInt(&good);
                if (!good) return fail(QStringLiteral("not a whole number"));
                if (y < i->minimum() || y > i->maximum())
                    return fail(QStringLiteral("outside %1 to %2").arg(i->minimum()).arg(i->maximum()));
                i->setValue(y);
            } else {
                return fail(QStringLiteral("this kind of number field is not supported"));
            }
            emit s->editingFinished();
            return ok();
        }
        if (auto *e2 = qobject_cast<QLineEdit *>(w)) {
            if (e2->isReadOnly()) return fail(QStringLiteral("read-only"));
            const QString before = e2->text();
            e2->setText(v.toString().left(e2->maxLength()));
            if (!e2->hasAcceptableInput()) {   // what could not be typed cannot be set
                e2->setText(before);
                return fail(QStringLiteral("not accepted: %1").arg(v.toString()));
            }
            emit e2->textEdited(e2->text());
            emit e2->editingFinished();
            return ok();
        }
        if (auto *pt = qobject_cast<QPlainTextEdit *>(w)) {
            if (pt->isReadOnly()) return fail(QStringLiteral("read-only"));
            pt->setPlainText(v.toString());
            return ok();
        }
        return fail(QStringLiteral("cannot set this control"));
    }
    if (cmd == QLatin1String("texts")) {   // what the window says beside its controls: numbers, findings, checks
        QJsonArray t;
        for (const QLabel *l : activeWindow()->findChildren<QLabel *>())
            if (l->isVisible() && !l->text().isEmpty())
                t << (Qt::mightBeRichText(l->text()) ? QTextDocumentFragment::fromHtml(l->text()).toPlainText() : l->text());
        QJsonObject o = ok();
        o[QStringLiteral("texts")] = t;
        return o;
    }
    if (cmd == QLatin1String("menu")) {
        QStringList path;
        for (const QJsonValue &x : req.value(QStringLiteral("path")).toArray()) path << x.toString();
        if (QApplication::activeModalWidget()) return fail(QStringLiteral("a dialog is open; close it first"));
        QAction *a = findAction(window_->menuBar(), path);
        if (!a) return fail(QStringLiteral("no such menu item"));
        if (!a->isEnabled()) return fail(QStringLiteral("that menu item is disabled"));
        if (a->menu()) return fail(QStringLiteral("that is a menu; name an item in it"));
        QPointer<QAction> pa = a;
        commands_->later(this, [pa] {
            if (pa) pa->trigger();
        });
        return ok();
    }
    if (cmd == QLatin1String("open")) {
        if (!openHook) return fail(QStringLiteral("open is not supported"));
        QStringList files;
        for (const QJsonValue &x : req.value(QStringLiteral("files")).toArray()) files << x.toString();
        if (files.isEmpty()) return fail(QStringLiteral("open needs \"files\""));
        auto hook = openHook;
        commands_->later(this, [hook, files] { hook(files); });
        return ok();
    }
    if (cmd == QLatin1String("screenshot")) {
        const QString path = req.value(QStringLiteral("path")).toString();
        if (path.isEmpty() || !path.endsWith(QLatin1String(".png"), Qt::CaseInsensitive))
            return fail(QStringLiteral("screenshot needs a \"path\" ending in .png"));
        QWidget *w = activeWindow();
        if (!w->grab().save(path)) return fail(QStringLiteral("could not save ") + path);
        QJsonObject o = ok();
        o[QStringLiteral("path")] = path;
        return o;
    }
    if (cmd == QLatin1String("connect")) {   // {"cmd":"connect","instrument":"Gamry 1010E"}: choose it, then Connect if it has one
        auto *pick = dynamic_cast<InstrumentMenu *>(window_->findChild<QComboBox *>(QStringLiteral("instrumentMenu")));
        if (!pick) return fail(QStringLiteral("this program has no instrument menu"));
        const QString want = plain(req.value(QStringLiteral("instrument")).toString());
        auto pressConnect = [this, pick] {   // later, and only if the instrument chosen now is still the one selected
            QPointer<QPushButton> b = window_->findChild<QPushButton *>(QStringLiteral("connectBtn"));
            QPointer<QComboBox> m = pick;
            commands_->later(this, [b, m, want = pick->key()] {
                auto *menu = dynamic_cast<InstrumentMenu *>(m.data());
                if (!menu || menu->key() != want) return;
                if (b && b->isEnabled() && !QApplication::activeModalWidget() && plain(b->text()) == QLatin1String("connect")) b->click();
            });
        };
        if (want.startsWith(QLatin1String("practice")))   // an older name of the simulator: never a real instrument ("practice 1010E")
            return fail(QStringLiteral("no instrument \"%1\": the simulator is called Simulator").arg(want));
        int hit = -1;
        QJsonArray items;
        for (int k = 0; k < pick->count(); ++k) {
            items << pick->itemText(k);
            if (hit < 0 && !want.isEmpty() && (plain(pick->itemText(k)).startsWith(want) ||   // "Interface 1010E" (older name) too
                                               (want.contains(QLatin1String("1010")) && pick->itemText(k).contains(QLatin1String("1010"))))) hit = k;
        }
        const bool sim = want.startsWith(QLatin1String("simulator"))
                         || (hit >= 0 && pick->itemData(hit).toString() == QLatin1String("simulator"));   // "sim", "Simulator"
        if (sim || hit >= 0) {
            if (QApplication::activeModalWidget()) return fail(QStringLiteral("a dialog is open: close it first"));
            if (commands_->busy)
                if (const QString why = commands_->busy(); !why.isEmpty()) return fail(why);
        }
        if (sim) {
            const QString why = commands_->simulator ? commands_->simulator(true) : QStringLiteral("no simulator in this program");
            if (!why.isEmpty()) return fail(why);
            pressConnect();
            QJsonObject o = ok();
            o[QStringLiteral("instrument")] = QStringLiteral("Simulator");
            return o;
        }
        if (hit < 0) {
            QJsonObject o = fail(QStringLiteral("no instrument matches; choose one of \"items\""));
            o[QStringLiteral("items")] = items;
            return o;
        }
        if (!pick->isEnabled()) return fail(QStringLiteral("the instrument cannot be changed now (a measurement runs?)"));
        flash(pick);
        const QString target = pick->itemData(hit).toString();
        pick->choose(target);   // the program's own checks (chosen) may refuse
        if (pick->key() != target) return fail(QStringLiteral("the instrument cannot be changed now"));
        pressConnect();
        QJsonObject o = ok();
        o[QStringLiteral("instrument")] = pick->itemText(hit);
        return o;
    }
    if (cmd == QLatin1String("zoom")) {   // {"cmd":"zoom","plot":0,"reset":true} or "x":[x0,x1],"y":[y0,y1]; no "plot": list them
        QList<Plot *> plots;
        for (Plot *pl : activeWindow()->findChildren<Plot *>())
            if (pl->isVisible()) plots << pl;
        if (!req.contains(QStringLiteral("plot"))) {
            QJsonArray a;
            for (int k = 0; k < plots.size(); ++k)
                a << QJsonObject{{QStringLiteral("plot"), k}, {QStringLiteral("zoomed"), plots[k]->zoomed()},
                                 {QStringLiteral("width"), plots[k]->width()}, {QStringLiteral("height"), plots[k]->height()}};
            QJsonObject o = ok();
            o[QStringLiteral("plots")] = a;
            return o;
        }
        const int k = req.value(QStringLiteral("plot")).toInt(-1);
        if (k < 0 || k >= plots.size()) return fail(QStringLiteral("no such plot (see {\"cmd\":\"zoom\"})"));
        Plot *pl = plots[k];
        if (req.value(QStringLiteral("reset")).toBool()) {
            pl->resetView();
        } else {
            const QJsonArray x = req.value(QStringLiteral("x")).toArray(), y = req.value(QStringLiteral("y")).toArray();
            if (x.size() != 2 || y.size() != 2) return fail(QStringLiteral("zoom needs \"reset\":true or \"x\":[x0,x1],\"y\":[y0,y1]"));
            flash(pl);
            pl->zoomTo(x[0].toDouble(), x[1].toDouble(), y[0].toDouble(), y[1].toDouble());
        }
        QJsonObject o = ok();
        o[QStringLiteral("zoomed")] = pl->zoomed();
        return o;
    }
    if (commandHook)
        if (const auto r = commandHook(req)) return *r;
    return fail(QStringLiteral("unknown command; known: status, list, click, set, menu, open, screenshot, zoom, connect"));
}
