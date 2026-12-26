#include <QSettings>
#include <QApplication>
#include "app/plot.h"

#include <QSet>
#include "app/theme.h"

#include <QFontDatabase>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QFontInfo>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>

Plot::Plot(QWidget *parent) : QWidget(parent) {
    setMouseTracking(true);
    setAutoFillBackground(false);
}

void Plot::renewColours(const std::function<QColor(const QColor &)> &to) {
    for (Series &s : m_s) {
        s.color = to(s.color);
        for (QColor &c : s.pointColor) c = to(c);
        for (QColor &c : s.legendColors) c = to(c);
    }
    update();
}

void Plot::setSeries(const QVector<Series> &s) {
    m_s = s;
    QSet<QString> labels;   // a hidden label stays hidden only while a series still carries it
    for (const Series &x : m_s) labels << x.label;
    m_hidden.intersect(labels);
    update();
}
void Plot::setRightLabel(const QString &label) {
    m_rightLabel = label;
    update();
}

void Plot::resetView() {
    m_view.reset();
    update();
}

void Plot::setLabels(const QString &x, const QString &y) {
    m_xl = x;
    m_yl = y;
    update();
}
void Plot::setLog(bool x, bool y) {
    if (m_logX != x || m_logY != y) m_view.reset();
    m_logX = x;
    m_logY = y;
    update();
}
void Plot::setEqualScale(bool on) {
    m_equal = on;
    update();
}
void Plot::setXMax(double x) {
    m_xMax = x;
    update();
}
void Plot::setPlaceholder(const QString &t) {
    m_placeholder = t;
    update();
}
void Plot::setXCategories(const QStringList &c) {
    m_cat = c;
    update();
}
void Plot::clear() {
    m_s.clear();
    m_hidden.clear();
    m_legendHits.clear();
    update();
}

QRectF Plot::area() const {
    const int right = m_rightLabel.isEmpty() ? 18 : m_rightMargin;
    return QRectF(m_leftMargin, 16, std::max(10, width() - m_leftMargin - right), std::max(10, height() - 62));
}

void Plot::updateMargins() {
    // room for the widest tick label beside the rotated axis title (long labels, e.g. -0.040018, need more than 78 px);
    // worked out once per paint (area() is called for every point), never more than a third of the width
    const int cap = std::max(78, width() / 3);
    m_leftMargin = std::clamp(tickLabelWidth(m_y0, m_y1) + 8 + 30, 78, cap);
    m_rightMargin = std::clamp(tickLabelWidth(m_right0, m_right1) + 7 + 30, 78, cap);
}

bool Plot::usable(const QPointF &p, bool right) const {
    return std::isfinite(p.x()) && std::isfinite(p.y()) && (!m_logX || p.x() > 0) && (!m_logY || (right && m_rightLinear) || p.y() > 0);
}

