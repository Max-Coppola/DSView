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

#ifndef DSVIEW_PV_REMOTE_REMOTESERVER_H
#define DSVIEW_PV_REMOTE_REMOTESERVER_H

#include <QObject>
#include <QString>
#include <QHostAddress>

class QTcpServer;
class QLocalServer;
class QIODevice;

namespace pv {
namespace remote {

// The two listening sockets of the remote interface: TCP (for pyvisa and
// network clients) and a local socket (a Unix domain socket, or a named pipe
// on Windows). Both hand their connections over as plain QIODevices.
class RemoteServer : public QObject
{
    Q_OBJECT

public:
    explicit RemoteServer(QObject *parent = NULL);
    ~RemoteServer();

    bool listen_tcp(const QHostAddress &address, quint16 port, QString &error);
    bool listen_local(const QString &name, QString &error);
    void close();

    bool is_tcp_listening() const;
    bool is_local_listening() const;
    QString tcp_address() const;
    QString local_name() const;

    // $XDG_RUNTIME_DIR/dsview.sock (or a per-user file in the temp
    // directory) on Unix, \\.\pipe\dsview on Windows.
    static QString default_local_name();

signals:
    void new_connection(QIODevice *dev, QString peer);

private slots:
    void on_tcp_connection();
    void on_local_connection();

private:
    QTcpServer      *_tcp;
    QLocalServer    *_local;
};

} // namespace remote
} // namespace pv

#endif // DSVIEW_PV_REMOTE_REMOTESERVER_H
