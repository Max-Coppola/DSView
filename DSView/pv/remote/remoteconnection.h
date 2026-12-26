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

#ifndef DSVIEW_PV_REMOTE_REMOTECONNECTION_H
#define DSVIEW_PV_REMOTE_REMOTECONNECTION_H

#include <deque>
#include <memory>
#include <vector>
#include <QObject>
#include <QIODevice>
#include <QByteArray>
#include <QStringList>

#include "scpi.h"

namespace pv {
namespace remote {

class RemoteController;
class DeferredReply;

// Per-connection settings of the :DATA subsystem.
struct DataSettings
{
    int         format;     // DATA_RAW, DATA_CSV, DATA_VCD
    QList<int>  sources;    // channel indexes, empty = every enabled channel
    uint64_t    start;      // first sample
    uint64_t    stop;       // one past the last sample, 0 = end of capture
    QString     directory;  // :MMEMory:CDIRectory, empty = home directory
};

enum DataFormat
{
    DATA_RAW = 0,
    DATA_CSV,
    DATA_VCD,
};

// One client of the remote interface, over TCP or a local socket. It frames
// program messages, runs their units in order through the controller, keeps
// the IEEE 488.2 status registers and the error queue, and queues output.
class RemoteConnection : public QObject
{
    Q_OBJECT

public:
    // The largest program message a client may send (profiles are a few
    // kilobytes).
    static const int MaxMessageBytes = 16 * 1024 * 1024;
    static const int ErrorQueueSize = 32;

    // Standard event status register bits.
    enum {
        ESR_OPC = 1 << 0,
        ESR_QYE = 1 << 2,
        ESR_DDE = 1 << 3,
        ESR_EXE = 1 << 4,
        ESR_CME = 1 << 5,
        ESR_PON = 1 << 7,
    };

    RemoteConnection(QIODevice *dev, const QString &peer, RemoteController *ctl);

    inline const QString& peer() const{
        return _peer;
    }

    void push_error(int code, const QString &detail = QString());
    bool pop_error(int &code, QString &message);

    inline int error_count() const{
        return (int)_errors.size();
    }

    void clear_status();

    int take_esr();

    inline int ese() const{
        return _ese;
    }

    inline void set_ese(int v){
        _ese = v & 0xff;
    }

    inline int sre() const{
        return _sre;
    }

    inline void set_sre(int v){
        _sre = v & 0xbf;
    }

    int stb() const;

    // *OPC: set ESR bit 0 once the connection's pending operations end.
    void arm_opc();

    // *OPC? / *WAI: a deferred reply finished once the pending operations end.
    void wait_operations(std::shared_ptr<DeferredReply> reply, bool query);

    // Called by the controller when one of this connection's operations ends.
    void operations_changed();

    // Called by DeferredReply.
    void deferred_done(bool query, const QByteArray &response, int code, const QString &detail);

    inline DataSettings& data_settings(){
        return _data;
    }

    void close();

signals:
    void closed(RemoteConnection *conn);

private slots:
    void on_ready_read();
    void on_bytes_written();
    void on_disconnected();
    void process();

private:
    void schedule();
    void finish_message();
    void write(const QByteArray &data);
    void flush_output();

    QIODevice           *_dev;
    QString             _peer;
    RemoteController    *_ctl;

    QByteArray          _in;
    qint64              _skip;      // bytes still to drop of an oversized block
    bool                _skip_line; // then the rest of its message
    std::deque<QByteArray> _messages;

    // The program message being executed.
    std::vector<ScpiUnit> _units;
    size_t              _unit_index;
    bool                _in_message;
    int                 _parse_error;   // ended the message's parse, reported after its units
    QString             _parse_detail;
    QStringList         _path;
    QList<QByteArray>   _responses;

    bool                _suspended;
    bool                _scheduled;
    bool                _executing;
    std::shared_ptr<DeferredReply> _op_wait;
    bool                _op_wait_query;
    bool                _opc_armed;

    std::deque<std::pair<int, QString>> _errors;
    int                 _esr;
    int                 _ese;
    int                 _sre;

    QByteArray          _out;
    int                 _out_pos;
    DataSettings        _data;
    bool                _closing;
};

} // namespace remote
} // namespace pv

#endif // DSVIEW_PV_REMOTE_REMOTECONNECTION_H