void Plot::bounds() {
    if (m_view) {
        m_x0 = m_view->primary.left();
        m_x1 = m_view->primary.right();
        m_y0 = m_view->primary.top();
        m_y1 = m_view->primary.bottom();
        m_right0 = m_view->rightLo;
        m_right1 = m_view->rightHi;
        return;
    }
    double a = INFINITY, b = -INFINITY, c = INFINITY, d = -INFINITY;
    double rightLo = INFINITY, rightHi = -INFINITY;
    bool anyShown = false;   // hidden series leave the scale to the others (all hidden: scaled as if shown)
    for (const Series &s : m_s) anyShown |= s.label.isEmpty() || !m_hidden.contains(s.label);
    auto skip = [&](const Series &s) { return anyShown && !s.label.isEmpty() && m_hidden.contains(s.label); };
    for (const Series &s : m_s)
        for (const QPointF &p : s.pts) {
            if (skip(s)) break;
            if (!usable(p, s.rightAxis) || (m_xMax > 0 && p.x() > m_xMax)) continue;
            a = std::min(a, tx(p.x()));
            b = std::max(b, tx(p.x()));
            double &lo = s.rightAxis ? rightLo : c;
            double &hi = s.rightAxis ? rightHi : d;
            lo = std::min(lo, tyAxis(p.y(), s.rightAxis));
            hi = std::max(hi, tyAxis(p.y(), s.rightAxis));
        }
    for (const Series &s : m_s)
        for (int i = 0; i < s.pts.size() && i < s.yErr.size() && !skip(s); ++i) {
            const QPointF p = s.pts[i];
            if (!usable(p) || !(s.yErr[i] > 0) || m_logY) continue;
            double &lo = s.rightAxis ? rightLo : c;
            double &hi = s.rightAxis ? rightHi : d;
            lo = std::min(lo, p.y() - s.yErr[i]);
            hi = std::max(hi, p.y() + s.yErr[i]);
        }
    if (!std::isfinite(a)) a = 0, b = 1;
    if (!std::isfinite(c)) c = 0, d = 1;
    if (!std::isfinite(rightLo)) rightLo = 0, rightHi = 1;
    if (rightHi - rightLo < 1e-12) rightLo -= 0.5, rightHi += 0.5;
    const double margin = (rightHi - rightLo) * 0.06;
    rightLo -= margin;
    rightHi += margin;
    if (m_xMax > 0) b = tx(m_xMax);
    if (b - a < 1e-12) a -= 0.5, b += 0.5;
    if (m_bandOn && !m_logY && std::isfinite(m_bandLo) && std::isfinite(m_bandHi)) {
        c = std::min(c, m_bandLo);
        d = std::max(d, m_bandHi);
    }
    if (m_minYSpan > 0 && !m_logY && d - c < m_minYSpan) {
        const double mid = (c + d) / 2;
        c = mid - m_minYSpan / 2, d = mid + m_minYSpan / 2;
    }
    // a log axis spans at least 0.2 decades: a flat |Z| (a resistor) looks flat, its 0.05 % noise is not blown up
    if (m_logY && d - c < 0.2) {
        const double mid = (c + d) / 2;
        c = mid - 0.1, d = mid + 0.1;
    }
    if (d - c < 1e-12) c -= 0.5, d += 0.5;
    if (m_equal) {   // Nyquist: from zero, same scale on both axes
        a = std::min(a, 0.0);
        c = std::min(c, 0.0);
        const QRectF r = area();
        if (m_xMax > 0) {   // zoomed: the x range sets the scale, y follows
            const double s = (b - a) / r.width();
            d = c + s * r.height();
        } else {
            const double sx = (b - a) / r.width(), sy = (d - c) / r.height(), s = std::max(sx, sy) * 1.06;
            b = a + s * r.width();
            d = c + s * r.height();
        }
    } else if (!m_cat.isEmpty()) {
        a = -0.5, b = m_cat.size() - 0.5;
        const double py = (d - c) * 0.08;
        c -= py, d += py;
    } else {
        const double px = (b - a) * 0.04, py = (d - c) * 0.06;
        a -= m_logX ? 0 : px, b += m_logX ? 0 : px;
        c -= py, d += py;
    }
    m_x0 = a;
    m_x1 = b;
    m_y0 = c;
    m_y1 = d;
    m_right0 = rightLo;
    m_right1 = rightHi;
    // the legend lies on a curve wherever it is put: head room for it above the data
    if (m_equal || !m_cat.isEmpty()) return;
    updateMargins();
    const Legend leg = legend();
    const double part = leg.rowHeight / area().height();
    if (leg.hits == 0 || part > 0.3) return;
    m_y1 += (m_y1 - m_y0) * part / (1 - part);
    m_right1 += (m_right1 - m_right0) * part / (1 - part);
}

// One row (more when it would be wider than the plot) in the corner with no data under it, top left first; else one entry
// below the other; else the place with the fewest data.
Plot::Legend Plot::legend() const {
    const QRectF r = area();
    const QFontMetrics fm(font());
    const int room = std::max(60, int(r.width()) - 8);
    Legend best;
    for (bool column : {false, true}) {
        Legend l;
        int x = 0, lw = 0, rows = 0;
        for (const Series &s : m_s) {
            if (s.label.isEmpty()) continue;
            const int w = fm.horizontalAdvance(s.label) + 46;
            if (x > 0 && (column || x + w - 6 > room)) x = 0, ++rows;
            l.entries.push_back({&s, QPoint(x, rows * 22)});
            x += w;
            lw = std::max(lw, x);
        }
        if (l.entries.isEmpty()) return l;
        ++rows;
        lw = std::min(lw, room + 6);
        l.size = QSizeF(lw - 6, 8 + 22 * rows);
        l.rowHeight = column ? best.rowHeight : l.size.height();
        if (column && (l.entries.size() < 2 || l.size.height() > 0.6 * r.height())) break;
        const QPointF corners[4] = {r.topLeft(), QPointF(r.right() - l.size.width(), r.top()),
                                    QPointF(r.left(), r.bottom() - l.size.height()),
                                    QPointF(r.right() - l.size.width(), r.bottom() - l.size.height())};
        for (const QPointF &c : corners) {
            const QRectF box(c, l.size);
            l.at = c;
            l.hits = 0;
            for (const Series &s : m_s) {
                if (!s.label.isEmpty() && m_hidden.contains(s.label)) continue;
                QPointF prev;
                bool havePrev = false;
                for (const QPointF &q : s.pts) {
                    if (!usable(q, s.rightAxis)) {
                        havePrev = false;
                        continue;
                    }
                    const QPointF z(px(q.x()), py(q.y(), s.rightAxis));
                    if (box.contains(z)) {
                        ++l.hits;
                    } else if (s.line && havePrev) {   // a line crossing the box between two points
                        const int steps = std::min(200, int(QLineF(prev, z).length() / 4));
                        for (int k = 1; k < steps; ++k)
                            if (box.contains(prev + (z - prev) * (double(k) / steps))) {
                                ++l.hits;
                                break;
                            }
                    }
                    prev = z;
                    havePrev = true;
                }
            }
            if (best.entries.isEmpty() || l.hits < best.hits) best = l;
            if (l.hits == 0) return best;
        }
    }
    return best;
}

