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

#include "remoteserver.h"

#include <QTcpServer>
#include <QTcpSocket>
#include <QLocalServer>
#include <QLocalSocket>
#include <QDir>

#ifndef _WIN32
#include <unistd.h>
#endif

#include "../log.h"

namespace pv {
namespace remote {

RemoteServer::RemoteServer(QObject *parent) :
    QObject(parent)
{
    _tcp = NULL;
    _local = NULL;
}

RemoteServer::~RemoteServer()
{
    close();
}

QString RemoteServer::default_local_name()
{
#ifdef _WIN32
    return "dsview";
#else
    QByteArray runtime = qgetenv("XDG_RUNTIME_DIR");
    if (!runtime.isEmpty() && QDir(QString::fromLocal8Bit(runtime)).exists())
        return QString::fromLocal8Bit(runtime) + "/dsview.sock";
    return QDir::tempPath() + QString("/dsview-%1.sock").arg((qulonglong)getuid());
#endif
}

bool RemoteServer::listen_tcp(const QHostAddress &address, quint16 port, QString &error)
{
    if (_tcp == NULL){
        _tcp = new QTcpServer(this);
        connect(_tcp, SIGNAL(newConnection()), this, SLOT(on_tcp_connection()));
    }

    if (_tcp->isListening())
        _tcp->close();

    if (!_tcp->listen(address, port)){
        error = _tcp->errorString();
        return false;
    }
    return true;
}

bool RemoteServer::listen_local(const QString &name, QString &error)
{
    if (_local == NULL){
        _local = new QLocalServer(this);
        _local->setSocketOptions(QLocalServer::UserAccessOption);
        connect(_local, SIGNAL(newConnection()), this, SLOT(on_local_connection()));
    }

    if (_local->isListening())
        _local->close();

    // A socket file left behind by a crashed instance blocks listen(); only
    // remove it when nobody answers on it, so a running DSView keeps its own.
    QLocalSocket probe;
    probe.connectToServer(name);
    if (probe.waitForConnected(200)){
        probe.disconnectFromServer();
        error = "Address in use by another program";
        return false;
    }
    QLocalServer::removeServer(name);

    if (!_local->listen(name)){
        error = _local->errorString();
        return false;
    }
    return true;
}

void RemoteServer::close()
{
    if (_tcp != NULL && _tcp->isListening())
        _tcp->close();
    if (_local != NULL && _local->isListening())
        _local->close();
}

bool RemoteServer::is_tcp_listening() const
{
    return _tcp != NULL && _tcp->isListening();
}

bool RemoteServer::is_local_listening() const
{
    return _local != NULL && _local->isListening();
}

QString RemoteServer::tcp_address() const
{
    if (!is_tcp_listening())
        return QString();
    return QString("%1:%2").arg(_tcp->serverAddress().toString()).arg(_tcp->serverPort());
}

QString RemoteServer::local_name() const
{
    if (!is_local_listening())
        return QString();
    return _local->fullServerName();
}

void RemoteServer::on_tcp_connection()
{
    while (_tcp->hasPendingConnections())
    {
        QTcpSocket *sock = _tcp->nextPendingConnection();
        sock->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        QString peer = QString("tcp:%1:%2").arg(sock->peerAddress().toString()).arg(sock->peerPort());
        new_connection(sock, peer);
    }
}

void RemoteServer::on_local_connection()
{
    static int counter = 0;

    while (_local->hasPendingConnections())
    {
        QLocalSocket *sock = _local->nextPendingConnection();
        new_connection(sock, QString("local:%1").arg(++counter));
    }
}

} // namespace remote
} // namespace pv
