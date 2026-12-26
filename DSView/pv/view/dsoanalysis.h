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

#ifndef DSVIEW_PV_VIEW_DSOANALYSIS_H
#define DSVIEW_PV_VIEW_DSOANALYSIS_H

#include <stdint.h>
#include <vector>

// The analyses behind the DSO histogram and channel-to-channel dialogs,
// computed from a channel's current snapshot. The dialogs show them; the
// remote interface returns them.

namespace pv {
namespace view {

class DsoSignal;

struct DsoHistogramData
{
    static const int Bins = 128;

    bool                valid = false;      // false: disabled channel or no data
    uint64_t            samples = 0;        // samples analysed (at most 8 M)

    // Amplitude, in mV.
    double              vmin = 0;
    double              vmax = 0;
    double              vmean = 0;
    std::vector<double> value_bins;         // counts over vmin..vmax

    // Timing (rising edge to rising edge), in ns.
    uint64_t            edges = 0;
    bool                have_jitter = false; // needs at least 3 edges
    double              pmin = 0;
    double              pmax = 0;
    double              pmean = 0;
    double              rms_jitter = 0;
    double              pk_jitter = 0;
    std::vector<double> period_bins;        // counts over pmin..pmax
};

struct DsoChannelCompare
{
    bool    valid = false;      // false: a channel has no data
    double  period_a = 0;       // ns, 0 when not measurable
    double  period_b = 0;
    bool    have_delay = false; // rising edges, B relative to A
    double  delay = 0;          // ns
    bool    have_skew = false;  // falling edges
    double  skew = 0;           // ns
    bool    have_phase = false;
    double  phase = 0;          // degrees, (-180, 180]
};

// session_samplerate is used when the snapshot has no rate of its own.
DsoHistogramData dso_histogram(DsoSignal *sig, double session_samplerate);
DsoChannelCompare dso_compare(DsoSignal *a, DsoSignal *b, double session_samplerate);

} // namespace view
} // namespace pv

#endif // DSVIEW_PV_VIEW_DSOANALYSIS_H