void Plot::anchorView() {
    if (m_view) return;
    bounds();
    m_view = ViewBounds{QRectF(QPointF(m_x0, m_y0), QPointF(m_x1, m_y1)), m_right0, m_right1};
}

void Plot::setYBand(bool on, double lo, double hi, const QString &tip) {
    m_bandOn = on, m_bandLo = std::min(lo, hi), m_bandHi = std::max(lo, hi), m_bandTip = tip;
    update();
}

double Plot::px(double x) const {
    const QRectF r = area();
    return r.left() + (tx(x) - m_x0) / (m_x1 - m_x0) * r.width();
}
double Plot::py(double y, bool right) const {
    const QRectF r = area();
    const double lo = right ? m_right0 : m_y0, hi = right ? m_right1 : m_y1;
    return r.bottom() - (tyAxis(y, right) - lo) / (hi - lo) * r.height();
}

static QVector<double> linTicks(double a, double b, int want, int &decimals) {
    if (!std::isfinite(a) || !std::isfinite(b) || !(b > a) || want < 1) return {};
    const double raw = (b - a) / want;
    const double power = std::floor(std::log10(raw)), mag = std::pow(10.0, power);
    if (!(mag > 0) || !std::isfinite(mag)) return {};
    double step = mag;
    for (double m : {1.0, 2.0, 2.5, 5.0, 10.0})
        if (m == 10.0 || m * mag >= raw) {
            step = m * mag;
            decimals = std::clamp(int(-power) + (m == 2.5 ? 1 : m == 10.0 ? -1 : 0), 0, 330);
            break;
        }
    QVector<double> t;
    const double start = std::ceil(a / step - 1e-9) * step;
    for (int j = 0; j <= want; ++j) {
        const double v = start + j * step;
        if (v > b + step * 1e-9) break;
        if (t.isEmpty() || v > t.last()) t << (std::abs(v) < step * 1e-9 ? 0 : v);
    }
    return t;
}

static QVector<QPair<double, bool>> logTicks(double lo, double hi) {
    QVector<QPair<double, bool>> ticks;
    const int first = int(std::clamp(std::floor(lo), -323.0, 308.0));
    const int last = int(std::clamp(std::ceil(hi), -323.0, 308.0));
    int labelled = 0;
    for (int e = first; e <= last; ++e)
        for (int m = 1; m < 10; ++m) {
            const double v = e + std::log10(m);
            if (v < lo - 1e-9 || v > hi + 1e-9) continue;
            ticks << qMakePair(v, m == 1);
            labelled += m == 1;
        }
    if (labelled < 2)
        for (auto &[v, label] : ticks) {
            const double mant = std::pow(10.0, v - std::floor(v + 1e-9));
            if (std::abs(mant - 2) < 1e-6 || std::abs(mant - 5) < 1e-6) label = true;
        }
    return ticks;
}

// powers of ten written as a person writes them: 10⁵, 2×10⁻⁴ (never 1e+04)
static QString superscript(int n) {
    static const QString digits = QStringLiteral("⁰¹²³⁴⁵⁶⁷⁸⁹");
    QString t = n < 0 ? QStringLiteral("⁻") : QString();
    for (QChar c : QString::number(std::abs(n))) t += digits[c.digitValue()];
    return t;
}
static QString fmt(double v) {
    const double a = std::abs(v);
    if (a == 0) return QStringLiteral("0");
    if (a >= 1e5 || a < 1e-3) {
        const int e = int(std::floor(std::log10(a)));
        const double m = v / std::pow(10.0, e);
        const QString ms = QString::number(m, 'g', 2);
        return (ms == QLatin1String("1") ? QString() : ms == QLatin1String("-1") ? QStringLiteral("−") : ms + QStringLiteral("×")) +
               QStringLiteral("10") + superscript(e);
    }
    const QString t = QString::number(v, 'g', 4);
    return t.contains(QLatin1Char('e')) ? QString::number(v, 'g', 6) : t;   // 10000, not 1e+04
}

