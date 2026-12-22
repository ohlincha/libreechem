#pragma once
// The start of a live session: Listen (the cycler and BTS keep running the tests; nothing is sent) or Drive
// (control of the cycler; not in this version), then the network interface to listen on.
#include "core/pcaplive.h"

#include <QDialog>
#include <atomic>
#include <memory>
#include <thread>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QRadioButton;
class QSpinBox;

class LiveDialog : public QDialog {
    Q_OBJECT
public:
    explicit LiveDialog(QWidget *parent = nullptr);
    ~LiveDialog() override;
    QString iface() const;
    QString ifaceLabel() const;
    quint16 port() const;
    QString recordDir() const;
    static QString savedCaptureDir();
    // BTS's folder on this PC: the one set here, else found automatically (empty: none); *how says which
    static QString btsFolder(QString *how = nullptr);

private:
    void probe();
    QRadioButton *listen_ = nullptr, *drive_ = nullptr;
    QComboBox *source_ = nullptr;
    QSpinBox *port_ = nullptr;
    QLineEdit *dir_ = nullptr, *bts_ = nullptr;
    QPushButton *browse_ = nullptr, *btsBrowse_ = nullptr, *start_ = nullptr;
    QLabel *found_ = nullptr, *btsNote_ = nullptr;
    QVector<echem::CaptureInterface> ifs_;
    std::unique_ptr<std::thread> prober_;
    std::atomic_bool stopProbe_{false};
    quint64 probeGeneration_ = 0;
    bool sourceChosen_ = false;
};
