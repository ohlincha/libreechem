#pragma once
// An x-y plot (QPainter): series of markers and/or lines, log axes, equal scaling (Nyquist), points marked as
// failing a check (a red ring), and a readout of the point under the mouse.
#include <QColor>
#include <functional>
#include <QPointF>
#include <QVector>
#include <QWidget>
#include <QSet>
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
        QVector<QColor> pointColor;   // per point: its own colour (e.g. a gradient by order); empty: the series colour
        QVector<QColor> legendColors;  // the legend shows these as small dots side by side (a colour scale); empty: the series colour
    };
    explicit Plot(QWidget *parent = nullptr);
    void setSeries(const QVector<Series> &s);
    const QVector<Series> &series() const { return m_s; }
    void renewColours(const std::function<QColor(const QColor &)> &to);   // the theme changed
    void setRightLabel(const QString &label);
    void setInteractionEnabled(bool enabled) { m_interactive = enabled; }
    void resetView();
    bool zoomed() const { return m_view.has_value(); }
    void zoomTo(double x0, double x1, double y0, double y1);   // axis units as drawn (remote control)
    void setLabels(const QString &x, const QString &y);
    void setLog(bool x, bool y);
    void setRightLinear(bool on) { m_rightLinear = on; update(); }   // the right axis stays linear when y is log (Bode phase)
    void setEqualScale(bool on);   // same units per pixel on both axes (Nyquist)
    void setMinYSpan(double span) { m_minYSpan = span; update(); }   // > 0: the left y axis spans at least this (noise stays flat)
    // a green bar along the y axis over [lo, hi] (e.g. the range a resting potential may stay in and count as stable);
    // the y axis always shows all of it
    void setYBand(bool on, double lo = 0, double hi = 0, const QString &tip = QString());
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
    QSet<QString> m_hidden;   // series hidden by a click on their legend entry (kept while the labels stay)
    mutable QVector<QPair<QRectF, QString>> m_legendHits;
    double tx(double v) const { return m_logX ? std::log10(v) : v; }
    double ty(double v) const { return m_logY ? std::log10(v) : v; }
    bool usable(const QPointF &p, bool right = false) const;
    double tyAxis(double v, bool right) const { return right && m_rightLinear ? v : ty(v); }
    void bounds();
    struct Legend {   // where each entry goes, and how much of the data lies under it
        struct Entry { const Series *s; QPoint at; };
        QVector<Entry> entries;
        QSizeF size;
        QPointF at;
        int hits = 0;
        double rowHeight = 0;   // of the entries side by side
    };
    Legend legend() const;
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
    bool m_interactive = true, m_dragging = false;   // zoom and pan in every plot (12-19)
    bool m_boxing = false;      // right-drag or Shift+drag: a box to zoom into
    QPointF m_boxFrom;
    QRectF m_resetRect;         // the "Auto scale" button, shown while zoomed
    std::optional<ViewBounds> m_view;   // axis units (log-transformed when applicable), y increasing upwards
    QPointF m_mouse{-1, -1};
    double m_minYSpan = 0;
    bool m_bandOn = false;
    double m_bandLo = 0, m_bandHi = 0;
    QString m_bandTip;
    bool m_rightLinear = false;
};