static QString tickLabel(double v, int decimals) {
    if (v == 0) return QStringLiteral("0");
    const int exponent = int(std::floor(std::log10(std::abs(v))));
    if (decimals > 7 || exponent > 6) return fmt(v);
    return QString::number(v, 'f', decimals);
}

int Plot::tickLabelWidth(double lo, double hi) const {
    if (!(std::isfinite(lo) && std::isfinite(hi)) || hi <= lo) return 0;
    QFont small = font();
    small.setPixelSize(std::max(9, int(QFontInfo(font()).pixelSize() * 0.9)));
    const QFontMetrics fm(small);
    int w = 0, decimals = 0;
    if (m_logY) {
        for (const auto &t : logTicks(lo, hi))
            if (t.second) w = std::max(w, fm.horizontalAdvance(fmt(std::pow(10.0, t.first))));
    } else {
        for (double v : linTicks(lo, hi, 5, decimals)) w = std::max(w, fm.horizontalAdvance(tickLabel(v, decimals)));
    }
    return w;
}

void Plot::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QPalette pal = palette();
    const QColor bg = pal.color(QPalette::Base), fg = pal.color(QPalette::Text);
    QColor grid = fg, muted = fg;
    grid.setAlphaF(0.12);
    muted.setAlphaF(0.65);
    p.fillRect(rect(), bg);
    bounds();
    updateMargins();
    const QRectF r = area();
    QFont small = font();
    small.setPixelSize(std::max(9, int(QFontInfo(font()).pixelSize() * 0.9)));
    p.setFont(small);
    // axes: ticks and grid
    auto axis = [&](bool horizontal) {
        const bool log = horizontal ? m_logX : m_logY;
        const double lo = horizontal ? m_x0 : m_y0, hi = horizontal ? m_x1 : m_y1;
        QVector<QPair<double, bool>> t;   // position in axis units, labelled
        int decimals = 0;
        if (log) {
            t = logTicks(lo, hi);
        } else if (horizontal && !m_cat.isEmpty()) {
            for (int k = 0; k < m_cat.size(); ++k) t << qMakePair(double(k), true);
        } else {
            // a cycle axis counts: whole numbers only (no "0.75" cycle)
            const bool counts = horizontal && m_xl == QLatin1String("Cycle");
            const QVector<double> ticks = linTicks(lo, hi, horizontal ? std::clamp(int(r.width() / 62), 2, 8) : 5, decimals);
            for (double v : ticks)
                if (!counts || std::abs(v - std::round(v)) < 1e-9) t << qMakePair(v, true);
            if (counts && t.size() < 2) {   // zoomed inside one or two cycles: plain ticks give the scale
                t.clear();
                for (double v : ticks) t << qMakePair(v, true);
            }
            if (counts && std::all_of(t.cbegin(), t.cend(), [](const auto &q) { return std::abs(q.first - std::round(q.first)) < 1e-9; }))
                decimals = 0;
        }
        for (const auto &[v, lab] : t) {
            const double pos = horizontal ? r.left() + (v - lo) / (hi - lo) * r.width() : r.bottom() - (v - lo) / (hi - lo) * r.height();
            p.setPen(QPen(grid, lab ? 1 : 0.5));
            if (horizontal) p.drawLine(QPointF(pos, r.top()), QPointF(pos, r.bottom()));
            else p.drawLine(QPointF(r.left(), pos), QPointF(r.right(), pos));
            if (!lab) continue;
            p.setPen(muted);
            QString s = log ? fmt(std::pow(10.0, v)) : tickLabel(v, decimals);
            if (horizontal && !m_cat.isEmpty()) {
                const double w = r.width() / m_cat.size();
                s = p.fontMetrics().elidedText(m_cat.value(int(std::lround(v))), Qt::ElideRight, int(w) - 4);
                p.drawText(QRectF(pos - w / 2, r.bottom() + 4, w, 18), Qt::AlignHCenter | Qt::AlignTop, s);
                continue;
            }
            if (horizontal) p.drawText(QRectF(pos - 45, r.bottom() + 4, 90, 18), Qt::AlignHCenter | Qt::AlignTop, s);
            else p.drawText(QRectF(0, pos - 9, r.left() - 8, 18), Qt::AlignRight | Qt::AlignVCenter, s);
        }
    };
    axis(true);
    axis(false);
    if (!m_rightLabel.isEmpty()) {
        p.setPen(muted);
        QVector<QPair<double, bool>> ticks;
        int decimals = 0;
        if (m_logY && !m_rightLinear) ticks = logTicks(m_right0, m_right1);
        else for (double v : linTicks(m_right0, m_right1, 5, decimals)) ticks << qMakePair(v, true);
        for (const auto &[v, labelled] : ticks) {
            const double y = r.bottom() - (v - m_right0) / (m_right1 - m_right0) * r.height();
            p.drawLine(QPointF(r.right(), y), QPointF(r.right() + 4, y));
            if (labelled)
                p.drawText(QRectF(r.right() + 7, y - 9, std::max(53.0, width() - r.right() - 37), 18), Qt::AlignLeft | Qt::AlignVCenter,
                           m_logY && !m_rightLinear ? fmt(std::pow(10.0, v)) : tickLabel(v, decimals));
        }
    }
    p.setPen(QPen(muted, 1));
    p.setBrush(Qt::NoBrush);
    p.drawRect(r);
    p.setFont(font());
    p.drawText(QRectF(r.left(), r.bottom() + 22, r.width(), 22), Qt::AlignHCenter, m_xl);
    p.save();
    p.translate(16, r.center().y());
    p.rotate(-90);
    p.drawText(QRectF(-r.height() / 2, -11, r.height(), 22), Qt::AlignCenter, m_yl);
    p.restore();
    if (!m_rightLabel.isEmpty()) {
        p.save();
        p.translate(width() - 16, r.center().y());
        p.rotate(90);
        p.drawText(QRectF(-r.height() / 2, -11, r.height(), 22), Qt::AlignCenter, m_rightLabel);
        p.restore();
    }
    bool any = false;
    for (const Series &s : m_s) any |= !s.pts.isEmpty();
    if (!any) {
        m_legendHits.clear();   // no legend drawn: no clicks on the old one
        p.setPen(muted);
        p.drawText(r, Qt::AlignCenter | Qt::TextWordWrap, m_placeholder);
        return;
    }
    p.setClipRect(r.adjusted(-5, -5, 5, 5));
    const QColor bad(200, 30, 30);
    for (const Series &s : m_s) {
        if (!s.label.isEmpty() && m_hidden.contains(s.label)) continue;   // hidden from the legend
        if (s.line && s.pts.size() > 1) {
            QPainterPath path;
            bool started = false;
            for (const QPointF &q : s.pts) {
                if (!usable(q, s.rightAxis)) {
                    started = false;
                    continue;
                }
                const QPointF z(px(q.x()), py(q.y(), s.rightAxis));
                if (!started) path.moveTo(z), started = true;
                else path.lineTo(z);
            }
            p.setPen(QPen(s.color, 2));
            p.setBrush(Qt::NoBrush);
            p.drawPath(path);
        }
        for (int i = 0; i < s.pts.size() && i < s.yErr.size(); ++i) {
            const QPointF q = s.pts[i];
            if (!usable(q, s.rightAxis) || !(s.yErr[i] > 0)) continue;
            const double x = px(q.x()), y0 = py(q.y() - s.yErr[i], s.rightAxis), y1 = py(q.y() + s.yErr[i], s.rightAxis);
            p.setPen(QPen(s.color, 1.4));
            p.drawLine(QPointF(x, y0), QPointF(x, y1));
            p.drawLine(QPointF(x - 5, y0), QPointF(x + 5, y0));
            p.drawLine(QPointF(x - 5, y1), QPointF(x + 5, y1));
        }
        for (int i = 0; i < s.pts.size() && i < s.text.size(); ++i) {
            const QPointF q = s.pts[i];
            if (!usable(q, s.rightAxis) || s.text[i].isEmpty()) continue;
            p.setPen(fg);
            // right of the point, left of it at the edge of the plot
            const double x = px(q.x()), w = p.fontMetrics().horizontalAdvance(s.text[i]);
            p.drawText(QPointF(x + 10 + w > r.right() ? x - 10 - w : x + 10, py(q.y(), s.rightAxis) + 18), s.text[i]);
        }
        const bool asPoints = !s.markers && s.line && showPoints();   // Settings ▸ Show measured points
        if (!s.markers && !asPoints) continue;
        const double rad = s.size > 0 ? s.size : asPoints || s.pts.size() > 400 ? (s.pts.size() > 2000 ? 1.4 : 2.2) : 3.2;
        for (int i = 0; i < s.pts.size(); ++i) {
            const QPointF q = s.pts[i];
            if (!usable(q, s.rightAxis)) continue;
            const QPointF z(px(q.x()), py(q.y(), s.rightAxis));
            if (s.ring) {
                p.setPen(QPen(s.color, 2));
                p.setBrush(Qt::NoBrush);
                p.drawEllipse(z, rad, rad);
                continue;
            }
            const bool faded = i < s.faded.size() && s.faded[i];
            QColor c = i < s.pointColor.size() && s.pointColor[i].isValid() ? s.pointColor[i] : s.color;
            if (faded) c.setAlphaF(0.3);
            p.setPen(QPen(c, 1.2));
            p.setBrush(faded ? QBrush(Qt::NoBrush) : QBrush(c));
            p.drawEllipse(z, rad, rad);
            if (i < s.flagged.size() && s.flagged[i]) {
                p.setPen(QPen(bad, 1.6));
                p.setBrush(Qt::NoBrush);
                p.drawEllipse(z, rad + 3, rad + 3);
            }
        }
    }
    if (m_bandOn && std::isfinite(m_bandLo) && std::isfinite(m_bandHi)) {   // green bar with brackets on the y axis
        const QRectF r = area();
        const double y0 = py(m_bandHi), y1 = py(m_bandLo);
        QColor g = Theme::current().green;
        QColor fill = g;
        fill.setAlpha(70);
        p.fillRect(QRectF(r.left() + 1, y0, 8, y1 - y0), fill);
        QColor shade = g;
        shade.setAlpha(18);
        p.fillRect(QRectF(r.left() + 9, y0, r.width() - 9, y1 - y0), shade);
        p.setPen(QPen(g, 2));
        p.drawLine(QPointF(r.left() + 1, y0), QPointF(r.left() + 16, y0));
        p.drawLine(QPointF(r.left() + 1, y1), QPointF(r.left() + 16, y1));
        p.drawLine(QPointF(r.left() + 1, y0), QPointF(r.left() + 1, y1));
        if (!m_bandTip.isEmpty()) {
            p.setFont(Theme::ui(11));
            p.drawText(QPointF(r.left() + 20, y0 - 4), m_bandTip);
        }
    }
    if (m_boxing) {
        p.setPen(QPen(Theme::current().accent, 1, Qt::DashLine));
        QColor f = Theme::current().accent;
        f.setAlpha(30);
        p.setBrush(f);
        p.drawRect(QRectF(m_boxFrom, m_mouse).normalized());
        p.setBrush(Qt::NoBrush);
    }
    bool latestHidden = false;   // the latest point of a hidden series is hidden with it
    for (const Series &s : m_s)
        latestHidden |= !s.pts.isEmpty() && s.pts.last() == m_latest && m_hidden.contains(s.label);
    if (m_latestOn && usable(m_latest) && !latestHidden) {   // the latest point, on top of everything
        const QPointF z(px(m_latest.x()), py(m_latest.y(), m_latestRight));
        p.setPen(QPen(QColor(230, 40, 40), 2.2));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(z, 7, 7);
    }
    p.setClipping(false);
    // legend on a box, where no curve is (legend())
    const Legend leg = legend();
    const QPointF lo = leg.at;
    if (!leg.entries.isEmpty()) {
        QColor box = bg;
        box.setAlphaF(0.88);
        p.setPen(Qt::NoPen);
        p.setBrush(box);
        p.drawRoundedRect(QRectF(lo.x() + 4, lo.y() + 3, leg.size.width() - 4, leg.size.height() - 8), 3, 3);
    }
    m_legendHits.clear();
    for (const Legend::Entry &e : leg.entries) {
        const Series &s = *e.s;
        const int lx = int(lo.x()) + 10 + e.at.x(), ly = int(lo.y()) + e.at.y();
        const bool hidden = m_hidden.contains(s.label);
        m_legendHits.push_back({QRectF(lx - 4, ly + 3, p.fontMetrics().horizontalAdvance(s.label) + 34, 22), s.label});
        p.setOpacity(hidden ? 0.3 : 1.0);   // a hidden series: its entry faint (click it again to show it)
        p.setPen(QPen(s.color, 2));
        if (!s.legendColors.isEmpty()) {   // a colour scale: its colours as dots, first to last
            p.setPen(Qt::NoPen);
            const int nc = int(s.legendColors.size());
            for (int c = 0; c < nc; ++c) {
                p.setBrush(s.legendColors[c]);
                p.drawEllipse(QPointF(lx + 3 + (nc > 1 ? 12.0 * c / (nc - 1) : 6), ly + 14), 2.6, 2.6);
            }
        } else if (s.line) p.drawLine(lx, ly + 14, lx + 18, ly + 14);
        else if (s.ring) {
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(QPointF(lx + 9, ly + 14), 4.5, 4.5);
        } else {
            p.setBrush(s.color);
            p.drawEllipse(QPointF(lx + 9, ly + 14), 3.2, 3.2);
        }
        p.setPen(muted);
        // a single entry wider than the plot: shortened, not cut
        const int room = std::max(20, int(r.right()) - (lx + 24) - 4);
        p.drawText(lx + 24, ly + 19, p.fontMetrics().elidedText(s.label, Qt::ElideRight, room));
        p.setOpacity(1.0);
    }
    // readout
    if (r.contains(m_mouse)) {
        double best = 30;
        QString read;
        for (const Series &s : m_s) {
            if (!s.markers || m_hidden.contains(s.label)) continue;
            for (const QPointF &q : s.pts) {
                if (!usable(q, s.rightAxis)) continue;
                const double d = std::hypot(px(q.x()) - m_mouse.x(), py(q.y(), s.rightAxis) - m_mouse.y());
                if (d < best)
                    best = d, read = QStringLiteral("%1, %2").arg(m_cat.isEmpty() ? fmt(q.x()) : m_cat.value(int(std::lround(q.x()))), fmt(q.y()));
            }
        }
        if (!read.isEmpty()) {
            p.setPen(fg);
            p.drawText(QRectF(r.right() - 300, r.top() + 4, 294, 20), Qt::AlignRight, read);
        }
    }
    // zoomed: a button back to the automatic scale (a double-click does the same)
    m_resetRect = QRectF();
    if (m_view && m_interactive) {
        const QRectF r = area();
        p.setFont(Theme::ui(11, QFont::DemiBold));
        const QString t = QStringLiteral("Auto scale");
        const double w = p.fontMetrics().horizontalAdvance(t) + 16;
        m_resetRect = QRectF(r.right() - w - 4, r.bottom() - 26, w, 22);
        p.setPen(QPen(Theme::current().accent, 1));
        p.setBrush(Theme::current().panel);
        p.drawRoundedRect(m_resetRect, 6, 6);
        p.drawText(m_resetRect, Qt::AlignCenter, t);
        p.setBrush(Qt::NoBrush);
    }
}

