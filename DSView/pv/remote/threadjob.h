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

#ifndef DSVIEW_PV_REMOTE_THREADJOB_H
#define DSVIEW_PV_REMOTE_THREADJOB_H

#include <functional>
#include <thread>
#include <QMetaObject>
#include <QObject>

namespace pv {
namespace remote {

// Runs work on a worker thread, then done on context's (the GUI) thread.
// For slow device calls the GUI itself runs off its thread behind a
// progress dialog, such as saving calibration results.
inline void run_in_thread(QObject *context, std::function<void()> work, std::function<void()> done)
{
    std::thread([context, work, done](){
        work();
        QMetaObject::invokeMethod(context, done, Qt::QueuedConnection);
    }).detach();
}

} // namespace remote
} // namespace pv

#endif // DSVIEW_PV_REMOTE_THREADJOB_H
