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

#ifndef DSVIEW_PV_REMOTE_REMOTECONTROLLER_H
#define DSVIEW_PV_REMOTE_REMOTECONTROLLER_H

#include <functional>
#include <map>
#include <memory>
#include <thread>
#include <vector>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include "../interface/icallbacks.h"
#include "apphandles.h"
#include "commandregistry.h"
#include "scpi.h"

class QIODevice;

namespace pv {
namespace remote {

class RemoteServer;
class RemoteConnection;

struct RemoteOptions
{
    bool        tcp_enable = false;
    quint16     tcp_port = 5025;
    bool        bind_any = false;
    QString     bind_address;   // overrides bind_any when set
    bool        local_enable = false;
    QString     local_name;     // empty = RemoteServer::default_local_name()
    quint64     max_block_bytes = 0;
};

struct ExecResult
{
    bool        replied;
    QByteArray  reply;
    std::shared_ptr<DeferredReply> deferred;
    QStringList matched_nodes;  // the header that ran, for relative headers
};

// Runs the remote interface: owns the servers and connections, dispatches
// SCPI commands on the GUI thread, and tracks overlapped operations
// (captures, saves, decodes) for *OPC/*WAI.
class RemoteController : public QObject, public IMessageListener
{
    Q_OBJECT

public:
    RemoteController(const AppHandles &app, QObject *parent = NULL);
    ~RemoteController();

    // Starts the servers that opt enables, or restarts them with new
    // options; open connections are kept. Returns false if one of them
    // could not listen (its port or socket is taken).
    bool start(const RemoteOptions &opt);

    // Stops listening and closes every connection.
    void stop();

    inline AppHandles& app(){
        return _app;
    }

    inline const CommandRegistry& registry() const{
        return _registry;
    }

    inline quint64 max_block_bytes() const{
        return _options.max_block_bytes;
    }

    ExecResult execute(RemoteConnection *conn, const ScpiUnit &unit, const QStringList &path);

    // Overlapped operations. An operation belongs to the connection that
    // started it; *OPC? on that connection waits for it.
    int begin_operation(RemoteConnection *owner, const QString &kind);
    void end_operation(int id, int code = 0, const QString &detail = QString());
    bool has_operations(RemoteConnection *owner) const;
    bool has_operation_kind(const QString &kind) const;

    // Ends every pending operation of a kind, e.g. all "capture" operations
    // when the device stops.
    void end_operations(const QString &kind, int code = 0, const QString &detail = QString());

    // As end_operations(), once the decoders have finished with the data.
    void end_after_decoding(const QString &kind);

    // A capture failed (a SigSession error): the clients waiting for it get
    // the error. Returns false if no client was waiting, so the GUI shows
    // its message box instead.
    bool capture_failed(int session_error);

    // A client stopped the capture: ending with no data is then expected.
    inline void capture_stopped(){
        _capture_stopped = true;
    }

    // Marks the capture (and its decoders) as in use by a remote job, as the
    // GUI's progress dialogs do: the GUI is disabled and commands that could
    // change the capture are refused, from every connection. Nests.
    void block_gui(bool block);

    // Runs work on a worker thread under block_gui(), then done on the GUI
    // thread. Running jobs are waited for when the controller is deleted.
    void run_job(std::function<void()> work, std::function<void()> done);

    // :SYSTem:RWLock / :SYSTem:LOCal
    void set_rw_lock(RemoteConnection *owner, bool lock);

    inline bool is_rw_locked() const{
        return _rw_lock_owner != NULL;
    }

    //IMessageListener
    void OnMessage(int msg) override;

signals:
    // Text for the title bar, empty when the servers are off.
    void status_changed(QString text);

private slots:
    void on_new_connection(QIODevice *dev, QString peer);
    void on_connection_closed(RemoteConnection *conn);

private:
    void register_commands();
    void check_guards(const Command *cmd, bool query);
    void update_gui_lock();
    void update_status();

    struct Operation
    {
        int                         id;
        QPointer<RemoteConnection>  owner;
        QString                     kind;
    };

    AppHandles              _app;
    RemoteOptions           _options;
    RemoteServer            *_server;
    CommandRegistry         _registry;
    std::vector<RemoteConnection*> _connections;
    std::vector<Operation>  _operations;
    int                     _next_op_id;
    std::map<int, std::thread> _jobs;
    int                     _next_job_id;
    int                     _gui_block;
    RemoteConnection        *_rw_lock_owner;
    bool                    _failure_reported;  // capture ops already ended with an error
    bool                    _capture_stopped;
    QString                 _listen_summary;
};

} // namespace remote
} // namespace pv

#endif // DSVIEW_PV_REMOTE_REMOTECONTROLLER_H