void Plot::mouseMoveEvent(QMouseEvent *e) {
    if (m_dragging) {
        const QPointF delta = e->position() - m_mouse;
        const QRectF r = area();
        if (!delta.isNull()) {
            anchorView();
            auto &view = *m_view;
            const double y = delta.y() / r.height();
            view.primary.translate(-delta.x() * view.primary.width() / r.width(), y * view.primary.height());
            const double rightShift = y * (view.rightHi - view.rightLo);
            view.rightLo += rightShift;
            view.rightHi += rightShift;
        }
    }
    m_mouse = e->position();
    update();
}
void Plot::leaveEvent(QEvent *) {
    if (!m_dragging) m_mouse = QPointF(-1, -1);
    update();
}

void Plot::wheelEvent(QWheelEvent *e) {
    const QRectF r = area();
    // Shift turns the wheel sideways on some systems: either delta counts
    const int steps = e->angleDelta().y() != 0 ? e->angleDelta().y() : e->angleDelta().x();
    if (!m_interactive || !r.contains(e->position()) || steps == 0) {
        QWidget::wheelEvent(e);
        return;
    }
    anchorView();
    auto &view = *m_view;
    const auto &p = view.primary;
    const double factor = std::pow(0.8, steps / 120.0);
    // Ctrl: the x axis only; Shift: the y axis only; neither: both
    const bool onlyX = e->modifiers() & Qt::ControlModifier, onlyY = e->modifiers() & Qt::ShiftModifier;
    const double fx = onlyY ? 1 : factor, fy = onlyX ? 1 : factor;
    const double width = p.width() * fx, height = p.height() * fy;
    const double rightSpan = view.rightHi - view.rightLo, rightHeight = rightSpan * fy;
    const double x = (e->position().x() - r.left()) / r.width();
    const double y = (r.bottom() - e->position().y()) / r.height();
    const QRectF next(p.x() + x * (p.width() - width), p.y() + y * (p.height() - height), width, height);
    const double rightLo = view.rightLo + y * (rightSpan - rightHeight), rightHi = rightLo + rightHeight;
    if (std::isfinite(next.right()) && std::isfinite(next.bottom()) && std::isfinite(rightHi) &&
        next.right() > next.left() && next.bottom() > next.top() && rightHi > rightLo)
        view = {next, rightLo, rightHi};
    e->accept();
    update();
}

