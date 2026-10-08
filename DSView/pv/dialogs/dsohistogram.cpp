/*
 * This file is part of the DSView project.
 * DSView is based on PulseView.
 *
 * Copyright (C) 2026 Schildkroet
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301 USA
 */

#include "dsohistogram.h"

#include <math.h>
#include <algorithm>
#include <vector>

#include <QPainter>
#include <QFormLayout>

#include "../sigsession.h"
#include "../view/dsosignal.h"
#include "../data/dsosnapshot.h"
#include "../view/dsoanalysis.h"
#include "../ui/langresource.h"

using namespace std;

namespace pv {
namespace dialogs {

//------------------------------------------------------------------- HistogramPlot

HistogramPlot::HistogramPlot(QWidget *parent) :
    QWidget(parent),
    _x_min(0),
    _x_max(0),
    _has_mean(false),
    _mean_value(0.0)
{
    setMinimumHeight(150);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void HistogramPlot::set_data(const QVector<double> &bins, double x_min,
                             double x_max, const QString &x_unit,
                             const QString &title, bool has_mean,
                             double mean_value)
{
    _bins = bins;
    _x_min = x_min;
    _x_max = x_max;
    _x_unit = x_unit;
    _title = title;
    _has_mean = has_mean;
    _mean_value = mean_value;
    update();
}

void HistogramPlot::clear_data()
{
    _bins.clear();
    update();
}

QString HistogramPlot::fmt_value(double v) const
{
    return QString::number(v, 'f', 2) + " " + _x_unit;
}

void HistogramPlot::paintEvent(QPaintEvent *event)
{
    (void)event;

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, false);

    QColor fore(palette().color(foregroundRole()));
    QColor bar = fore;
    bar.setAlpha(160);

    // Size the title and axis-label bands to the actual font so they are never
    // clipped (the UI font can be larger, e.g. in the German translation).
    const int text_h = p.fontMetrics().height();

    const int left = 4;
    const int right = width() - 4;
    const int top = text_h + 4;                 // room for the title
    const int bottom = height() - text_h - 4;   // room for the axis labels

    // Title.
    p.setPen(fore);
    p.drawText(QRect(left, 0, right - left, top),
               Qt::AlignLeft | Qt::AlignVCenter, _title);

    if (bottom - top < 4)
        return;

    // Plot frame.
    p.setPen(QPen(fore, 1));
    p.drawRect(QRect(left, top, right - left, bottom - top));

    if (_bins.isEmpty()) {
        p.drawText(QRect(left, top, right - left, bottom - top),
                   Qt::AlignCenter, "--");
        return;
    }

    double peak = 0;
    for (double v : _bins)
        peak = max(peak, v);
    if (peak <= 0)
        peak = 1;

    const int plot_w = right - left;
    const int plot_h = bottom - top;
    const int n = _bins.size();

    // Gridlines (drawn under the bars): 3 horizontal divisions (25/50/75% of
    // the peak count) and vertical divisions at the same 25/50/75% x
    // fractions, so a bar's height and position can be read off against a
    // scale instead of guessed against bare min/max endpoints.
    QColor grid = fore;
    grid.setAlpha(45);
    p.setPen(QPen(grid, 1, Qt::DotLine));
    for (int k = 1; k <= 3; k++) {
        const int gy = bottom - (int)(plot_h * (k / 4.0));
        p.drawLine(left + 1, gy, right - 1, gy);
        const int gx = left + (int)(plot_w * (k / 4.0));
        p.drawLine(gx, top + 1, gx, bottom - 1);
    }

    p.setPen(Qt::NoPen);
    p.setBrush(bar);
    for (int i = 0; i < n; i++) {
        const int x0 = left + (int)((double)i / n * plot_w);
        const int x1 = left + (int)((double)(i + 1) / n * plot_w);
        const int h = (int)(_bins[i] / peak * (plot_h - 1));
        if (h > 0)
            p.fillRect(QRect(x0, bottom - h, max(1, x1 - x0 - 1), h), bar);
    }

    // Mean marker: a dashed vertical line plus a small label, so it is easy
    // to see at a glance how the distribution sits relative to its average.
    if (_has_mean && _x_max > _x_min) {
        const double rate = (_mean_value - _x_min) / (_x_max - _x_min);
        if (rate >= 0.0 && rate <= 1.0) {
            QColor accent = palette().color(QPalette::Highlight);
            const int mx = left + (int)(rate * plot_w);
            p.setPen(QPen(accent, 1, Qt::DashLine));
            p.drawLine(mx, top + 1, mx, bottom - 1);

            p.setPen(accent);
            const QString mean_str = "Mean " + fmt_value(_mean_value);
            const int label_w = p.fontMetrics().horizontalAdvance(mean_str);
            // Keep the label inside the frame regardless of which side the
            // marker falls on.
            int label_x = mx + 3;
            if (label_x + label_w > right)
                label_x = mx - 3 - label_w;
            p.drawText(QRect(label_x, top + 2, label_w, text_h), mean_str);
        }
    }

    // Axis annotations, in the band below the frame: min/mid/max values
    // matching the vertical gridlines above, plus the peak bin count inside
    // the frame's top-right corner so bar heights read against a real scale
    // rather than only relative to each other.
    p.setPen(fore);
    p.drawText(QRect(left, bottom, plot_w, height() - bottom),
               Qt::AlignLeft | Qt::AlignVCenter, fmt_value(_x_min));
    p.drawText(QRect(left, bottom, plot_w, height() - bottom),
               Qt::AlignHCenter | Qt::AlignVCenter,
               fmt_value((_x_min + _x_max) / 2.0));
    p.drawText(QRect(left, bottom, plot_w, height() - bottom),
               Qt::AlignRight | Qt::AlignVCenter, fmt_value(_x_max));

    QColor peak_fore = fore;
    peak_fore.setAlpha(180);
    p.setPen(peak_fore);
    p.drawText(QRect(left, top + 2, plot_w - 4, text_h),
               Qt::AlignRight | Qt::AlignVCenter,
               "n=" + QString::number((qulonglong)peak));
}

//------------------------------------------------------------------- DsoHistogram

DsoHistogram::DsoHistogram(SigSession *session, QWidget *parent) :
    DSDialog(parent),
    _session(session),
    _button_box(QDialogButtonBox::Close, Qt::Horizontal, this)
{
    setMinimumSize(552, 460);

    _ch_combobox = new DsComboBox(this);
    for (auto s : _session->get_signals()) {
        if (s->signal_type() == SR_CHANNEL_DSO) {
            view::DsoSignal *dsoSig = (view::DsoSignal*)s;
            _ch_combobox->addItem(dsoSig->get_name(),
                                  QVariant::fromValue(dsoSig->get_index()));
        }
    }

    _value_plot = new HistogramPlot(this);
    _time_plot = new HistogramPlot(this);

    _stats_label = new QLabel(this);
    _stats_label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    _stats_label->setWordWrap(true);
    _stats_label->setTextFormat(Qt::RichText);

    // Voltage unit selector (values are computed in mV internally).
    _unit_combobox = new DsComboBox(this);
    _unit_combobox->addItem("mV", QVariant::fromValue(1.0));
    _unit_combobox->addItem("V",  QVariant::fromValue(0.001));
    // DsComboBox forces AdjustToContents, which makes setMinimumWidth() a
    // no-op; size it by a minimum contents length instead so the item text
    // (plus the drop-down arrow) is not cropped.
    _unit_combobox->setSizeAdjustPolicy(
        QComboBox::AdjustToMinimumContentsLengthWithIcon);
    _unit_combobox->setMinimumContentsLength(5);

    QLabel *ch_label = new QLabel(
        L_S(STR_PAGE_DLG, S_ID(IDS_DLG_CHANNEL), "Channel"), this);
    QLabel *unit_label = new QLabel(
        L_S(STR_PAGE_DLG, S_ID(IDS_DLG_UNIT), "Unit"), this);
    QHBoxLayout *ch_layout = new QHBoxLayout();
    ch_layout->addWidget(ch_label);
    ch_layout->addWidget(_ch_combobox);
    ch_layout->addStretch(1);
    ch_layout->addWidget(unit_label);
    ch_layout->addWidget(_unit_combobox);

    _layout = new QVBoxLayout();
    _layout->addLayout(ch_layout);
    _layout->addWidget(_value_plot, 1);
    _layout->addWidget(_time_plot, 1);
    _layout->addWidget(_stats_label);
    _layout->addWidget(&_button_box);

    layout()->addLayout(_layout);
    setTitle(L_S(STR_PAGE_DLG, S_ID(IDS_DLG_HISTOGRAM), "Histogram / Jitter"));

    connect(&_button_box, SIGNAL(rejected()), this, SLOT(reject()));
    connect(&_button_box, SIGNAL(accepted()), this, SLOT(accept()));
    connect(_ch_combobox, SIGNAL(currentIndexChanged(int)),
            this, SLOT(on_channel_changed(int)));
    connect(_unit_combobox, SIGNAL(currentIndexChanged(int)),
            this, SLOT(on_channel_changed(int)));

    compute();
}

DsoHistogram::~DsoHistogram()
{
}

void DsoHistogram::on_channel_changed(int index)
{
    (void)index;
    compute();
}

// Format a time interval given in nanoseconds.
static QString fmt_time_ns(double t_ns)
{
    const double a = fabs(t_ns);
    if (a >= 1e9)
        return QString::number(t_ns / 1e9, 'f', 3) + " s";
    if (a >= 1e6)
        return QString::number(t_ns / 1e6, 'f', 3) + " ms";
    if (a >= 1e3)
        return QString::number(t_ns / 1e3, 'f', 3) + " us";
    return QString::number(t_ns, 'f', 2) + " ns";
}

static QString fmt_freq_hz(double f_hz)
{
    const double a = fabs(f_hz);
    if (a >= 1e6)
        return QString::number(f_hz / 1e6, 'f', 3) + " MHz";
    if (a >= 1e3)
        return QString::number(f_hz / 1e3, 'f', 3) + " kHz";
    return QString::number(f_hz, 'f', 2) + " Hz";
}

void DsoHistogram::compute()
{
    _value_plot->clear_data();
    _time_plot->clear_data();

    int index = -1;
    if (_ch_combobox->count() > 0)
        index = _ch_combobox->itemData(_ch_combobox->currentIndex()).toInt();

    view::DsoSignal *dsoSig = NULL;
    for (auto s : _session->get_signals()) {
        if (s->signal_type() == SR_CHANNEL_DSO) {
            view::DsoSignal *d = (view::DsoSignal*)s;
            if (d->get_index() == index) {
                dsoSig = d;
                break;
            }
        }
    }

    if (dsoSig == NULL || !dsoSig->enabled()) {
        _stats_label->setText(
            L_S(STR_PAGE_DLG, S_ID(IDS_DLG_HIST_NO_CHANNEL),
                "No enabled DSO channel selected."));
        return;
    }

    const view::DsoHistogram h = view::dso_histogram(dsoSig, _session->cur_snap_samplerate());
    if (!h.valid) {
        _stats_label->setText(
            L_S(STR_PAGE_DLG, S_ID(IDS_DLG_HIST_NO_DATA),
                "No captured data. Run an acquisition first."));
        return;
    }

    // Selected display unit (values are computed in mV): factor + precision.
    const double vfac = _unit_combobox->itemData(
        _unit_combobox->currentIndex()).toDouble();
    const QString vunit = _unit_combobox->currentText();
    const int vprec = (vfac < 1.0) ? 4 : 2;   // more decimals when showing V

    _value_plot->set_data(QVector<double>(h.value_bins.begin(), h.value_bins.end()),
        h.vmin * vfac, h.vmax * vfac, vunit,
        L_S(STR_PAGE_DLG, S_ID(IDS_DLG_HIST_VALUE), "Value distribution"),
        true, h.vmean * vfac);

    // Build the statistics as a two-column table (metric | value) so the
    // amplitude and timing figures line up and read cleanly.
    auto row = [](const QString &k, const QString &v) {
        return QString("<tr><td>%1</td>"
                       "<td align='right'>%2</td></tr>").arg(k).arg(v);
    };
    auto sep = []() {
        return QString("<tr><td colspan='2'><hr/></td></tr>");
    };

    auto vstr = [&](double mv_value) {
        return QString::number(mv_value * vfac, 'f', vprec) + " " + vunit;
    };

    QString stats = "<table width='100%' cellspacing='4'>";
    stats += row(L_S(STR_PAGE_DLG, S_ID(IDS_DLG_CHANNEL), "Channel"),
                 "CH" + dsoSig->get_name());
    stats += row("Samples", QString::number(h.samples));
    stats += sep();
    stats += row("Vmax", vstr(h.vmax));
    stats += row("Vmin", vstr(h.vmin));
    stats += row("Vpp",  vstr(h.vmax - h.vmin));
    stats += row("Vmean", vstr(h.vmean));

    if (h.have_jitter) {
        _time_plot->set_data(QVector<double>(h.period_bins.begin(), h.period_bins.end()),
            h.pmin, h.pmax, "ns",
            L_S(STR_PAGE_DLG, S_ID(IDS_DLG_HIST_PERIOD),
                "Period distribution (jitter)"),
            true, h.pmean);

        stats += sep();
        stats += row("Edges", QString::number((qulonglong)h.edges));
        stats += row("Mean period", fmt_time_ns(h.pmean));
        stats += row("Frequency", fmt_freq_hz(1e9 / h.pmean));
        stats += row("RMS jitter", fmt_time_ns(h.rms_jitter));
        stats += row("Pk-pk jitter", fmt_time_ns(h.pk_jitter));
    } else {
        stats += sep();
        stats += QString("<tr><td colspan='2'>%1</td></tr>").arg(
            L_S(STR_PAGE_DLG, S_ID(IDS_DLG_HIST_NO_JITTER),
                "Not enough edges for jitter analysis."));
        stats += row("Edges found", QString::number((qulonglong)h.edges));
    }

    stats += "</table>";
    _stats_label->setText(stats);
}

} // namespace dialogs
} // namespace pv
