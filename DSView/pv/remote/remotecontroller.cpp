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

#include "remotecontroller.h"
#include "remoteconnection.h"
#include "remoteserver.h"
#include "commands.h"

#include <QApplication>
#include <QFileInfo>
#include <QTimer>
#include <QWidget>
#include <QDockWidget>
#include <algorithm>

#include "../sigsession.h"
#include "../deviceagent.h"
#include "../toolbars/samplingbar.h"
#include "../toolbars/trigbar.h"
#include "../toolbars/filebar.h"
#include "../view/view.h"
#include "../dock/triggerdock.h"
#include "../dock/dsotriggerdock.h"
#include "../dock/protocoldock.h"
#include "../dock/measuredock.h"
#include "../dock/searchdock.h"
#include "../log.h"

namespace pv {
namespace remote {

RemoteController::RemoteController(const AppHandles &app, QObject *parent) :
    QObject(parent)
{
    _app = app;
    _server = new RemoteServer(this);
    _next_op_id = 1;
    _next_job_id = 1;
    _gui_block = 0;
    _rw_lock_owner = NULL;
    _failure_reported = false;
    _capture_stopped = false;

    connect(_server, SIGNAL(new_connection(QIODevice*,QString)),
            this, SLOT(on_new_connection(QIODevice*,QString)));

    register_commands();

    _app.session->add_msg_listener(this);
}

RemoteController::~RemoteController()
{
    // The jobs read the capture and the decoders, which must outlive them.
    for (auto &job : _jobs)
        job.second.join();

    _app.session->remove_msg_listener(this);
    stop();
}

void RemoteController::register_commands()
{
    register_common_commands(_registry);
    register_system_commands(_registry);
    register_acquire_commands(_registry);
    register_data_commands(_registry);
    register_device_commands(_registry);
    register_channel_commands(_registry);
    register_trigger_commands(_registry);
    register_decoder_commands(_registry);
    register_measure_commands(_registry);
    register_analysis_commands(_registry);
    register_display_commands(_registry);
}

bool RemoteController::start(const RemoteOptions &opt)
{
    // Open connections stay: a client can change the listening options
    // without losing its own session.
    _server->close();
    _listen_summary.clear();
    _options = opt;

    QStringList parts;
    QString err;
    bool ok = true;

    if (opt.tcp_enable)
    {
        QHostAddress addr = opt.bind_any ? QHostAddress(QHostAddress::Any) : QHostAddress(QHostAddress::LocalHost);
        if (!opt.bind_address.isEmpty())
            addr = QHostAddress(opt.bind_address);

        if (_server->listen_tcp(addr, opt.tcp_port, err)){
            parts.append(_server->tcp_address());
            dsv_info("Remote control listening on TCP %s", _server->tcp_address().toUtf8().data());
            if (addr != QHostAddress(QHostAddress::LocalHost) && addr != QHostAddress(QHostAddress::LocalHostIPv6))
                dsv_warn("Remote control accepts connections from other hosts, without authentication.");
        }
        else{
            dsv_warn("Remote control: can't listen on TCP port %d: %s", opt.tcp_port, err.toUtf8().data());
            ok = false;
        }
    }

    if (opt.local_enable)
    {
        QString name = opt.local_name.isEmpty() ? RemoteServer::default_local_name() : opt.local_name;

        if (_server->listen_local(name, err)){
            parts.append(QFileInfo(_server->local_name()).fileName());
            dsv_info("Remote control listening on local socket %s", _server->local_name().toUtf8().data());
        }
        else{
            dsv_warn("Remote control: can't listen on local socket %s: %s",
                     name.toUtf8().data(), err.toUtf8().data());
            ok = false;
        }
    }

    _listen_summary = parts.join(", ");
    update_status();
    return ok;
}

void RemoteController::stop()
{
    _server->close();

    std::vector<RemoteConnection*> conns = _connections;
    for (RemoteConnection *c : conns)
        c->close();

    _listen_summary.clear();
}

//------------------------------------------------------------ connections

void RemoteController::on_new_connection(QIODevice *dev, QString peer)
{
    RemoteConnection *conn = new RemoteConnection(dev, peer, this);
    _connections.push_back(conn);

    connect(conn, SIGNAL(closed(RemoteConnection*)),
            this, SLOT(on_connection_closed(RemoteConnection*)), Qt::QueuedConnection);

    dsv_info("Remote client connected: %s", peer.toUtf8().data());
}

void RemoteController::on_connection_closed(RemoteConnection *conn)
{
    auto it = std::find(_connections.begin(), _connections.end(), conn);
    if (it == _connections.end())
        return;

    _connections.erase(it);
    dsv_info("Remote client disconnected: %s", conn->peer().toUtf8().data());

    if (_rw_lock_owner == conn)
        set_rw_lock(conn, false);

    conn->deleteLater();
}

//------------------------------------------------------------ dispatch

void RemoteController::check_guards(const Command *cmd, bool query)
{
    int flags = cmd->flags;

    QWidget *modal = QApplication::activeModalWidget();
    if (!query && !(flags & CMD_NO_GUARD) && modal != NULL)
        throw ScpiException(SCPI_EXECUTION_ERROR, "GUI dialog open: " + dialog_title(modal) + "; see :SYSTem:DIALog?");

    if (!query && !(flags & CMD_NO_GUARD) && _gui_block > 0)
        throw ScpiException(SCPI_EXECUTION_ERROR, "busy reading or saving the capture");

    const int mode_flags = CMD_LOGIC | CMD_DSO | CMD_ANALOG;
    bool need_device = (flags & (CMD_NEED_DEVICE | mode_flags | CMD_NOT_FILE | CMD_HARDWARE)) != 0;

    if (need_device && !_app.device->have_instance())
        throw ScpiException(SCPI_HARDWARE_MISSING, "no device");

    if (flags & mode_flags)
    {
        int mode = _app.device->get_work_mode();
        bool ok = (mode == LOGIC && (flags & CMD_LOGIC))
               || (mode == DSO && (flags & CMD_DSO))
               || (mode == ANALOG && (flags & CMD_ANALOG));
        if (!ok)
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "not available in " + mode_name(mode) + " mode");
    }

