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

#ifndef DSVIEW_PV_STOREJOB_H
#define DSVIEW_PV_STOREJOB_H

#include <QObject>
#include <QTimer>
#include <QString>

namespace pv {

class SigSession;
class StoreSession;

// Runs one save or export without a dialog. It keeps the session's saving
// flag and the DSV_MSG_SAVE_COMPLETE broadcast the same as the StoreProgress
// dialog does, and reports the result through finished().
class StoreJob : public QObject
{
    Q_OBJECT

public:
    enum Kind {
        Save,       // .dsl file
        Export,     // sr_output module into a file or a sink
    };

    StoreJob(SigSession *session, QObject *parent = NULL);
    ~StoreJob();

    // Configure the job through this before start().
    inline StoreSession* store(){
        return _store;
    }

    // A job that only reads the data for a transfer leaves the "data has been
    // saved" state alone: no DSV_MSG_SAVE_COMPLETE.
    inline void set_announce(bool announce){
        _announce = announce;
    }

    bool start(Kind kind);

    inline bool is_running(){
        return _running;
    }

    inline const QString& error(){
        return _error;
    }

signals:
    void finished(bool ok, QString error);

private slots:
    void on_poll();

private:
    SigSession      *_session;
    StoreSession    *_store;
    QTimer          _timer;
    bool            _running;
    bool            _announce;
    QString         _error;
};

} // namespace pv

#endif // DSVIEW_PV_STOREJOB_H