void Plot::zoomTo(double x0, double x1, double y0, double y1) {
    anchorView();
    const QRectF next(QPointF(tx(std::min(x0, x1)), ty(std::min(y0, y1))), QPointF(tx(std::max(x0, x1)), ty(std::max(y0, y1))));
    if (next.width() > 0 && next.height() > 0 && std::isfinite(next.right()) && std::isfinite(next.bottom())) {
        const double k0 = (next.top() - m_view->primary.top()) / m_view->primary.height();
        const double k1 = (next.bottom() - m_view->primary.top()) / m_view->primary.height();
        const double span = m_view->rightHi - m_view->rightLo;
        *m_view = {next, m_view->rightLo + k0 * span, m_view->rightLo + k1 * span};
    }
    update();
}

void Plot::mousePressEvent(QMouseEvent *e) {
    if (e->button() == Qt::LeftButton)   // a legend entry: hide or show that series
        for (const auto &h : m_legendHits)
            if (h.first.contains(e->position())) {
                if (!m_hidden.remove(h.second)) m_hidden.insert(h.second);
                update();
                return;
            }
    if (m_interactive && e->button() == Qt::LeftButton && m_view && m_resetRect.contains(e->position())) {
        resetView();
        return;
    }
    const bool box = e->button() == Qt::RightButton || (e->button() == Qt::LeftButton && (e->modifiers() & Qt::ShiftModifier));
    if (m_interactive && box && area().contains(e->position())) {
        m_boxing = true;
        m_boxFrom = m_mouse = e->position();
        setCursor(Qt::CrossCursor);
        return;
    }
    if (m_interactive && e->button() == Qt::LeftButton && area().contains(e->position())) {
        m_dragging = true;
        m_mouse = e->position();
        setCursor(Qt::ClosedHandCursor);
    } else {
        QWidget::mousePressEvent(e);
    }
}