    if (!query && (flags & CMD_NOT_FILE) && _app.device->is_file())
        throw ScpiException(SCPI_SETTINGS_CONFLICT, "not available for a data file");

    if ((flags & CMD_HARDWARE) && !_app.device->is_hardware())
        throw ScpiException(SCPI_SETTINGS_CONFLICT, "needs a hardware device");

    bool stopped = query ? (flags & CMD_QUERY_STOPPED) : (flags & CMD_STOPPED);
    if (stopped && _app.session->is_working())
        throw ScpiException(SCPI_SETTINGS_CONFLICT, "capture running");
}

ExecResult RemoteController::execute(RemoteConnection *conn, const ScpiUnit &unit, const QStringList &path)
{
    ExecResult res;
    res.replied = false;

    std::vector<int> suffixes;
    const Command *cmd = NULL;
    QStringList nodes;

    // A header without a leading ':' after a ';' continues the previous
    // header's path: ":ACQ:SRAT 1E6;TIME 1" sets :ACQ:TIME.
    if (!unit.common && !unit.absolute && !path.isEmpty()){
        nodes = path + unit.nodes;
        cmd = _registry.find(nodes, suffixes);
    }
    if (cmd == NULL){
        nodes = unit.nodes;
        cmd = _registry.find(nodes, suffixes);
    }
    if (cmd == NULL){
        conn->push_error(SCPI_UNDEFINED_HEADER, unit.nodes.join(":") + (unit.query ? "?" : ""));
        return res;
    }

    res.matched_nodes = nodes;

    try
    {
        if (unit.query && !cmd->query)
            throw ScpiException(SCPI_UNDEFINED_HEADER, "no query form");
        if (!unit.query && !cmd->set)
            throw ScpiException(SCPI_UNDEFINED_HEADER, "query only");

        check_guards(cmd, unit.query);

        CommandContext ctx(this, conn, unit, suffixes);

        if (unit.query)
            cmd->query(ctx);
        else
            cmd->set(ctx);

        if (!ctx.params_seen() && !unit.params.empty()){
            if (ctx.deferred()){
                // A reply that is already in still gets the error.
                if (ctx.deferred()->is_done())
                    conn->push_error(SCPI_PARAMETER_NOT_ALLOWED);
                else
                    ctx.deferred()->fail(SCPI_PARAMETER_NOT_ALLOWED);
                return res;
            }
            throw ScpiException(SCPI_PARAMETER_NOT_ALLOWED);
        }

        if (ctx.deferred()){
            res.deferred = ctx.deferred();
        }
        else if (unit.query){
            if (!ctx.has_reply())
                throw ScpiException(SCPI_EXECUTION_ERROR, "no reply");
            res.replied = true;
            res.reply = ctx.reply_data();
        }
    }
    catch (const ScpiException &e){
        conn->push_error(e.code(), e.detail());
    }
    catch (const std::exception &e){
        conn->push_error(SCPI_EXECUTION_ERROR, e.what());
    }

    return res;
}

//------------------------------------------------------------ operations

int RemoteController::begin_operation(RemoteConnection *owner, const QString &kind)
{
    Operation op;
    op.id = _next_op_id++;
    op.owner = owner;
    op.kind = kind;
    _operations.push_back(op);
    return op.id;
}

void RemoteController::end_operation(int id, int code, const QString &detail)
{
    for (auto it = _operations.begin(); it != _operations.end(); ++it)
    {
        if (it->id != id)
            continue;

        QPointer<RemoteConnection> owner = it->owner;
        _operations.erase(it);

        if (owner){
            if (code != SCPI_NO_ERROR)
                owner->push_error(code, detail);
            owner->operations_changed();
        }
        return;
    }
}

void RemoteController::end_operations(const QString &kind, int code, const QString &detail)
{
    std::vector<int> ids;
    for (const Operation &op : _operations){
        if (op.kind == kind)
            ids.push_back(op.id);
    }
    for (int id : ids)
        end_operation(id, code, detail);
}

bool RemoteController::has_operations(RemoteConnection *owner) const
{
    for (const Operation &op : _operations){
        if (op.owner == owner)
            return true;
    }
    return false;
}

bool RemoteController::has_operation_kind(const QString &kind) const
{
    for (const Operation &op : _operations){
        if (op.kind == kind)
            return true;
    }
    return false;
}

void RemoteController::OnMessage(int msg)
{
    switch (msg)
    {
    case DSV_MSG_COLLECT_END:
        // In repeat mode a capture never ends by itself: one frame completes
        // the operation.
        if (!_app.session->is_single_mode())
            end_after_decoding("capture");
        break;

    case DSV_MSG_END_COLLECT_WORK:
        // A failed capture can end before the GUI hears of the failure.
        if (_app.session->get_error() != SigSession::No_err && has_operation_kind("capture")){
            capture_failed(_app.session->get_error());
            _failure_reported = true;
        }
        else if (!_capture_stopped && has_operation_kind("capture")
                 && snapshot_samples(_app.device->get_work_mode(), mode_snapshot(_app)) == 0){
            // As when another program has taken the device.
            end_operations("capture", SCPI_EXECUTION_ERROR, "capture ended with no data");
        }
        else{
            end_after_decoding("capture");
        }
        _capture_stopped = false;
        break;

    case DSV_MSG_CURRENT_DEVICE_DETACHED:
    case DSV_MSG_CURRENT_DEVICE_CHANGED:
        end_operations("capture", SCPI_HARDWARE_MISSING, "device changed");
        break;
    }
}

bool RemoteController::capture_failed(int session_error)
{
    bool reported = _failure_reported;
    _failure_reported = false;

    if (!has_operation_kind("capture"))
        return reported;

    QString reason;
    switch (session_error){
    case SigSession::Hw_err:        reason = "hardware error, replug the device"; break;
    case SigSession::Malloc_err:    reason = "not enough memory for this capture"; break;
    case SigSession::Pkt_data_err:  reason = "unexpected data from the device"; break;
    case SigSession::Data_overflow: reason = "data overflow, the USB link is too slow for this sample rate"; break;
    default:                        reason = "unknown error"; break;
    }
    end_operations("capture", session_error == SigSession::Hw_err ? SCPI_HARDWARE_MISSING : SCPI_EXECUTION_ERROR,
                   "capture failed: " + reason);
    return true;
}

// The decoders run on the captured data right after a capture; an
// operation counts as complete once they are done too.
void RemoteController::end_after_decoding(const QString &kind)
{
    if (!_app.session->is_decoding()){
        end_operations(kind);
        return;
    }

    std::vector<int> ids;
    for (const Operation &op : _operations){
        if (op.kind == kind)
            ids.push_back(op.id);
    }
    if (ids.empty())
        return;

    QTimer *timer = new QTimer(this);
    SigSession *session = _app.session;
    connect(timer, &QTimer::timeout, [this, timer, session, ids](){
        if (session->is_decoding())
            return;
        timer->stop();
        timer->deleteLater();
        for (int id : ids)
            end_operation(id);
    });
    timer->start(50);
}

//------------------------------------------------------------ GUI lock

void RemoteController::block_gui(bool block)
{
    _gui_block += block ? 1 : -1;
    if (_gui_block < 0)
        _gui_block = 0;
    update_gui_lock();
}

void RemoteController::run_job(std::function<void()> work, std::function<void()> done)
{
    int id = _next_job_id++;
    block_gui(true);

    // The completion runs on this thread after run_job() returned, so the
    // thread is in _jobs by then.
    _jobs[id] = std::thread([this, id, work, done](){
        work();
        QMetaObject::invokeMethod(this, [this, id, done](){
            auto it = _jobs.find(id);
            if (it != _jobs.end()){
                it->second.join();
                _jobs.erase(it);
            }
            block_gui(false);
            done();
        }, Qt::QueuedConnection);
    });
}

void RemoteController::set_rw_lock(RemoteConnection *owner, bool lock)
{
    if (lock)
        _rw_lock_owner = owner;
    else if (_rw_lock_owner == owner || owner == NULL)
        _rw_lock_owner = NULL;

    update_gui_lock();
    update_status();
}

// The dock contents manage their own enabled state (the trigger dock is
// disabled in loop mode), so the lock goes on the QDockWidget around them.
static QWidget* dock_container(QWidget *w)
{
    QWidget *p = w;
    while (p != NULL && qobject_cast<QDockWidget*>(p) == NULL)
        p = p->parentWidget();
    return p != NULL ? p : w;
}

void RemoteController::update_gui_lock()
{
    bool locked = _rw_lock_owner != NULL || _gui_block > 0;

    _app.sampling_bar->setEnabled(!locked);
    _app.file_bar->setEnabled(!locked);
    _app.trig_bar->setEnabled(!locked);
    _app.view->setEnabled(!locked);

    QWidget *docks[] = {
        _app.trigger_dock, _app.dso_trigger_dock, _app.protocol_dock,
        _app.measure_dock, _app.search_dock,
    };
    for (QWidget *d : docks)
        dock_container(d)->setEnabled(!locked);
}

void RemoteController::update_status()
{
    QString text;
    if (!_listen_summary.isEmpty())
        text = "Remote: " + _listen_summary;
    if (_rw_lock_owner != NULL)
        text = "Remote control (locked)";
    status_changed(text);
}

} // namespace remote
} // namespace pv
