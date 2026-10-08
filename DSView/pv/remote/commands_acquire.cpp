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
#include "remoteconnection.h"

#include "../sigsession.h"
#include "../deviceagent.h"
#include "../toolbars/samplingbar.h"
#include "../dock/triggerdock.h"
#include "../data/snapshot.h"
#include "../data/logicsnapshot.h"

#include <math.h>

namespace pv {
namespace remote {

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

    QString error;
    app.trigger_dock->set_prompts_enabled(false);
    bool ok = app.sampling_bar->start_capture_checked(instant, false, &error);
    app.trigger_dock->set_prompts_enabled(true);

    if (!ok)
        throw ScpiException(SCPI_EXECUTION_ERROR, error);

    // DSO and ANALOG run continuously until :STOP, so *OPC does not wait
    // for those; :SINGle captures one DSO frame.
    if (!instant && app.device->get_work_mode() != LOGIC)
        return;

    // The start may already have failed and ended (synchronously, on this
    // thread); then there is nothing to wait for.
    int op = ctx.controller()->begin_operation(ctx.connection(), "capture");
    if (!app.session->is_working())
        ctx.controller()->end_operation(op);
}

static uint64_t captured_samples(AppHandles &app)
{
    int mode = app.device->get_work_mode();
    int type = mode == LOGIC ? SR_CHANNEL_LOGIC : (mode == DSO ? SR_CHANNEL_DSO : SR_CHANNEL_ANALOG);

    data::Snapshot *snap = app.session->get_snapshot(type);
    if (snap == NULL || snap->empty())
        return 0;
    return mode == LOGIC ? snap->get_ring_sample_count() : snap->get_sample_count();
}

void register_acquire_commands(CommandRegistry &r, RemoteController *ctl)
{
    (void)ctl;

    r.add(":RUN", CMD_NEED_DEVICE, [](CommandContext &ctx){
        start_capture(ctx, false);
    }, NULL);

    // "Single" in DSO mode, "Instant" in LOGIC mode; ANALOG has no such button.
    r.add(":SINGle", CMD_LOGIC | CMD_DSO, [](CommandContext &ctx){
        start_capture(ctx, true);
    }, NULL);

    r.add(":STOP", CMD_NO_GUARD, [](CommandContext &ctx){
        ctx.require(0, 0);
        if (ctx.app().session->is_working())
            ctx.app().session->stop_capture();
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
        static const int modes[] = {COLLECT_SINGLE, COLLECT_REPEAT, COLLECT_LOOP};
        int mode = modes[ctx.choice(0, {"SINGle", "REPeat", "LOOP"})];
        AppHandles &app = ctx.app();

        if (!app.sampling_bar->collect_mode_available(mode))
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "LOOP needs stream mode");

        // The GUI fixes the repeat interval at 0.1 s in stream and demo mode.
        if (mode == COLLECT_REPEAT && (app.device->is_stream_mode() || app.device->is_demo()))
            app.session->set_repeat_intvl(0.1);

        app.sampling_bar->apply_collect_mode(mode);
    }, [](CommandContext &ctx){
        static const char *names[] = {"SING", "REP", "LOOP"};
        int mode = ctx.app().session->get_collect_mode();
        ctx.reply(names[qBound(0, mode, 2)]);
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
        if (v < 0 || !bar->select_sample_rate((uint64_t)llround(v)))
            throw ScpiException(SCPI_DATA_OUT_OF_RANGE, format_number(v) + " Hz; see :ACQuire:SRATe:LIST?");
    }, [](CommandContext &ctx){
        ctx.reply_int((qint64)ctx.app().sampling_bar->selected_sample_rate());
    }, "<Hz>");

    r.add(":ACQuire:SRATe:LIST", CMD_NEED_DEVICE, NULL, [](CommandContext &ctx){
        QStringList list;
        for (uint64_t v : ctx.app().sampling_bar->sample_rate_values())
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
        if (!bar->select_duration(v * SR_SEC(1)))
            throw ScpiException(SCPI_DATA_OUT_OF_RANGE, format_number(v) + " s; see :ACQuire:TIME:LIST?");
    }, [](CommandContext &ctx){
        ctx.reply_number(ctx.app().sampling_bar->selected_duration() / SR_SEC(1));
    }, "<s>");

    r.add(":ACQuire:TIME:LIST", CMD_LOGIC | CMD_ANALOG, NULL, [](CommandContext &ctx){
        QStringList list;
        for (double v : ctx.app().sampling_bar->duration_values())
            list.append(format_number(v / SR_SEC(1)));
        ctx.reply(list.join(","));
    });

    // The sample count the selected length gives at the selected rate.
    r.add(":ACQuire:POINts", CMD_LOGIC | CMD_ANALOG | CMD_STOPPED, [](CommandContext &ctx){
        ctx.require(1, 1);
        toolbars::SamplingBar *bar = ctx.app().sampling_bar;
        if (!bar->duration_selectable())
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "the capture length can't be changed now");

        qint64 n = ctx.integer(0, 1, Q_INT64_C(0x7fffffffffffffff));
        uint64_t rate = bar->selected_sample_rate();
        for (double d : bar->duration_values()){
            if (toolbars::SamplingBar::sample_count_for(d, rate) == (uint64_t)n){
                bar->select_duration(d);
                return;
            }
        }
        throw ScpiException(SCPI_DATA_OUT_OF_RANGE, QString("%1 samples; see :ACQuire:POINts:LIST?").arg(n));
    }, [](CommandContext &ctx){
        toolbars::SamplingBar *bar = ctx.app().sampling_bar;
        ctx.reply_int((qint64)toolbars::SamplingBar::sample_count_for(bar->selected_duration(), bar->selected_sample_rate()));
    }, "<samples>");

    r.add(":ACQuire:POINts:LIST", CMD_LOGIC | CMD_ANALOG, NULL, [](CommandContext &ctx){
        toolbars::SamplingBar *bar = ctx.app().sampling_bar;
        uint64_t rate = bar->selected_sample_rate();
        QStringList list;
        for (double d : bar->duration_values())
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
    }, [](CommandContext &ctx){
        ctx.reply_number(ctx.app().sampling_bar->selected_duration() / SR_SEC(1));
    }, "<s/div>");

    r.add(":TIMebase:SCALe:LIST", CMD_DSO, NULL, [](CommandContext &ctx){
        QStringList list;
        for (double v : ctx.app().sampling_bar->duration_values())
            list.append(format_number(v / SR_SEC(1)));
        ctx.reply(list.join(","));
    });
}

} // namespace remote
} // namespace pv
