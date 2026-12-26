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

#include <algorithm>
#include <QDir>
#include <QFileInfo>
#include <QMessageBox>
#include <glib.h>

#include "../sigsession.h"
#include "../deviceagent.h"
#include "../view/signal.h"
#include "../view/logicsignal.h"
#include "../view/dsosignal.h"
#include "../view/analogsignal.h"
#include "../view/decodetrace.h"
#include "../view/view.h"
#include "../data/snapshot.h"
#include "../toolbars/titlebar.h"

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

static view::Signal* find_typed(AppHandles &app, int index, int type, int code)
{
    for (view::Signal *s : app.session->get_signals()){
        if (s->get_index() == index && (type < 0 || s->signal_type() == type))
            return s;
    }
    throw ScpiException(code, QString("no channel %1 in this mode").arg(index));
}

view::Signal* find_signal(AppHandles &app, int index)
{
    return find_typed(app, index, -1, SCPI_ILLEGAL_PARAMETER_VALUE);
}

view::LogicSignal* find_logic_signal(AppHandles &app, int index)
{
    return static_cast<view::LogicSignal*>(find_typed(app, index, SR_CHANNEL_LOGIC, SCPI_ILLEGAL_PARAMETER_VALUE));
}

view::DsoSignal* find_dso_signal(AppHandles &app, int index)
{
    return static_cast<view::DsoSignal*>(find_typed(app, index, SR_CHANNEL_DSO, SCPI_ILLEGAL_PARAMETER_VALUE));
}

view::Signal* suffix_signal(CommandContext &ctx)
{
    return find_typed(ctx.app(), ctx.suffix(), -1, SCPI_HEADER_SUFFIX_OUT_OF_RANGE);
}

view::LogicSignal* suffix_logic_signal(CommandContext &ctx)
{
    return static_cast<view::LogicSignal*>(
        find_typed(ctx.app(), ctx.suffix(), SR_CHANNEL_LOGIC, SCPI_HEADER_SUFFIX_OUT_OF_RANGE));
}

view::DsoSignal* suffix_dso_signal(CommandContext &ctx)
{
    return static_cast<view::DsoSignal*>(
        find_typed(ctx.app(), ctx.suffix(), SR_CHANNEL_DSO, SCPI_HEADER_SUFFIX_OUT_OF_RANGE));
}

view::AnalogSignal* suffix_analog_signal(CommandContext &ctx)
{
    return static_cast<view::AnalogSignal*>(
        find_typed(ctx.app(), ctx.suffix(), SR_CHANNEL_ANALOG, SCPI_HEADER_SUFFIX_OUT_OF_RANGE));
}

sr_channel* suffix_probe(CommandContext &ctx)
{
    int index = ctx.suffix();
    for (const GSList *l = ctx.app().device->get_channels(); l; l = l->next){
        sr_channel *probe = (sr_channel*)l->data;
        if (probe->index == index)
            return probe;
    }
    throw ScpiException(SCPI_HEADER_SUFFIX_OUT_OF_RANGE, QString("no channel %1").arg(index));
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

data::Snapshot* mode_snapshot(AppHandles &app)
{
    int mode = app.device->get_work_mode();
    int type = mode == LOGIC ? SR_CHANNEL_LOGIC : (mode == DSO ? SR_CHANNEL_DSO : SR_CHANNEL_ANALOG);
    return app.session->get_snapshot(type);
}

uint64_t snapshot_samples(int mode, data::Snapshot *snap)
{
    return mode == LOGIC ? snap->get_ring_sample_count() : snap->get_sample_count();
}

QString dialog_title(QWidget *dialog)
{
    QString title = dialog->windowTitle();
    if (title.isEmpty()){
        toolbars::TitleBar *bar = dialog->findChild<toolbars::TitleBar*>();
        if (bar != NULL)
            title = bar->title();
    }
    return title.isEmpty() ? QString(dialog->metaObject()->className()) : title;
}

QString dialog_text(QWidget *dialog)
{
    QMessageBox *box = qobject_cast<QMessageBox*>(dialog);
    if (box == NULL)
        box = dialog->findChild<QMessageBox*>();
    return box != NULL ? box->text() : QString();
}

std::vector<sr_channel*> device_probes(AppHandles &app)
{
    std::vector<sr_channel*> list;
    for (const GSList *l = app.device->get_channels(); l; l = l->next)
        list.push_back((sr_channel*)l->data);
    return list;
}

int stream_channel_limit(AppHandles &app)
{
    bool stream = false;
    int vld = 0;
    if (app.device->get_work_mode() != LOGIC
            || !app.device->get_config_bool(SR_CONF_STREAM, stream) || !stream
            || !app.device->get_config_int16(SR_CONF_VLD_CH_NUM, vld))
        return -1;
    return vld;
}

QString gvariant_text(GVariant *v)
{
    if (g_variant_is_of_type(v, G_VARIANT_TYPE_STRING))
        return QString::fromUtf8(g_variant_get_string(v, NULL));
    if (g_variant_is_of_type(v, G_VARIANT_TYPE_INT64))
        return QString::number((qlonglong)g_variant_get_int64(v));
    if (g_variant_is_of_type(v, G_VARIANT_TYPE_DOUBLE))
        return format_number(g_variant_get_double(v));
    gchar *text = g_variant_print(v, FALSE);
    QString s = QString::fromUtf8(text);
    g_free(text);
    return s;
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

QString output_path(CommandContext &ctx, const QString &name, const QString &suffix)
{
    QString path = resolve_path(ctx, name);

    if (!suffix.isEmpty() && QFileInfo(path).suffix().compare(suffix, Qt::CaseInsensitive) != 0)
        path += "." + suffix;

    QString dir = QFileInfo(path).absolutePath();
    if (!QFileInfo(dir).isDir())
        throw ScpiException(SCPI_FILE_NAME_NOT_FOUND, "no such directory: " + dir);
    return path;
}

QString input_path(CommandContext &ctx, const QString &name)
{
    QString path = resolve_path(ctx, name);
    if (!QFileInfo(path).isFile())
        throw ScpiException(SCPI_FILE_NAME_NOT_FOUND, path);
    return path;
}

} // namespace remote
} // namespace pv
