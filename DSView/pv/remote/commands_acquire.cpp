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

// Capture control and the sampling toolbar: :RUN, :SINGle, :STOP and the
// :ACQuire subsystem.

#include "commands.h"
#include "remotecontroller.h"

#include "../sigsession.h"
#include "../deviceagent.h"
#include "../toolbars/samplingbar.h"
#include "../dock/triggerdock.h"
#include "../data/snapshot.h"

#include <limits>
#include <type_traits>
#include <math.h>

namespace pv {
namespace remote {

// The index of the smallest listed value that is at least v: a script
// asking for 6 s wants at least 6 s, not an error. -1 if v is outside the
// list's range; below it is most likely a unit mistake ("10M" is 10 mHz).
// Durations are compared with a little slack for rounding errors.
template <typename T>
static int round_up_index(const std::vector<T> &list, double v)
{
    const double slack = std::is_floating_point<T>::value ? 1e-9 : 0;
    int best = -1;
    bool below_all = true;
    for (size_t i = 0; i < list.size(); i++){
        if ((double)list[i] <= v * (1 + slack))
            below_all = false;
        if ((double)list[i] >= v * (1 - slack) && (best < 0 || list[i] < list[best]))
            best = (int)i;
    }
    return below_all ? -1 : best;
}

static void start_capture(CommandContext &ctx, bool instant)
{
    AppHandles &app = ctx.app();

    ctx.require(0, 0);

    if (app.session->is_working())
        throw ScpiException(SCPI_INIT_IGNORED, "capture running");
    if (app.session->is_doing_action() || app.session->is_saving())
        throw ScpiException(SCPI_EXECUTION_ERROR, "busy");
    if (!app.device->have_enabled_channel())
        throw ScpiException(SCPI_SETTINGS_CONFLICT, "no channel enabled");

    // A mode change can leave more channels on than stream mode allows.
    const int limit = stream_channel_limit(app);
    if (limit >= 0){
        int on = 0;
        for (sr_channel *p : device_probes(app))
            on += p->enabled ? 1 : 0;
        if (on > limit)
            throw ScpiException(SCPI_SETTINGS_CONFLICT,
                QString("stream mode allows %1 channels, %2 are enabled").arg(limit).arg(on));
    }

    QString error;
    bool ok = app.sampling_bar->start_capture_checked(instant, false, &error);

    if (!ok)
        throw ScpiException(SCPI_EXECUTION_ERROR, error);

    // DSO and ANALOG runs, and LOGIC loop mode, go on until :STOP, so *OPC
    // does not wait for those; :SINGle captures one DSO frame.
    if (!instant && (app.device->get_work_mode() != LOGIC || app.session->is_loop_mode()))
        return;

    // The start may already have failed and ended (synchronously, on this
    // thread); then there is nothing to wait for.
    int op = ctx.controller()->begin_operation(ctx.connection(), "capture");
    if (!app.session->is_working())
        ctx.controller()->end_operation(op);
}

static const QStringList collect_mode_names = {"SINGle", "REPeat", "LOOP"};
static const int collect_modes[] = {COLLECT_SINGLE, COLLECT_REPEAT, COLLECT_LOOP};

static uint64_t captured_samples(AppHandles &app)
{
    data::Snapshot *snap = mode_snapshot(app);
    return snap->empty() ? 0 : snapshot_samples(app.device->get_work_mode(), snap);
}

// The capture length, as the sample count selector shows it: seconds, or
// seconds per division in DSO mode.
static void reply_duration(CommandContext &ctx)
{
    ctx.reply_number(ctx.app().sampling_bar->selected_duration() / SR_SEC(1));
}

// The durations the sample count selector offers, in ns.
static std::vector<double> duration_values(toolbars::SamplingBar *bar)
{
    std::vector<double> list;
    for (const toolbars::SamplingBar::DurationChoice &c : bar->duration_choices())
        list.push_back(c.duration);
    return list;
}

static void reply_duration_list(CommandContext &ctx)
{
    QStringList list;
    for (double v : duration_values(ctx.app().sampling_bar))
        list.append(format_number(v / SR_SEC(1)));
    ctx.reply(list.join(","));
}

void register_acquire_commands(CommandRegistry &r)
{
    r.add(":RUN", CMD_NEED_DEVICE, [](CommandContext &ctx){
        start_capture(ctx, false);
    }, NULL);

    // "Single" in DSO mode, "Instant" in LOGIC mode; ANALOG has no such button.
    r.add(":SINGle", CMD_LOGIC | CMD_DSO, [](CommandContext &ctx){
        start_capture(ctx, true);
    }, NULL);

    r.add(":STOP", CMD_NO_GUARD, [](CommandContext &ctx){
        ctx.require(0, 0);
        if (ctx.app().session->is_working()){
            ctx.controller()->capture_stopped();
            ctx.app().session->stop_capture();
        }
    }, NULL);

    r.add(":ACQuire:STATe", 0, NULL, [](CommandContext &ctx){
        SigSession *s = ctx.app().session;
        if (s->is_saving())
            ctx.reply("SAVE");
        else if (!s->is_working())
            ctx.reply("STOP");
        else if (s->is_triged() || s->is_instant() || ctx.app().device->get_work_mode() == ANALOG)
            ctx.reply("RUN");
        else
            ctx.reply("WAIT");
    });

    r.add(":TRIGger:STATus", 0, NULL, [](CommandContext &ctx){
        SigSession *s = ctx.app().session;
        if (!s->is_working())
            ctx.reply("STOP");
        else if (s->is_triged())
            ctx.reply("TD");
        else
            ctx.reply("WAIT");
    });

    r.add(":ACQuire:PROGress", 0, NULL, [](CommandContext &ctx){
        SigSession *s = ctx.app().session;
        if (!s->is_working()){
            ctx.reply_int(captured_samples(ctx.app()) > 0 ? 100 : 0);
            return;
        }
        bool triggered = false;
        int progress = 0;
        if (!s->get_capture_status(triggered, progress))
            progress = 0;
        ctx.reply_int(qBound(0, progress, 100));
    });

    r.add(":ACQuire:POINts:ACTual", 0, NULL, [](CommandContext &ctx){
        ctx.reply_int((qint64)captured_samples(ctx.app()));
    });

    //------------------------------------------------------------ toolbar

    // The single / repeat / loop menu of the Start button.
    r.add(":ACQuire:MODE", CMD_LOGIC | CMD_NOT_FILE | CMD_STOPPED, [](CommandContext &ctx){
        ctx.require(1, 1);
        int mode = collect_modes[ctx.choice(0, collect_mode_names)];
        AppHandles &app = ctx.app();

        if (!app.sampling_bar->collect_mode_available(mode))
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "LOOP needs stream mode");

        // The GUI fixes the repeat interval at 0.1 s in stream and demo mode.
        if (mode == COLLECT_REPEAT && (app.device->is_stream_mode() || app.device->is_demo()))
            app.session->set_repeat_intvl(0.1);

        app.sampling_bar->apply_collect_mode(mode);
    }, [](CommandContext &ctx){
        int mode = ctx.app().session->get_collect_mode();
        for (int i = 0; i < collect_mode_names.size(); i++){
            if (collect_modes[i] == mode)
                ctx.reply_choice(collect_mode_names[i]);
        }
    }, "SINGle|REPeat|LOOP");

