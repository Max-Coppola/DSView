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

#include "rawdata.h"

#include <string.h>
#include <QMetaObject>
#include <libsigrok.h>

#include "../data/logicsnapshot.h"
#include "../data/dsosnapshot.h"
#include "../data/analogsnapshot.h"

namespace pv {
namespace remote {

RawDataJob::RawDataJob(const RawRequest &req, QObject *parent) :
    QObject(parent)
{
    _req = req;
}

RawDataJob::~RawDataJob()
{
    if (_thread.joinable())
        _thread.join();
}

uint64_t RawDataJob::payload_size(const RawRequest &req)
{
    uint64_t n = req.stop - req.start;
    uint64_t per_channel = n;

    if (req.mode == LOGIC)
        per_channel = (n + 7) / 8;
    else if (req.mode == ANALOG)
        per_channel = n * req.snapshot->get_unit_bytes();

    return per_channel * req.channels.size();
}

void RawDataJob::start()
{
    _thread = std::thread(&RawDataJob::run, this);
}

void RawDataJob::run()
{
    _result.fill(0, (int)payload_size(_req));

    if (_req.mode == LOGIC)
        build_logic();
    else if (_req.mode == DSO)
        build_dso();
    else
        build_analog();

    QMetaObject::invokeMethod(this, "on_thread_done", Qt::QueuedConnection);
}

void RawDataJob::on_thread_done()
{
    if (_thread.joinable())
        _thread.join();
    finished();
}

// Copies nbits bits, LSB first, from src (starting at bit sbit) to dst
// (starting at bit dbit). A NULL src is a block where every sample has the
// value constant. dst is zero-filled beforehand.
static void copy_bits(uint8_t *dst, uint64_t dbit, const uint8_t *src, uint64_t sbit,
                      uint64_t nbits, bool constant)
{
    if (src == NULL)
    {
        if (!constant)
            return;
        for (uint64_t i = 0; i < nbits; i++){
            uint64_t d = dbit + i;
            dst[d / 8] |= (uint8_t)(1 << (d % 8));
        }
        return;
    }

    uint64_t i = 0;

    if (dbit % 8 == sbit % 8)
    {
        // Head bits up to a byte boundary, whole bytes, tail bits.
        while (i < nbits && (dbit + i) % 8 != 0){
            if (src[(sbit + i) / 8] & (1 << ((sbit + i) % 8)))
                dst[(dbit + i) / 8] |= (uint8_t)(1 << ((dbit + i) % 8));
            i++;
        }
        uint64_t bytes = (nbits - i) / 8;
        if (bytes > 0){
            memcpy(dst + (dbit + i) / 8, src + (sbit + i) / 8, bytes);
            i += bytes * 8;
        }
    }

    for (; i < nbits; i++){
        if (src[(sbit + i) / 8] & (1 << ((sbit + i) % 8)))
            dst[(dbit + i) / 8] |= (uint8_t)(1 << ((dbit + i) % 8));
    }
}

void RawDataJob::build_logic()
{
    data::LogicSnapshot *snap = static_cast<data::LogicSnapshot*>(_req.snapshot);
    const uint64_t n = _req.stop - _req.start;
    const uint64_t bytes = (n + 7) / 8;
    const int blk_num = snap->get_block_num();
    uint8_t *out = (uint8_t*)_result.data();

    for (size_t c = 0; c < _req.channels.size(); c++)
    {
        uint8_t *dst = out + c * bytes;
        uint64_t pos = 0;

        for (int blk = 0; blk < blk_num && pos < _req.stop; blk++)
        {
            uint64_t samples = snap->get_block_size(blk) * 8;
            uint64_t a = qMax(_req.start, pos);
            uint64_t b = qMin(_req.stop, pos + samples);

            if (a < b){
                bool constant = false;
                const uint8_t *buf = snap->get_block_buf(blk, _req.channels[c], constant);
                copy_bits(dst, a - _req.start, buf, a - pos, b - a, constant);
            }
            pos += samples;
        }
    }
}

void RawDataJob::build_dso()
{
    data::DsoSnapshot *snap = static_cast<data::DsoSnapshot*>(_req.snapshot);
    const uint64_t n = _req.stop - _req.start;
    uint8_t *out = (uint8_t*)_result.data();

    for (size_t c = 0; c < _req.channels.size(); c++){
        const uint8_t *src = snap->get_samples(_req.start, _req.stop - 1, _req.channels[c]);
        memcpy(out + c * n, src, n);
    }
}

void RawDataJob::build_analog()
{
    data::AnalogSnapshot *snap = static_cast<data::AnalogSnapshot*>(_req.snapshot);
    const uint64_t n = _req.stop - _req.start;
    const uint64_t count = snap->get_sample_count();
    const uint64_t ring_start = snap->get_ring_start();
    const int unit = snap->get_unit_bytes();
    const int ch_num = snap->get_channel_num();
    const uint8_t *data = (const uint8_t*)snap->get_data();
    uint8_t *out = (uint8_t*)_result.data();

    for (size_t c = 0; c < _req.channels.size(); c++)
    {
        int order = snap->get_ch_order(_req.channels[c]);
        uint8_t *dst = out + c * n * unit;

        for (uint64_t i = 0; i < n; i++){
            uint64_t ring = (ring_start + _req.start + i) % count;
            memcpy(dst + i * unit, data + (ring * ch_num + order) * unit, unit);
        }
    }
}

} // namespace remote
} // namespace pv
