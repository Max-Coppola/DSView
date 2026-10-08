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
#include <algorithm>
#include <QFileInfo>

#include "../sigsession.h"
#include "../deviceagent.h"
#include "../view/signal.h"
#include "../view/logicsignal.h"
#include "../view/dsosignal.h"
#include "../view/analogsignal.h"
#include "../view/decodetrace.h"
#include "../view/view.h"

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

std::vector<view::Trace*> ordered_traces(AppHandles &app)
{
    // As View::signals_changed(): decoders without a place come first.
    std::vector<view::Trace*> unplaced;
    std::vector<view::Trace*> list;

    for (view::DecodeTrace *t : app.session->get_decode_signals()){
        if (t->get_view_index() == -1)
            unplaced.push_back(t);
        else
            list.push_back(t);
    }
    for (view::Signal *s : app.session->get_signals())
        list.push_back(s);

    std::stable_sort(list.begin(), list.end(), [](view::Trace *a, view::Trace *b){
        return a->get_view_index() < b->get_view_index();
    });
    list.insert(list.begin(), unplaced.begin(), unplaced.end());
    return list;
}

int trace_position(AppHandles &app, view::Trace *trace)
{
    std::vector<view::Trace*> list = ordered_traces(app);
    auto it = std::find(list.begin(), list.end(), trace);
    return it == list.end() ? -1 : (int)(it - list.begin());
}

void move_trace(AppHandles &app, view::Trace *trace, int position)
{
    std::vector<view::Trace*> list = ordered_traces(app);
    auto it = std::find(list.begin(), list.end(), trace);
    if (it == list.end())
        return;

    list.erase(it);
    position = std::max(0, std::min(position, (int)list.size()));
    list.insert(list.begin() + position, trace);

    // Header::mouseReleaseEvent() numbers them the same way after a drag.
    for (size_t i = 0; i < list.size(); i++)
        list[i]->set_view_index((int)i);
    app.view->update_all_trace_postion();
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
