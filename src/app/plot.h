#pragma once
// An x-y plot (QPainter): series of markers and/or lines, log axes, equal scaling (Nyquist), points marked as
// failing a check (a red ring), and a readout of the point under the mouse.
#include <QColor>
#include <QPointF>
#include <QVector>
#include <QWidget>
#include <cmath>
#include <optional>

class Plot : public QWidget {
    Q_OBJECT
public:
    struct Series {
        QVector<QPointF> pts;
        QColor color;
        bool line = false, markers = true;
        QString label;
        QVector<bool> flagged;   // per point: ringed in red
        QVector<bool> faded;     // per point: drawn faint (outside the range used)
        QVector<double> yErr;    // per point: error bar (± this), 0 or missing: none
        QStringList text;        // per point: a short label next to it
        double size = 0;         // marker radius (0: automatic)
        bool ring = false;       // markers as open rings (a point read off another series)
        bool rightAxis = false;  // use the secondary vertical scale
    };
    explicit Plot(QWidget *parent = nullptr);
    void setSeries(const QVector<Series> &s);
    void setRightLabel(const QString &label);
    void setInteractionEnabled(bool enabled) { m_interactive = enabled; }
    void resetView();
    void setLabels(const QString &x, const QString &y);
    void setLog(bool x, bool y);
    void setEqualScale(bool on);   // same units per pixel on both axes (Nyquist)
    void setXMax(double x);        // > 0: the x axis ends there (zoom on the high-frequency part)
    void setPlaceholder(const QString &t);
    void setXCategories(const QStringList &c);   // x = 0, 1, 2 ... labelled with these (samples, layer counts)
    void clear();
    // a live plot: the latest point marked with a red open circle on top (seen where new data retraces old)
    void setLatest(bool on, QPointF at = {}, bool rightAxis = false);
    // Settings ▸ Show measured points: a marker at each point of every line, in every plot (remembered)
    static bool showPoints();
    static void setShowPoints(bool on);
    QSize sizeHint() const override { return {700, 420}; }
    QSize minimumSizeHint() const override { return {300, 200}; }

protected:
    void paintEvent(QPaintEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void wheelEvent(QWheelEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void mouseDoubleClickEvent(QMouseEvent *e) override;
    void leaveEvent(QEvent *) override;

private:
    QRectF area() const;
    int tickLabelWidth(double lo, double hi) const;   // px of the widest y tick label
    void updateMargins();
    int m_leftMargin = 78, m_rightMargin = 78;
    double tx(double v) const { return m_logX ? std::log10(v) : v; }
    double ty(double v) const { return m_logY ? std::log10(v) : v; }
    bool usable(const QPointF &p) const;
    void bounds();
    double px(double x) const;
    double py(double y, bool right = false) const;
    struct ViewBounds {
        QRectF primary;
        double rightLo, rightHi;
    };
    void anchorView();
    QVector<Series> m_s;
    bool m_latestOn = false, m_latestRight = false;
    QPointF m_latest;
    QStringList m_cat;
    QString m_xl, m_yl, m_rightLabel, m_placeholder;
    bool m_logX = false, m_logY = false, m_equal = false;
    double m_xMax = 0;
    double m_x0 = 0, m_x1 = 1, m_y0 = 0, m_y1 = 1;
    double m_right0 = 0, m_right1 = 1;
    bool m_interactive = false, m_dragging = false;
    std::optional<ViewBounds> m_view;   // axis units (log-transformed when applicable), y increasing upwards
    QPointF m_mouse{-1, -1};
};
