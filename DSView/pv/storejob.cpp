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

#include "storejob.h"
#include "storesession.h"
#include "sigsession.h"
#include "interface/icallbacks.h"
#include "log.h"

namespace pv {

StoreJob::StoreJob(SigSession *session, QObject *parent) :
    QObject(parent)
{
    _session = session;
    _store = new StoreSession(session);
    _running = false;
    _announce = true;

    _timer.setInterval(50);
    connect(&_timer, &QTimer::timeout, this, &StoreJob::on_poll);
}

StoreJob::~StoreJob()
{
    if (_running){
        _store->cancel();
        _store->wait();
        _session->set_saving(false);
    }
    delete _store;
}

bool StoreJob::start(Kind kind)
{
    bool ok = (kind == Save) ? _store->save_start() : _store->export_start();

    if (!ok){
        _error = _store->error();
        if (_error.isEmpty())
            _error = "Failed to start.";
        return false;
    }

    _running = true;
    _session->set_saving(true);
    _timer.start();
    return true;
}

void StoreJob::on_poll()
{
    if (_store->is_busy())
        return;

    _timer.stop();
    _store->wait();
    _running = false;
    _error = _store->error();

    _session->set_saving(false);
    if (_announce)
        _session->broadcast_msg(DSV_MSG_SAVE_COMPLETE);

    dsv_info("Store job finished%s%s", _error.isEmpty() ? "" : ": ",
             _error.toUtf8().data());

    finished(_error.isEmpty(), _error);
}

} // namespace pv
