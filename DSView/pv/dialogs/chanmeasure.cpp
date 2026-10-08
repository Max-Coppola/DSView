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

#include "chanmeasure.h"

#include <math.h>
#include <algorithm>
#include <vector>

#include <QFormLayout>
#include <QHBoxLayout>

#include "../sigsession.h"
#include "../view/dsosignal.h"
#include "../data/dsosnapshot.h"
#include "../view/dsoanalysis.h"
#include "../ui/langresource.h"

using namespace std;

namespace pv {
namespace dialogs {

namespace {

QString fmt_time_ns(double t_ns)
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

QString fmt_freq_hz(double f_hz)
{
    const double a = fabs(f_hz);
    if (a >= 1e6)
        return QString::number(f_hz / 1e6, 'f', 3) + " MHz";
    if (a >= 1e3)
        return QString::number(f_hz / 1e3, 'f', 3) + " kHz";
    return QString::number(f_hz, 'f', 2) + " Hz";
}

} // namespace

DsoChannelMeasure::DsoChannelMeasure(SigSession *session, QWidget *parent) :
    DSDialog(parent),
    _session(session),
    _button_box(QDialogButtonBox::Close, Qt::Horizontal, this)
{
    setMinimumSize(380, 260);

    _srcA_combobox = new DsComboBox(this);
    _srcB_combobox = new DsComboBox(this);
    for (auto s : _session->get_signals()) {
        if (s->signal_type() == SR_CHANNEL_DSO) {
            view::DsoSignal *dsoSig = (view::DsoSignal*)s;
            _srcA_combobox->addItem(dsoSig->get_name(),
                                    QVariant::fromValue(dsoSig->get_index()));
            _srcB_combobox->addItem(dsoSig->get_name(),
                                    QVariant::fromValue(dsoSig->get_index()));
        }
    }
    // Default the 2nd source to a different channel when possible.
    if (_srcB_combobox->count() > 1)
        _srcB_combobox->setCurrentIndex(1);

    _result_label = new QLabel(this);
    _result_label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    _result_label->setWordWrap(true);
    _result_label->setAlignment(Qt::AlignTop | Qt::AlignLeft);

    QFormLayout *src_layout = new QFormLayout();
    src_layout->addRow(
        L_S(STR_PAGE_DLG, S_ID(IDS_DLG_1ST_SOURCE), "1st Source"), _srcA_combobox);
    src_layout->addRow(
        L_S(STR_PAGE_DLG, S_ID(IDS_DLG_2ST_SOURCE), "2st Source"), _srcB_combobox);

    _layout = new QVBoxLayout();
    _layout->addLayout(src_layout);
    _layout->addWidget(_result_label, 1);
    _layout->addWidget(&_button_box);

    layout()->addLayout(_layout);
    setTitle(L_S(STR_PAGE_DLG, S_ID(IDS_DLG_CH_MEASURE),
                 "Channel-to-channel measure"));

    connect(&_button_box, SIGNAL(rejected()), this, SLOT(reject()));
    connect(&_button_box, SIGNAL(accepted()), this, SLOT(accept()));
    connect(_srcA_combobox, SIGNAL(currentIndexChanged(int)),
            this, SLOT(on_source_changed(int)));
    connect(_srcB_combobox, SIGNAL(currentIndexChanged(int)),
            this, SLOT(on_source_changed(int)));

    compute();
}

DsoChannelMeasure::~DsoChannelMeasure()
{
}

void DsoChannelMeasure::on_source_changed(int index)
{
    (void)index;
    compute();
}

void DsoChannelMeasure::compute()
{
    const int idxA = (_srcA_combobox->count() > 0)
        ? _srcA_combobox->itemData(_srcA_combobox->currentIndex()).toInt() : -1;
    const int idxB = (_srcB_combobox->count() > 0)
        ? _srcB_combobox->itemData(_srcB_combobox->currentIndex()).toInt() : -1;

    view::DsoSignal *sigA = NULL;
    view::DsoSignal *sigB = NULL;
    for (auto s : _session->get_signals()) {
        if (s->signal_type() == SR_CHANNEL_DSO) {
            view::DsoSignal *d = (view::DsoSignal*)s;
            if (d->get_index() == idxA) sigA = d;
            if (d->get_index() == idxB) sigB = d;
        }
    }

    if (sigA == NULL || sigB == NULL) {
        _result_label->setText(
            L_S(STR_PAGE_DLG, S_ID(IDS_DLG_CH_NEED_TWO),
                "Select two DSO channels."));
        return;
    }
    if (sigA == sigB) {
        _result_label->setText(
            L_S(STR_PAGE_DLG, S_ID(IDS_DLG_CH_NEED_DIFF),
                "Select two different channels."));
        return;
    }

    const view::DsoChannelCompare c = view::dso_compare(sigA, sigB, _session->cur_snap_samplerate());

    if (!c.valid) {
        _result_label->setText(
            L_S(STR_PAGE_DLG, S_ID(IDS_DLG_HIST_NO_DATA),
                "No captured data. Run an acquisition first."));
        return;
    }

    QString text;
    const QString none = "--";

    const QString freqA = (c.period_a > 0)
        ? fmt_freq_hz(1e9 / c.period_a) : none;
    const QString freqB = (c.period_b > 0)
        ? fmt_freq_hz(1e9 / c.period_b) : none;

    text += QString("Freq %1: %2\n").arg(sigA->get_name()).arg(freqA);
    text += QString("Freq %1: %2\n\n").arg(sigB->get_name()).arg(freqB);

    text += QString("%1: %2\n")
                .arg(L_S(STR_PAGE_DLG, S_ID(IDS_DLG_CH_DELAY), "Delay (rise)"))
                .arg(c.have_delay ? fmt_time_ns(c.delay) : none);
    text += QString("%1: %2\n")
                .arg(L_S(STR_PAGE_DLG, S_ID(IDS_DLG_CH_SKEW), "Skew (fall)"))
                .arg(c.have_skew ? fmt_time_ns(c.skew) : none);

    const QString phase = c.have_phase ? QString::number(c.phase, 'f', 2) + " °" : none;
    text += QString("%1: %2")
                .arg(L_S(STR_PAGE_DLG, S_ID(IDS_DLG_CH_PHASE), "Phase"))
                .arg(phase);

    _result_label->setText(text);
}

} // namespace dialogs
} // namespace pv