void Plot::mouseReleaseEvent(QMouseEvent *e) {
    if (m_boxing) {
        m_boxing = false;
        unsetCursor();
        const QRectF r = area();
        const QRectF b = QRectF(m_boxFrom, e->position()).normalized().intersected(r);
        if (b.width() > 6 && b.height() > 6) {   // pixels to axis units, both y axes
            anchorView();
            auto &v = *m_view;
            auto ax = [&](double x) { return v.primary.left() + (x - r.left()) / r.width() * v.primary.width(); };
            auto ky = [&](double y) { return (r.bottom() - y) / r.height(); };
            const double rs = v.rightHi - v.rightLo;
            const double y0 = v.primary.top() + ky(b.bottom()) * v.primary.height(), y1 = v.primary.top() + ky(b.top()) * v.primary.height();
            v = {QRectF(QPointF(ax(b.left()), y0), QPointF(ax(b.right()), y1)), v.rightLo + ky(b.bottom()) * rs, v.rightLo + ky(b.top()) * rs};
        }
        update();
        return;
    }
    if (m_dragging && e->button() == Qt::LeftButton) {
        m_dragging = false;
        unsetCursor();
    } else {
        QWidget::mouseReleaseEvent(e);
    }
}

void Plot::mouseDoubleClickEvent(QMouseEvent *e) {
    if (m_interactive && e->button() == Qt::LeftButton && area().contains(e->position())) resetView();
    else QWidget::mouseDoubleClickEvent(e);
}

void Plot::setLatest(bool on, QPointF at, bool rightAxis) {
    m_latestOn = on;
    m_latest = at;
    m_latestRight = rightAxis;
    update();
}

namespace {
int g_points = -1;   // -1: not read yet
}

bool Plot::showPoints() {
    if (g_points < 0) g_points = QSettings().value(QStringLiteral("gui/showPoints"), false).toBool() ? 1 : 0;
    return g_points == 1;
}

void Plot::setShowPoints(bool on) {
    g_points = on ? 1 : 0;
    QSettings().setValue(QStringLiteral("gui/showPoints"), on);
    for (QWidget *w : QApplication::allWidgets())
        if (auto *pl = qobject_cast<Plot *>(w)) pl->update();
}
