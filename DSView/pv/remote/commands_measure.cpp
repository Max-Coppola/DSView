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

// Cursors, the measure dock, the DSO measurement bar, the DSO histogram and
// channel-to-channel dialogs, and the search dock.

#include "commands.h"
#include "remotecontroller.h"

#include <limits>
#include <math.h>
#include <memory>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "../sigsession.h"
#include "../view/view.h"
#include "../view/ruler.h"
#include "../view/cursor.h"
#include "../view/viewstatus.h"
#include "../view/logicsignal.h"
#include "../view/dsosignal.h"
#include "../view/dsoanalysis.h"
#include "../dock/measuredock.h"
#include "../dock/searchdock.h"

namespace pv {
namespace remote {

// Cursors are numbered as in the GUI: Cursor1 is suffix 1.
static int cursor_index(CommandContext &ctx)
{
    int n = ctx.suffix();
    int count = (int)ctx.app().view->get_cursorList().size();
    if (n < 1 || n > count)
        throw ScpiException(SCPI_HEADER_SUFFIX_OUT_OF_RANGE,
                            QString("no cursor %1; see :CURSor:COUNt?").arg(n));
    return n - 1;
}

static int cursor_param(CommandContext &ctx, int param, bool allow_none)
{
    int count = (int)ctx.app().view->get_cursorList().size();
    int n = (int)ctx.integer(param, allow_none ? -1 : 1, count);
    if (n == 0)
        throw ScpiException(SCPI_DATA_OUT_OF_RANGE, "cursors start at 1");
    return n;
}

static double samples_to_seconds(AppHandles &app, int64_t samples)
{
    double rate = (double)app.session->cur_snap_samplerate();
    return rate > 0 ? samples / rate : 0;
}

static const QStringList measure_types = {
    "FREQuency", "PERiod", "PDUTy", "NDUTy", "PCOunt", "RISE", "FALL",
    "PWIDth", "NWIDth", "BURSt", "AMPLitude", "VHIGh", "VLOW", "VRMS",
    "VMEan", "VPP", "VMAX", "VMIN", "POVershoot", "NOVershoot",
};

// A measure dock row a header suffix names, counted from 1 as listed;
// returns its 0-based index.
static int measure_row(CommandContext &ctx, bool edge)
{
    int row = ctx.suffix();
    if (row < 1 || row > ctx.app().measure_dock->measure_row_count(edge))
        throw ScpiException(SCPI_HEADER_SUFFIX_OUT_OF_RANGE, "no such row");
    return row - 1;
}

// The measure dock's distance (edge false) and edge rows.
static void register_rows(CommandRegistry &r, bool edge)
{
    const QString base = edge ? ":MEASure:EDGE" : ":MEASure:DISTance";

    r.add(base + ":ADD", CMD_NEED_DEVICE, [edge](CommandContext &ctx){
        ctx.require(0, 0);
        if (!ctx.app().measure_dock->add_measure_row(edge))
            throw ScpiException(SCPI_EXECUTION_ERROR, "the dock holds 15 rows at most");
    }, NULL);

    r.add(base + ":COUNt", CMD_NEED_DEVICE, NULL, [edge](CommandContext &ctx){
        ctx.reply_int(ctx.app().measure_dock->measure_row_count(edge));
    });

    r.add(base + "#:DELete", CMD_NEED_DEVICE, [edge](CommandContext &ctx){
        ctx.require(0, 0);
        ctx.app().measure_dock->remove_measure_row(edge, measure_row(ctx, edge));
    }, NULL);

    // Rows are numbered from 1 as listed. Cursors as in the GUI, -1 none.
    r.add(base + "#", CMD_NEED_DEVICE, [edge](CommandContext &ctx){
        ctx.require(edge ? 3 : 2, edge ? 3 : 2);
        int c1 = cursor_param(ctx, 0, true);
        int c2 = cursor_param(ctx, 1, true);
        int ch = edge ? ctx.channel(2) : -1;
        if (!ctx.app().measure_dock->set_measure_row(edge, measure_row(ctx, edge), c1, c2, ch))
            throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "the channel is not an enabled logic channel");
    }, [edge](CommandContext &ctx){
        int c1, c2, ch;
        QString result;
        ctx.app().measure_dock->get_measure_row(edge, measure_row(ctx, edge), c1, c2, ch, result);
        if (edge)
            ctx.reply(QString("%1,%2,%3,%4").arg(c1).arg(c2).arg(ch).arg(quote_string(result)));
        else
            ctx.reply(QString("%1,%2,%3").arg(c1).arg(c2).arg(quote_string(result)));
    }, edge ? "<cursor1>,<cursor2>,<channel>" : "<cursor1>,<cursor2>");
}

static view::DsoSignal* measure_source(CommandContext &ctx, int param)
{
    view::DsoSignal *s = find_dso_signal(ctx.app(), ctx.channel(param));
    if (!s->enabled())
        throw ScpiException(SCPI_SETTINGS_CONFLICT, "the channel is disabled");
    return s;
}

// The measurement bar slot a header suffix names, counted from 1 as the
// bar labels them (Measure1, ...); returns its 0-based index.
static int measure_slot(CommandContext &ctx)
{
    int count = ctx.app().view->get_viewstatus()->measure_slot_count();
    int slot = ctx.suffix();
    if (slot < 1 || slot > count)
        throw ScpiException(SCPI_HEADER_SUFFIX_OUT_OF_RANGE, QString("slots are 1..%1").arg(count));
    return slot - 1;
}

static void reply_or_nan(CommandContext &ctx, bool valid, double v)
{
    ctx.reply_number(valid ? v : NAN);
}

static double session_samplerate(CommandContext &ctx)
{
    return (double)ctx.app().session->cur_snap_samplerate();
}

// The two channels of the channel-to-channel dialog, compared.
static view::DsoChannelCompare compare_channels(CommandContext &ctx)
{
    ctx.require(2, 2);
    view::DsoChannelCompare c = view::dso_compare(measure_source(ctx, 0), measure_source(ctx, 1),
                                                  session_samplerate(ctx));
    if (!c.valid)
        throw ScpiException(SCPI_DATA_CORRUPT_OR_STALE, "no captured data");
    return c;
}

void register_measure_commands(CommandRegistry &r)
{
    //------------------------------------------------------------ cursors

    r.add(":CURSor:COUNt", CMD_NEED_DEVICE, NULL, [](CommandContext &ctx){
        ctx.reply_int((qint64)ctx.app().view->get_cursorList().size());
    });

    r.add(":CURSor:ADD", CMD_NEED_DEVICE, [](CommandContext &ctx){
        ctx.require(1, 1);
        ctx.app().view->add_cursor((uint64_t)ctx.integer(0, 0, std::numeric_limits<qint64>::max()));
        ctx.app().view->show_cursors(true);
    }, NULL, "<sample>");

    r.add(":CURSor:CLEar", CMD_NEED_DEVICE, [](CommandContext &ctx){
        ctx.require(0, 0);
        view::View *view = ctx.app().view;
        view->get_ruler()->rel_grabbed_cursor();
        view->clear_cursors();
        view->show_cursors(false);
        emit view->cursor_update();
        view->viewport_update();
    }, NULL);

    r.add(":CURSor:SHOW", CMD_NEED_DEVICE, [](CommandContext &ctx){
        ctx.require(1, 1);
        ctx.app().view->show_cursors(ctx.boolean(0));
    }, [](CommandContext &ctx){
        ctx.reply_bool(ctx.app().view->cursors_shown());
    }, "ON|OFF");

    r.add(":CURSor#:POSition", CMD_NEED_DEVICE, [](CommandContext &ctx){
        ctx.require(1, 1);
        view::View *view = ctx.app().view;
        int i = cursor_index(ctx);
        view->get_cursor_by_index(i)->set_index(ctx.integer(0, 0, std::numeric_limits<qint64>::max()));
        emit view->cursor_moved();
        view->viewport_update();
    }, [](CommandContext &ctx){
        ctx.reply_int(ctx.app().view->get_cursor_samples(cursor_index(ctx)));
    }, "<sample>");

    // Time relative to the trigger, in seconds, as the cursor list shows it.
    r.add(":CURSor#:TIME", CMD_NEED_DEVICE, NULL, [](CommandContext &ctx){
        int64_t s = ctx.app().view->get_cursor_samples(cursor_index(ctx), true);
        ctx.reply_number(samples_to_seconds(ctx.app(), s));
    });

    r.add(":CURSor#:DELete", CMD_NEED_DEVICE, [](CommandContext &ctx){
        ctx.require(0, 0);
        view::View *view = ctx.app().view;
        view::Cursor *cursor = view->get_cursor_by_index(cursor_index(ctx));
        // The ruler may be dragging it.
        view->get_ruler()->rel_grabbed_cursor();
        view->del_cursor(cursor);
        if (view->get_cursorList().empty())
            view->show_cursors(false);
        view->viewport_update();
    }, NULL);

    // The cursor list's go-to button.
    r.add(":CURSor#:GOTO", CMD_NEED_DEVICE, [](CommandContext &ctx){
        ctx.require(0, 0);
        ctx.app().view->set_cursor_middle(cursor_index(ctx));
    }, NULL);

    //------------------------------------------------------------ measure dock

    // Time and samples between two cursors (cursor 2 minus cursor 1).
    r.add(":MEASure:DELTa", CMD_NEED_DEVICE, NULL, [](CommandContext &ctx){
        ctx.require(2, 2);
        view::View *view = ctx.app().view;
        int c1 = cursor_param(ctx, 0, false);
        int c2 = cursor_param(ctx, 1, false);
        int64_t delta = view->get_cursor_samples(c2 - 1) - view->get_cursor_samples(c1 - 1);
        ctx.reply(QString("%1,%2").arg(format_number(samples_to_seconds(ctx.app(), delta))).arg(delta));
    }, "<cursor1>,<cursor2>");

    // Rising, falling and total edges of a logic channel between cursors.
    r.add(":MEASure:EDGes", CMD_LOGIC, NULL, [](CommandContext &ctx){
        ctx.require(3, 3);
        view::View *view = ctx.app().view;
        view::LogicSignal *s = find_logic_signal(ctx.app(), ctx.channel(0));
        int c1 = cursor_param(ctx, 1, false);
        int c2 = cursor_param(ctx, 2, false);
        uint64_t rising = 0, falling = 0;
        if (!s->edges(view->get_cursor_samples(c2 - 1), view->get_cursor_samples(c1 - 1), rising, falling))
            throw ScpiException(SCPI_DATA_CORRUPT_OR_STALE, "no data between the cursors");
        ctx.reply(QString("%1,%2,%3").arg(rising).arg(falling).arg(rising + falling));
    }, "CHAN<n>,<cursor1>,<cursor2>");

    register_rows(r, false);
    register_rows(r, true);

    r.add(":MEASure:FLOat", CMD_NEED_DEVICE, [](CommandContext &ctx){
        ctx.require(1, 1);
        ctx.app().measure_dock->set_floating_measure(ctx.boolean(0));
    }, [](CommandContext &ctx){
        ctx.reply_bool(ctx.app().measure_dock->floating_measure());
    }, "ON|OFF");

    //------------------------------------------------------------ DSO bar

    // A measurement of a DSO channel, in V, s, Hz, % or a count; NaN where
    // the bar shows "--".
    r.add(":MEASure:VALue", CMD_DSO, NULL, [](CommandContext &ctx){
        ctx.require(2, 2);
        int type = ctx.choice(0, measure_types) + 1;
        view::DsoSignal *s = measure_source(ctx, 1);
        s->update_measure();
        bool valid = false;
        double v = s->measure_value((DSO_MEASURE_TYPE)type, valid);
        reply_or_nan(ctx, valid, v);
    }, "<type>,CHAN<n>");

    r.add(":MEASure:TYPEs", 0, NULL, [](CommandContext &ctx){
        QStringList list;
        for (const QString &t : measure_types)
            list.append(short_form(t));
        ctx.reply(list.join(","));
    });

    // The ten slots of the DSO measurement bar (the DsoMeasure dialog).
    r.add(":MEASure:SLOT#", CMD_DSO, [](CommandContext &ctx){
        ctx.require(2, 2);
        int slot = measure_slot(ctx);
        int type = ctx.choice(0, measure_types) + 1;
        view::DsoSignal *s = measure_source(ctx, 1);
        ctx.app().view->get_viewstatus()->set_measure(slot, false, s->get_index(), (DSO_MEASURE_TYPE)type);
    }, [](CommandContext &ctx){
        int sig, type;
        ctx.app().view->get_viewstatus()->measure_slot(measure_slot(ctx), sig, type);
        if (sig < 0 || type <= DSO_MS_BEGIN || type >= DSO_MS_END)
            ctx.reply("NONE");
        else
            ctx.reply(QString("%1,CHAN%2").arg(short_form(measure_types[type - 1])).arg(sig));
    }, "<type>,CHAN<n>");

    r.add(":MEASure:SLOT#:CLEar", CMD_DSO, [](CommandContext &ctx){
        ctx.require(0, 0);
        ctx.app().view->get_viewstatus()->clear_measure(measure_slot(ctx));
    }, NULL);

    //------------------------------------------------------------ analyses

    // The DSO histogram dialog: value and period distributions as JSON.
    r.add(":MEASure:HISTogram", CMD_DSO, NULL, [](CommandContext &ctx){
        ctx.require(1, 1);
        view::DsoSignal *s = measure_source(ctx, 0);
        view::DsoHistogramData h = view::dso_histogram(s, session_samplerate(ctx));
        if (!h.valid)
            throw ScpiException(SCPI_DATA_CORRUPT_OR_STALE, "no captured data");

        QJsonObject o;
        o["samples"] = (double)h.samples;
        o["vmin_mv"] = h.vmin;
        o["vmax_mv"] = h.vmax;
        o["vmean_mv"] = h.vmean;
        QJsonArray vb;
        for (double b : h.value_bins)
            vb.append(b);
        o["value_bins"] = vb;
        o["edges"] = (double)h.edges;
        if (h.have_jitter){
            o["period_min_ns"] = h.pmin;
            o["period_max_ns"] = h.pmax;
            o["period_mean_ns"] = h.pmean;
            o["rms_jitter_ns"] = h.rms_jitter;
            o["pk_jitter_ns"] = h.pk_jitter;
            QJsonArray pb;
            for (double b : h.period_bins)
                pb.append(b);
            o["period_bins"] = pb;
        }
        ctx.reply(QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
    }, "CHAN<n>");

    // The channel-to-channel dialog. NaN where it shows "--".
    r.add(":MEASure:PHASe", CMD_DSO, NULL, [](CommandContext &ctx){
        view::DsoChannelCompare c = compare_channels(ctx);
        reply_or_nan(ctx, c.have_phase, c.phase);
    }, "CHAN<a>,CHAN<b>");

    r.add(":MEASure:DELay", CMD_DSO, NULL, [](CommandContext &ctx){
        view::DsoChannelCompare c = compare_channels(ctx);
        reply_or_nan(ctx, c.have_delay, c.delay / 1e9);
    }, "CHAN<a>,CHAN<b>");

    r.add(":MEASure:SKEW", CMD_DSO, NULL, [](CommandContext &ctx){
        view::DsoChannelCompare c = compare_channels(ctx);
        reply_or_nan(ctx, c.have_skew, c.skew / 1e9);
    }, "CHAN<a>,CHAN<b>");

    //------------------------------------------------------------ search

    static const QStringList search_values = {"X", "LOW", "HIGH", "RISE", "FALL", "EDGE"};
    static const char *search_codes[] = {"X", "0", "1", "R", "F", "C"};

    // The search dialog's value for one logic channel.
    r.add(":SEARch:CHANnel#", CMD_LOGIC, [](CommandContext &ctx){
        ctx.require(1, 1);
        suffix_logic_signal(ctx);
        dock::SearchDock *dock = ctx.app().search_dock;
        std::map<uint16_t, QString> pattern = dock->pattern();
        // The dialog lists every logic channel; start from all X.
        for (view::Signal *s : ctx.app().session->get_signals()){
            if (s->signal_type() == SR_CHANNEL_LOGIC && pattern.find(s->get_index()) == pattern.end())
                pattern[s->get_index()] = "X";
        }
        pattern[ctx.suffix()] = search_codes[ctx.choice(0, search_values)];
        dock->set_pattern(pattern);
    }, [](CommandContext &ctx){
        suffix_logic_signal(ctx);
        std::map<uint16_t, QString> pattern = ctx.app().search_dock->pattern();
        auto it = pattern.find(ctx.suffix());
        QString code = it == pattern.end() ? "X" : it->second.toUpper();
        for (int i = 0; i < search_values.size(); i++){
            if (code == search_codes[i])
                ctx.reply(short_form(search_values[i]));
        }
        if (!ctx.has_reply())
            ctx.reply("X");
    }, "X|LOW|HIGH|RISE|FALL|EDGE");

    r.add(":SEARch:CLEar", CMD_LOGIC, [](CommandContext &ctx){
        ctx.require(0, 0);
        std::map<uint16_t, QString> pattern;
        for (view::Signal *s : ctx.app().session->get_signals()){
            if (s->signal_type() == SR_CHANNEL_LOGIC)
                pattern[s->get_index()] = "X";
        }
        ctx.app().search_dock->set_pattern(pattern);
    }, NULL);

    // Next / previous match: the sample index, -1 when there is none. The
    // view moves to it, as the dock's buttons do.
    for (int k = 0; k < 2; k++)
    {
        bool next = k == 0;
        r.add(next ? ":SEARch:NEXT" : ":SEARch:PREVious", CMD_LOGIC | CMD_QUERY_STOPPED, NULL, [next](CommandContext &ctx){
            ctx.require(0, 0);
            dock::SearchDock *dock = ctx.app().search_dock;
            if (dock->is_busy())
                throw ScpiException(SCPI_EXECUTION_ERROR, "a search is running");

            auto job = std::make_shared<dock::SearchDock::SearchJob>();
            QString error;
            if (!dock->prepare_search(next, *job, error)){
                if (!error.isEmpty())
                    throw ScpiException(SCPI_DATA_CORRUPT_OR_STALE, error);
                ctx.reply_int(-1);
                return;
            }

            RemoteController *ctl = ctx.controller();
            std::shared_ptr<DeferredReply> reply = ctx.defer();
            auto found = std::make_shared<bool>(false);

            ctl->run_job([job, found](){
                *found = dock::SearchDock::run_search(*job);
            }, [dock, reply, job, found](){
                dock->finish_search(*job, *found);
                reply->complete(format_int(*found ? job->pos : -1).toUtf8());
            });
        });
    }
}

} // namespace remote
} // namespace pv
