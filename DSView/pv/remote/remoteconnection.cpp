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

#include "remoteconnection.h"
#include "remotecontroller.h"
#include "commandregistry.h"
#include "../log.h"

#include <QMetaObject>

namespace pv {
namespace remote {

static const qint64 OutputHighWater = 1024 * 1024;
static const int    OutputChunk = 256 * 1024;

RemoteConnection::RemoteConnection(QIODevice *dev, const QString &peer, RemoteController *ctl) :
    QObject(ctl)
{
    _dev = dev;
    _peer = peer;
    _ctl = ctl;
    _skip = 0;
    _skip_line = false;
    _unit_index = 0;
    _in_message = false;
    _parse_error = 0;
    _suspended = false;
    _scheduled = false;
    _executing = false;
    _op_wait_query = false;
    _opc_armed = false;
    _esr = ESR_PON;
    _ese = 0;
    _sre = 0;
    _out_pos = 0;
    _closing = false;

    _data.format = DATA_RAW;
    _data.start = 0;
    _data.stop = 0;

    _dev->setParent(this);

    connect(_dev, SIGNAL(readyRead()), this, SLOT(on_ready_read()));
    connect(_dev, SIGNAL(bytesWritten(qint64)), this, SLOT(on_bytes_written()));
    connect(_dev, SIGNAL(disconnected()), this, SLOT(on_disconnected()));
}

//------------------------------------------------------------ status

void RemoteConnection::push_error(int code, const QString &detail)
{
    ScpiException e(code, detail);

    dsv_info("Remote %s: error %d, \"%s\"", _peer.toUtf8().data(), code,
             e.message().toUtf8().data());

    if (code <= -100 && code > -200)
        _esr |= ESR_CME;
    else if (code <= -200 && code > -300)
        _esr |= ESR_EXE;
    else if (code <= -300 && code > -400)
        _esr |= ESR_DDE;
    else if (code <= -400 && code > -500)
        _esr |= ESR_QYE;

    if ((int)_errors.size() >= ErrorQueueSize){
        _errors.back() = std::make_pair((int)SCPI_QUEUE_OVERFLOW, QString(scpi_error_text(SCPI_QUEUE_OVERFLOW)));
        return;
    }

    _errors.push_back(std::make_pair(code, e.message()));
}

bool RemoteConnection::pop_error(int &code, QString &message)
{
    if (_errors.empty()){
        code = 0;
        message = scpi_error_text(SCPI_NO_ERROR);
        return false;
    }

    code = _errors.front().first;
    message = _errors.front().second;
    _errors.pop_front();
    return true;
}

void RemoteConnection::clear_status()
{
    _errors.clear();
    _esr = 0;
    _opc_armed = false;
}

int RemoteConnection::take_esr()
{
    int v = _esr;
    _esr = 0;
    return v;
}

int RemoteConnection::stb() const
{
    int v = 0;
    if (!_errors.empty())
        v |= 1 << 2;            // EAV: error/event queue not empty
    if (_esr & _ese)
        v |= 1 << 5;            // ESB
    if (v & _sre)
        v |= 1 << 6;            // MSS
    return v;
}

void RemoteConnection::arm_opc()
{
    _opc_armed = true;
    operations_changed();
}

void RemoteConnection::wait_operations(std::shared_ptr<DeferredReply> reply, bool query)
{
    _op_wait = reply;
    _op_wait_query = query;
    operations_changed();
}

void RemoteConnection::operations_changed()
{
    if (_ctl->has_operations(this))
        return;

    if (_opc_armed){
        _opc_armed = false;
        _esr |= ESR_OPC;
    }

    if (_op_wait){
        std::shared_ptr<DeferredReply> r = _op_wait;
        _op_wait.reset();
        r->complete(_op_wait_query ? QByteArray("1") : QByteArray());
    }
}

//------------------------------------------------------------ input

void RemoteConnection::on_ready_read()
{
    QByteArray data = _dev->readAll();

    // The rest of a message that was too long: drop it up to its end.
    if (_skip > 0){
        int n = (int)qMin<qint64>(_skip, data.size());
        data.remove(0, n);
        _skip -= n;
    }
    if (_skip == 0 && _skip_line){
        int nl = data.indexOf('\n');
        if (nl < 0)
            return;
        data.remove(0, nl + 1);
        _skip_line = false;
    }

    _in.append(data);

    for (;;)
    {
        qint64 needed = 0;
        int end = find_message_end(_in, needed);

        if (end < 0){
            if (qMax<qint64>(_in.size(), needed) > MaxMessageBytes){
                push_error(SCPI_TOO_MUCH_DATA, "message too long");
                _skip = qMax<qint64>(needed - _in.size(), 0);
                _skip_line = true;
                _in.clear();
            }
            break;
        }

        QByteArray msg = _in.left(end);
        _in.remove(0, end + 1);

        while (msg.endsWith('\r'))
            msg.chop(1);

        if (!msg.trimmed().isEmpty())
            _messages.push_back(msg);
    }

    schedule();
}

void RemoteConnection::schedule()
{
    if (_scheduled || _closing)
        return;
    _scheduled = true;
    QMetaObject::invokeMethod(this, "process", Qt::QueuedConnection);
}

void RemoteConnection::process()
{
    _scheduled = false;

    // A command that ends up in a nested event loop (a modal dialog the
    // remote path did not avoid) must not let the next command run inside
    // it; that one runs once this returns.
    if (_executing)
        return;

    while (!_suspended && !_closing)
    {
        if (!_in_message)
        {
            if (_messages.empty())
                break;

            ParsedMessage parsed = parse_program_message(_messages.front());
            _messages.pop_front();

            _units = parsed.units;
            _parse_error = parsed.error;
            _parse_detail = parsed.error_detail;
            _unit_index = 0;
            _in_message = true;
            _path.clear();
            _responses.clear();
        }

        if (_unit_index >= _units.size()){
            finish_message();
            continue;
        }

        const ScpiUnit &unit = _units[_unit_index++];
        _executing = true;
        ExecResult res = _ctl->execute(this, unit, _path);
        _executing = false;

        if (!unit.common && !res.matched_nodes.isEmpty()){
            _path = res.matched_nodes;
            _path.removeLast();
        }

        if (res.replied)
            _responses.append(res.reply);

        if (res.deferred && !res.deferred->is_done()){
            _suspended = true;
            break;
        }
    }
}

void RemoteConnection::finish_message()
{
    _in_message = false;
    _units.clear();

    if (_parse_error != 0){
        push_error(_parse_error, _parse_detail);
        _parse_error = 0;
    }

    if (_responses.isEmpty())
        return;

    QByteArray out;
    for (int i = 0; i < _responses.size(); i++){
        if (i > 0)
            out.append(';');
        out.append(_responses[i]);
    }
    out.append('\n');
    _responses.clear();
    write(out);
}

void RemoteConnection::deferred_done(bool query, const QByteArray &response, int code, const QString &detail)
{
    if (code != SCPI_NO_ERROR)
        push_error(code, detail);
    else if (query)
        _responses.append(response);

    if (_suspended){
        _suspended = false;
        schedule();
    }
}

//------------------------------------------------------------ output

void RemoteConnection::write(const QByteArray &data)
{
    if (_closing)
        return;
    _out.append(data);
    flush_output();
}

void RemoteConnection::flush_output()
{
    while (_out_pos < _out.size() && _dev->bytesToWrite() < OutputHighWater)
    {
        int chunk = qMin(OutputChunk, _out.size() - _out_pos);
        qint64 n = _dev->write(_out.constData() + _out_pos, chunk);
        if (n <= 0){
            if (n < 0)
                close();
            return;
        }
        _out_pos += (int)n;
    }

    if (_out_pos >= _out.size()){
        _out.clear();
        _out_pos = 0;
    }
    else if (_out_pos > OutputHighWater && _out_pos > _out.size() / 2){
        _out.remove(0, _out_pos);
        _out_pos = 0;
    }
}

void RemoteConnection::on_bytes_written()
{
    flush_output();
}

void RemoteConnection::on_disconnected()
{
    if (_closing)
        return;
    _closing = true;
    closed(this);
}

void RemoteConnection::close()
{
    _dev->close();
    on_disconnected();
}

} // namespace remote
} // namespace pv
