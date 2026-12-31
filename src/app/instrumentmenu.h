#pragma once
// The instrument menu, the same control in every program: at the top left of the window,
// the program's instruments, and a program's simulator as its last entry (chosen only by hand: the program neither
// remembers nor restores it); files open without any choice.
// The last choice is selected again at the next start (remember, restore); at the first start the first instrument.
// Choosing never connects to an instrument by itself: the program shows its Connect button for that. An instrument
// found without sending it anything (setDetected) is selected as long as the user has not chosen.
// One file, identical in all programs (Qt 5.6 to 6).
#include <QAbstractItemView>
#include <QComboBox>
#include <QKeyEvent>
#include <QList>
#include <QPair>
#include <QString>
#include <QWheelEvent>

#include <functional>

class InstrumentMenu : public QComboBox {
public:
    explicit InstrumentMenu(const QList<QPair<QString, QString>> &instruments, QWidget *parent = nullptr) : QComboBox(parent) {
        setObjectName(QStringLiteral("instrumentMenu"));
        setAccessibleName(QStringLiteral("Instrument"));
        setToolTip(QStringLiteral("Instrument"));
        setSizeAdjustPolicy(QComboBox::AdjustToContents);
        setMinimumWidth(170);
        for (const auto &i : instruments) addItem(i.second, i.first);
        key_ = base_ = currentData().toString();
        QObject::connect(this, static_cast<void (QComboBox::*)(int)>(&QComboBox::activated), this, [this](int) {
            const QString to = currentData().toString(), from = key_;
            const bool byHand = byHand_;
            byHand_ = true;
            if (to == from) return keep(to);   // a detected one, now chosen
            key_ = to;
            if (chosen && !chosen(to, from)) {   // refused: back to what it was
                byHand_ = byHand;
                put(from);
                return;
            }
            keep(to);
        });
    }

    QString key() const { return key_; }

    // the user chose: (new, old); false refuses, and the menu goes back to the old one
    std::function<bool(const QString &to, const QString &from)> chosen;

    // called with the choice to select again at the next start
    std::function<void(const QString &key)> remember;
    // at the start: the choice kept last time. It connects nothing, and a detected instrument still goes before it.
    void restore(const QString &key) {
        if (byHand_ || findData(key) < 0) return;   // ("files" and "simulator" of older versions: the first instrument)
        base_ = key;
        put(key);
    }

    // called before the list opens (a program whose instruments come and go lists them again: setInstruments)
    std::function<void()> opening;

    // the instruments; the one selected stays, also when it is not among them
    void setInstruments(const QList<QPair<QString, QString>> &instruments) {
        const QString keep = key_, keepText = currentText();
        clear();
        bool there = keep.isEmpty();
        for (const auto &i : instruments) {
            addItem(i.second, i.first);
            there = there || i.first == keep;
        }
        if (!there) addItem(keepText, keep);
        put(keep);
    }

    // set by the program (connected from elsewhere, a demonstration): no call to chosen
    // (remembered false: shown now, but the choice kept for the next start stays)
    void select(const QString &key, bool remembered = true) {
        if (findData(key) < 0) return;
        byHand_ = true;
        put(key);
        if (remembered) keep(key);
    }
    // as if the user chose it
    void choose(const QString &key) {
        const int i = findData(key);
        if (i < 0) return;
        setCurrentIndex(i);
        emit activated(i);
    }
    // true until the user (or the program) has chosen: a detected instrument is then selected
    bool following() const { return !byHand_; }
    // the instrument found without sending anything (empty: none, the restored one is
    // selected again). True when the selection followed it.
    bool setDetected(const QString &key) {
        if (byHand_) return false;
        const QString to = !key.isEmpty() ? key : base_;
        if (to == key_ || findData(to) < 0) return false;
        put(to);
        return true;
    }

    // the open list again at its new size, when the instruments changed under it
    void reopen() {
        if (!view()->isVisible()) return;
        hidePopup();
        QComboBox::showPopup();
    }
    void showPopup() override {
        if (opening) opening();
        QComboBox::showPopup();
    }

protected:
    // one step of the wheel or a key must not disconnect an instrument: the list opens instead
    void wheelEvent(QWheelEvent *e) override { e->ignore(); }
    void keyPressEvent(QKeyEvent *e) override {
        switch (e->key()) {
        case Qt::Key_Up: case Qt::Key_Down: case Qt::Key_PageUp: case Qt::Key_PageDown: case Qt::Key_Home: case Qt::Key_End:
        case Qt::Key_Space: case Qt::Key_Return: case Qt::Key_Enter: case Qt::Key_F4:
            showPopup();
            e->accept();
            break;
        default: QWidget::keyPressEvent(e);
        }
    }

private:
    void keep(const QString &key) {
        if (key == base_) return;
        base_ = key;
        if (remember) remember(key);
    }
    void put(const QString &key) {
        const int i = findData(key);
        if (i < 0) return;
        key_ = key;
        setCurrentIndex(i);
    }
    QString key_, base_;   // base_: the last choice kept
    bool byHand_ = false;
};