    // The Interval dialog of repeat mode.
    r.add(":ACQuire:REPeat:INTerval", CMD_LOGIC | CMD_NOT_FILE | CMD_STOPPED, [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        double v = ctx.number(0, 0.1, 10.0);
        if (app.device->is_stream_mode() || app.device->is_demo())
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "fixed at 0.1 s in stream mode");
        app.session->set_repeat_intvl(round(v * 10) / 10);
    }, [](CommandContext &ctx){
        ctx.reply_number(ctx.app().session->get_repeat_intvl());
    }, "<0.1..10 s>");

    r.add(":ACQuire:SRATe", CMD_NEED_DEVICE | CMD_STOPPED, [](CommandContext &ctx){
        ctx.require(1, 1);
        toolbars::SamplingBar *bar = ctx.app().sampling_bar;
        if (!bar->sample_rate_selectable())
            throw ScpiException(SCPI_SETTINGS_CONFLICT,
                ctx.app().device->get_work_mode() == DSO ? "set by :TIMebase:SCALe in DSO mode" : "the sample rate can't be changed now");

        double v = ctx.number(0);
        std::vector<uint64_t> rates = bar->sample_rate_choices();
        int i = round_up_index(rates, v);
        if (v <= 0 || i < 0 || !bar->select_sample_rate(rates[i]))
            throw ScpiException(SCPI_DATA_OUT_OF_RANGE, format_number(v) + " Hz; see :ACQuire:SRATe:LIST?");
    }, [](CommandContext &ctx){
        ctx.reply_int((qint64)ctx.app().sampling_bar->selected_sample_rate());
    }, "<Hz>");

