/*
 * This file is part of the DSView project.
 * DSView is based on PulseView.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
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

#include "dsoanalysis.h"

#include <math.h>
#include <algorithm>

#include "dsosignal.h"
#include "dsldial.h"
#include "../data/dsosnapshot.h"
#include "../data/dsoedgedetect.h"

using std::min;
using std::max;

namespace pv {
namespace view {

// Keeps the analysis responsive on very deep captures.
static const uint64_t MaxSamples = 8000000;

// Raw-sample -> millivolt factor, mirroring DsoSignal::get_voltage().
static double mv_per_code(DsoSignal *sig, data::DsoSnapshot *snap)
{
    const double k = snap->get_measure_voltage_factor(sig->get_index());
    const double data_scale = snap->get_data_scale(sig->get_index());
    const double vfactor = sig->get_vDial()->get_factor();
    const int vrect_h = sig->get_view_rect().height();
    return (vrect_h > 0) ? data_scale * k * vfactor * DS_CONF_DSO_VDIVS / vrect_h : 0.0;
}

// Prefer the snapshot's own sample rate (what the waveform painter uses):
// the session's capture-buffer rate can read back as 0 for the view buffer.
static double sample_ns(DsoSignal *sig, double session_samplerate)
{
    double samplerate = (sig->data() != NULL) ? sig->data()->samplerate() : 0.0;
    if (samplerate <= 0)
        samplerate = session_samplerate;
    return (samplerate > 0) ? 1e9 / samplerate : 0.0;
}

DsoHistogramData dso_histogram(DsoSignal *sig, double session_samplerate)
{
    DsoHistogramData h;

    if (sig == NULL || !sig->enabled())
        return h;

    data::DsoSnapshot *snap = sig->data();
    if (snap == NULL || snap->empty())
        return h;

    const uint64_t total = snap->get_sample_count();
    const uint8_t *buf = snap->get_samples(0, 0, sig->get_index());
    if (total < 2 || buf == NULL)
        return h;

    const int hw_offset = sig->get_hw_offset();
    const double vscale = mv_per_code(sig, snap);
    const uint64_t n = min<uint64_t>(total, MaxSamples);

    auto volt = [&](uint64_t i) -> double {
        return (hw_offset - (double)buf[i]) * vscale;
    };

    // Value (amplitude) histogram and statistics.
    double vmin = 1e300, vmax = -1e300, vsum = 0;
    for (uint64_t i = 0; i < n; i++) {
        const double v = volt(i);
        vmin = min(vmin, v);
        vmax = max(vmax, v);
        vsum += v;
    }
    const double vspan = (vmax > vmin) ? (vmax - vmin) : 1.0;

    h.value_bins.assign(DsoHistogramData::Bins, 0.0);
    for (uint64_t i = 0; i < n; i++) {
        int b = (int)((volt(i) - vmin) / vspan * (DsoHistogramData::Bins - 1));
        b = max(0, min(DsoHistogramData::Bins - 1, b));
        h.value_bins[b] += 1.0;
    }

    h.valid = true;
    h.samples = n;
    h.vmin = vmin;
    h.vmax = vmax;
    h.vmean = vsum / n;

    // Timing (jitter) histogram. Edges are found on the raw ADC samples,
    // which keeps it independent of the voltage scaling.
    const double dt_ns = sample_ns(sig, session_samplerate);
    const data::DsoEdgeSet edge_set = data::dso_detect_edges(
        n, [&](uint64_t i) -> double { return (double)buf[i]; });
    const std::vector<uint64_t> &edges = edge_set.rising;

    h.edges = edges.size();

    if (edges.size() >= 3 && dt_ns > 0)
    {
        std::vector<double> periods;
        periods.reserve(edges.size() - 1);
        for (size_t e = 1; e < edges.size(); e++)
            periods.push_back((edges[e] - edges[e - 1]) * dt_ns);

        double pmin = 1e300, pmax = -1e300, psum = 0;
        for (double p : periods) {
            pmin = min(pmin, p);
            pmax = max(pmax, p);
            psum += p;
        }
        const double pmean = psum / periods.size();
        double var = 0;
        for (double p : periods)
            var += (p - pmean) * (p - pmean);

        h.period_bins.assign(DsoHistogramData::Bins, 0.0);
        const double pspan = (pmax > pmin) ? (pmax - pmin) : 1.0;
        for (double p : periods) {
            int b = (int)((p - pmin) / pspan * (DsoHistogramData::Bins - 1));
            b = max(0, min(DsoHistogramData::Bins - 1, b));
            h.period_bins[b] += 1.0;
        }

        h.have_jitter = true;
        h.pmin = pmin;
        h.pmax = pmax;
        h.pmean = pmean;
        h.rms_jitter = sqrt(var / periods.size());
        h.pk_jitter = pmax - pmin;
    }

    return h;
}

namespace {

// Threshold-crossing edges of one channel in ns, and the mean period.
struct EdgeInfo
{
    bool                valid = false;
    std::vector<double> rising;
    std::vector<double> falling;
    double              period = 0.0;  // mean rising-to-rising
};

EdgeInfo extract_edges(DsoSignal *sig, double dt_ns)
{
    EdgeInfo info;

    if (sig == NULL || !sig->enabled() || dt_ns <= 0)
        return info;

    data::DsoSnapshot *snap = sig->data();
    if (snap == NULL || snap->empty())
        return info;

    const uint64_t total = snap->get_sample_count();
    const uint8_t *buf = snap->get_samples(0, 0, sig->get_index());
    if (total < 2 || buf == NULL)
        return info;

    const int hw_offset = sig->get_hw_offset();
    const double vscale = mv_per_code(sig, snap);
    const uint64_t n = min<uint64_t>(total, MaxSamples);

    auto volt = [&](uint64_t i) -> double {
        return (hw_offset - (double)buf[i]) * vscale;
    };

    const data::DsoEdgeSet edge_set = data::dso_detect_edges(n, volt);

    info.rising.reserve(edge_set.rising.size());
    for (uint64_t idx : edge_set.rising)
        info.rising.push_back(idx * dt_ns);
    info.falling.reserve(edge_set.falling.size());
    for (uint64_t idx : edge_set.falling)
        info.falling.push_back(idx * dt_ns);

    if (info.rising.size() >= 2) {
        double sum = 0;
        for (size_t e = 1; e < info.rising.size(); e++)
            sum += info.rising[e] - info.rising[e - 1];
        info.period = sum / (info.rising.size() - 1);
    }

    info.valid = true;
    return info;
}

// Mean signed delay (ns) from A's edges to B's nearest edges, wrapped into
// (-period/2, +period/2] so it reads as the shift within a cycle.
bool mean_delay(const std::vector<double> &ea, const std::vector<double> &eb,
                double period, double &out_ns)
{
    if (ea.empty() || eb.empty() || period <= 0)
        return false;

    double sum = 0;
    int cnt = 0;
    for (double ta : ea) {
        auto it = std::lower_bound(eb.begin(), eb.end(), ta);
        double best = 0;
        bool have = false;
        if (it != eb.end()) {
            best = *it - ta;
            have = true;
        }
        if (it != eb.begin()) {
            const double d = *(it - 1) - ta;
            if (!have || fabs(d) < fabs(best)) {
                best = d;
                have = true;
            }
        }
        if (!have)
            continue;

        while (best > period / 2)  best -= period;
        while (best <= -period / 2) best += period;

        sum += best;
        cnt++;
    }

    if (cnt == 0)
        return false;

    out_ns = sum / cnt;
    return true;
}

} // namespace

DsoChannelCompare dso_compare(DsoSignal *a, DsoSignal *b, double session_samplerate)
{
    DsoChannelCompare c;

    if (a == NULL || b == NULL)
        return c;

    const double dt_ns = sample_ns(a, session_samplerate);
    EdgeInfo ea = extract_edges(a, dt_ns);
    EdgeInfo eb = extract_edges(b, dt_ns);

    if (!ea.valid || !eb.valid)
        return c;

    c.valid = true;
    c.period_a = ea.period;
    c.period_b = eb.period;

    // The first channel's period is the reference for the phase.
    const double period = ea.period;
    c.have_delay = mean_delay(ea.rising, eb.rising, period, c.delay);
    c.have_skew = mean_delay(ea.falling, eb.falling, period, c.skew);

    if (c.have_delay && period > 0) {
        double deg = c.delay / period * 360.0;
        while (deg > 180)  deg -= 360;
        while (deg <= -180) deg += 360;
        c.have_phase = true;
        c.phase = deg;
    }

    return c;
}

} // namespace view
} // namespace pv
