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
    return snap->get_ring_sample_count();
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
        else if (s->is_triged() || s->is_instant())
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
}

} // namespace remote
} // namespace pv