    r.add(":ACQuire:SRATe:LIST", CMD_NEED_DEVICE, NULL, [](CommandContext &ctx){
        QStringList list;
        for (uint64_t v : ctx.app().sampling_bar->sample_rate_choices())
            list.append(format_int((qint64)v));
        ctx.reply(list.join(","));
    });

    // The capture length, in seconds: what the sample count selector holds.
    r.add(":ACQuire:TIME", CMD_LOGIC | CMD_ANALOG | CMD_STOPPED, [](CommandContext &ctx){
        ctx.require(1, 1);
        toolbars::SamplingBar *bar = ctx.app().sampling_bar;
        if (!bar->duration_selectable())
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "the capture length can't be changed now");

        double v = ctx.number(0);
        std::vector<double> durations = duration_values(bar);
        int i = round_up_index(durations, v * SR_SEC(1));
        if (v <= 0 || i < 0 || !bar->select_duration(durations[i]))
            throw ScpiException(SCPI_DATA_OUT_OF_RANGE, format_number(v) + " s; see :ACQuire:TIME:LIST?");
    }, reply_duration, "<s>");

    r.add(":ACQuire:TIME:LIST", CMD_LOGIC | CMD_ANALOG, NULL, reply_duration_list);

    // The sample count the selected length gives at the selected rate.
    r.add(":ACQuire:POINts", CMD_LOGIC | CMD_ANALOG | CMD_STOPPED, [](CommandContext &ctx){
        ctx.require(1, 1);
        toolbars::SamplingBar *bar = ctx.app().sampling_bar;
        if (!bar->duration_selectable())
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "the capture length can't be changed now");

        qint64 n = ctx.integer(0, 1, std::numeric_limits<qint64>::max());
        uint64_t rate = bar->selected_sample_rate();
        std::vector<double> durations = duration_values(bar);
        std::vector<uint64_t> counts;
        for (double d : durations)
            counts.push_back(toolbars::SamplingBar::sample_count_for(d, rate));
        int i = round_up_index(counts, (double)n);
        if (i < 0 || !bar->select_duration(durations[i]))
            throw ScpiException(SCPI_DATA_OUT_OF_RANGE, QString("%1 samples; see :ACQuire:POINts:LIST?").arg(n));
    }, [](CommandContext &ctx){
        toolbars::SamplingBar *bar = ctx.app().sampling_bar;
        ctx.reply_int((qint64)toolbars::SamplingBar::sample_count_for(bar->selected_duration(), bar->selected_sample_rate()));
    }, "<samples>");

    r.add(":ACQuire:POINts:LIST", CMD_LOGIC | CMD_ANALOG, NULL, [](CommandContext &ctx){
        toolbars::SamplingBar *bar = ctx.app().sampling_bar;
        uint64_t rate = bar->selected_sample_rate();
        QStringList list;
        for (double d : duration_values(bar))
            list.append(format_int((qint64)toolbars::SamplingBar::sample_count_for(d, rate)));
        ctx.reply(list.join(","));
    });

    // Whether the selected length needs RLE compression ("(RLE)" entries).
    r.add(":ACQuire:RLE", CMD_LOGIC, NULL, [](CommandContext &ctx){
        ctx.reply_bool(ctx.app().sampling_bar->selected_duration_uses_rle());
    });

    // DSO time per division: the sample count selector in DSO mode, also
    // changed by zooming the view. It stays available while a non-instant
    // capture runs, as in the GUI.
    r.add(":TIMebase:SCALe", CMD_DSO, [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        if (app.session->is_working() && app.session->is_instant())
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "capture running");
        if (!app.sampling_bar->duration_selectable())
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "the timebase can't be changed now");

        double v = ctx.number(0);
        if (!app.sampling_bar->select_duration(v * SR_SEC(1)))
            throw ScpiException(SCPI_DATA_OUT_OF_RANGE, format_number(v) + " s/div; see :TIMebase:SCALe:LIST?");
    }, reply_duration, "<s/div>");

    r.add(":TIMebase:SCALe:LIST", CMD_DSO, NULL, reply_duration_list);
}

} // namespace remote
} // namespace pv
