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

#ifndef DSVIEW_PV_REMOTE_RAWDATA_H
#define DSVIEW_PV_REMOTE_RAWDATA_H

#include <stdint.h>
#include <vector>
#include <QByteArray>

namespace pv {

namespace data {
class Snapshot;
}

namespace remote {

struct RawRequest
{
    int                 mode;       // LOGIC, DSO or ANALOG
    data::Snapshot      *snapshot;
    std::vector<int>    channels;   // channel indexes, in output order
    uint64_t            start;      // first sample
    uint64_t            stop;       // one past the last sample
};

// The RAW payload of :DATA?, and its size:
//  LOGIC   per channel, ceil(n/8) bytes, sample k is bit k%8 of byte k/8
//  DSO     per channel, n bytes of 8-bit ADC codes
//  ANALOG  per channel, n samples of unit-size ADC codes (little endian)
// raw_payload() can run on a worker thread while the capture does not change.
uint64_t raw_payload_size(const RawRequest &req);
QByteArray raw_payload(const RawRequest &req);

} // namespace remote
} // namespace pv

#endif // DSVIEW_PV_REMOTE_RAWDATA_H
