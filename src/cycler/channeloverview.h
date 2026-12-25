#pragma once

#include "core/btslive.h"
#include <QWidget>
#include <map>

class ChannelTile;
class QLabel;
class QPushButton;
class QStackedWidget;
class QTableWidget;
class QVBoxLayout;

class ChannelOverview : public QWidget {
    Q_OBJECT
public:
    explicit ChannelOverview(QWidget *parent = nullptr);
    void setChannels(const QVector<echem::BtsChannelInfo> &channels, double now, const QString &empty);
    bool openChannel(const QString &name);

    friend class CyclerRemote;

signals:
    void cyclesRequested(echem::BtsTestKey key);
    void nameRequested(echem::BtsTestKey key, QString barcode);
    void runRequested(echem::BtsTestKey key);

protected:
    void resizeEvent(QResizeEvent *event) override;

private:
    void contextMenu(int row, const QPoint &at);
    void select(int row);
    void openSelected();
    void rebuildTiles();
    QVector<echem::BtsChannelInfo> channels_;
    QStackedWidget *pages_ = nullptr;
    QLabel *empty_ = nullptr, *legend_ = nullptr;
    QWidget *tiles_ = nullptr;
    QVBoxLayout *groups_ = nullptr;
    QTableWidget *list_ = nullptr;
    QPushButton *open_ = nullptr;
    QPushButton *listToggle_ = nullptr;
    std::map<echem::BtsChannelKey, ChannelTile *> cards_;
    int selected_ = -1;
    static int fitColumns(int width, int channels);
    int columns_ = 4;
    double captureTime_ = 0;
    bool withUnit_ = false;
};
