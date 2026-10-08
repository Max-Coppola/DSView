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

#include "commands.h"
#include "remoteconnection.h"

#include <QDir>
#include <QFileInfo>

#include "../sigsession.h"
#include "../deviceagent.h"
#include "../view/signal.h"
#include "../view/logicsignal.h"
#include "../view/dsosignal.h"
#include "../view/analogsignal.h"

namespace pv {
namespace remote {

QString mode_name(int mode)
{
    switch (mode){
    case LOGIC:  return "LOGIC";
    case DSO:    return "DSO";
    case ANALOG: return "ANALOG";
    }
    return "UNKNOWN";
}

static view::Signal* find_typed(AppHandles &app, int index, int type)
{
    for (view::Signal *s : app.session->get_signals()){
        if (s->get_index() == index && (type < 0 || s->signal_type() == type))
            return s;
    }
    throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE,
                        QString("no channel %1 in this mode").arg(index));
}

view::Signal* find_signal(AppHandles &app, int index)
{
    return find_typed(app, index, -1);
}

view::LogicSignal* find_logic_signal(AppHandles &app, int index)
{
    return static_cast<view::LogicSignal*>(find_typed(app, index, SR_CHANNEL_LOGIC));
}

view::DsoSignal* find_dso_signal(AppHandles &app, int index)
{
    return static_cast<view::DsoSignal*>(find_typed(app, index, SR_CHANNEL_DSO));
}

view::AnalogSignal* find_analog_signal(AppHandles &app, int index)
{
    return static_cast<view::AnalogSignal*>(find_typed(app, index, SR_CHANNEL_ANALOG));
}

void require_idle(AppHandles &app)
{
    if (app.session->is_working())
        throw ScpiException(SCPI_SETTINGS_CONFLICT, "capture running");
    if (app.session->is_saving())
        throw ScpiException(SCPI_EXECUTION_ERROR, "busy saving data");
}

QString resolve_path(CommandContext &ctx, const QString &path)
{
    if (path.isEmpty())
        throw ScpiException(SCPI_FILE_NAME_NOT_FOUND, "empty file name");

    QString dir = ctx.connection()->data_settings().directory;
    if (dir.isEmpty())
        dir = QDir::homePath();

    QFileInfo info(QDir(dir), path);
    return QDir::cleanPath(info.absoluteFilePath());
}

} // namespace remote
} // namespace pv
