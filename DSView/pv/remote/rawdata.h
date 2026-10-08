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
#include <thread>
#include <vector>
#include <QObject>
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

// Builds the RAW payload of :DATA? on a worker thread:
//  LOGIC   per channel, ceil(n/8) bytes, sample k is bit k%8 of byte k/8
//  DSO     per channel, n bytes of 8-bit ADC codes
//  ANALOG  per channel, n samples of unit-size ADC codes (little endian)
// The caller keeps the capture from changing until finished().
class RawDataJob : public QObject
{
    Q_OBJECT

public:
    RawDataJob(const RawRequest &req, QObject *parent = NULL);
    ~RawDataJob();

    static uint64_t payload_size(const RawRequest &req);

    void start();

    inline QByteArray& result(){
        return _result;
    }

signals:
    void finished();

private slots:
    void on_thread_done();

private:
    void run();
    void build_logic();
    void build_dso();
    void build_analog();

    RawRequest      _req;
    QByteArray      _result;
    std::thread     _thread;
};

} // namespace remote
} // namespace pv

#endif // DSVIEW_PV_REMOTE_RAWDATA_H
