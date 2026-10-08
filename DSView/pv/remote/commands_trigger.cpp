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

// Triggers. LOGIC: the trigger dock (simple, advanced stages, serial) and
// the per-channel trigger in the channel headers; these settings live in
// the GUI and reach the device when a capture starts. DSO: the DSO trigger
// dock, written to the device at once, and the trigger level per channel.

#include "commands.h"
#include "remotecontroller.h"

#include <QRegularExpression>
#include <math.h>

#include "../sigsession.h"
#include "../deviceagent.h"
#include "../view/view.h"
#include "../view/signal.h"
#include "../view/logicsignal.h"
#include "../dock/triggerdock.h"
#include "../dock/dsotriggerdock.h"

namespace pv {
namespace remote {

static const int logic_trig = CMD_LOGIC | CMD_STOPPED;

// "X01RFC" patterns, 16 channels, MSB (channel 15) first as the dock shows
// them. Spaces are optional on input; the dock stores "X X X ...".
static QString dock_pattern(CommandContext &ctx, int param, const QString &chars)
{
    QString p = ctx.string(param).toUpper();
    p.remove(' ');
    QRegularExpression rx("^[" + chars + "]{16}$");
    if (!rx.match(p).hasMatch())
        throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE,
                            QString("16 characters of %1, channel 15 first").arg(chars));

    QStringList list;
    for (QChar c : p)
        list.append(QString(c));
    return list.join(" ");
}

static QString compact_pattern(const QJsonValue &v)
{
    QString s = v.toString();
    s.remove(' ');
    return s;
}

static dock::TriggerDock* trigger_dock(CommandContext &ctx)
{
    return ctx.app().trigger_dock;
}

static void require_32ch(CommandContext &ctx)
{
    if (trigger_dock(ctx)->channel_count() != 32)
        throw ScpiException(SCPI_SETTINGS_CONFLICT, "only on 32-channel devices");
}

// A pattern field of the dock: stage values and serial start/stop/clock.
static void add_pattern(CommandRegistry &r, const QString &header, std::function<QString(CommandContext&)> key,
                        const QString &chars, bool ext32)
{
    r.add(header, logic_trig, [=](CommandContext &ctx){
        ctx.require(1, 1);
        if (ext32)
            require_32ch(ctx);
        trigger_dock(ctx)->set_setting(key(ctx), dock_pattern(ctx, 0, chars));
    }, [=](CommandContext &ctx){
        if (ext32)
            require_32ch(ctx);
        ctx.reply_string(compact_pattern(trigger_dock(ctx)->setting(key(ctx))));
    }, "\"<16 x " + chars + ">\"");
}

static QString stage_key(CommandContext &ctx, const char *name)
{
    int stage = ctx.suffix(0);
    if (stage < 0 || stage >= TriggerStages)
        throw ScpiException(SCPI_HEADER_SUFFIX_OUT_OF_RANGE, QString("stages are 0..%1").arg(TriggerStages - 1));
    return QString(name) + QString::number(stage);
}

static int dso_trigger_flags()
{
    return CMD_DSO | CMD_NOT_FILE;
}

static void require_dso_trigger_editable(AppHandles &app)
{
    // The DSO trigger dock disables everything but the position for the
    // demo device.
    if (app.device->is_demo())
        throw ScpiException(SCPI_SETTINGS_CONFLICT, "not available on the demo device");
}

static void dso_set_byte(AppHandles &app, int key, int value)
{
    if (!app.device->set_config_byte(key, value))
        throw ScpiException(SCPI_EXECUTION_ERROR, "the device refused the value");
    app.dso_trigger_dock->update_view();
}

static int dso_get_byte(AppHandles &app, int key)
{
    int v = 0;
    if (!app.device->get_config_byte(key, v))
        throw ScpiException(SCPI_EXECUTION_ERROR, "the device did not report the value");
    return v;
}

void register_trigger_commands(CommandRegistry &r, RemoteController *ctl)
{
    (void)ctl;

    //------------------------------------------------------------ position

    // LOGIC: the trigger dock's position slider (1 .. the device maximum).
    // DSO: the DSO trigger dock's position (1..99), written at once.
    r.add(":TRIGger:POSition", CMD_LOGIC | CMD_DSO | CMD_NOT_FILE, [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();

        if (app.device->get_work_mode() == LOGIC){
            if (app.session->is_working())
                throw ScpiException(SCPI_SETTINGS_CONFLICT, "capture running");
            int max = app.trigger_dock->position_max();
            int pos = (int)ctx.integer(0, 1, max);
            app.trigger_dock->set_setting("triggerPos", pos);
            return;
        }

        // update_view() moves the dock's slider, whose handler also moves
        // the trigger marker of the view.
        int pos = (int)ctx.integer(0, 1, 99);
        dso_set_byte(app, SR_CONF_HORIZ_TRIGGERPOS, pos);
    }, [](CommandContext &ctx){
        AppHandles &app = ctx.app();
        if (app.device->get_work_mode() == LOGIC)
            ctx.reply_int(app.trigger_dock->setting("triggerPos").toInt());
        else
            ctx.reply_int(dso_get_byte(app, SR_CONF_HORIZ_TRIGGERPOS));
    }, "<percent>");

    r.add(":TRIGger:POSition:MAX", CMD_LOGIC | CMD_DSO, NULL, [](CommandContext &ctx){
        AppHandles &app = ctx.app();
        ctx.reply_int(app.device->get_work_mode() == LOGIC ? app.trigger_dock->position_max() : 99);
    });

    //------------------------------------------------------------ LOGIC

    // The simple / advanced radio buttons and the Stage / Serial tab.
    r.add(":TRIGger:TYPE", logic_trig, [](CommandContext &ctx){
        ctx.require(1, 1);
        int type = ctx.choice(0, {"SIMPle", "ADVanced", "SERial"});
        dock::TriggerDock *dock = trigger_dock(ctx);

        if (type == 0){
            dock->set_setting("advTriggerMode", false);
            return;
        }

        QJsonObject ses = dock->get_session();
        ses["advTriggerMode"] = true;
        ses["triggerTab"] = type == 1 ? 0 : 1;
        dock->set_session_quietly(ses);

        // It falls back to simple when the device can't do it.
        if (!dock->is_advanced())
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "advanced triggers need DSLogic hardware, not in stream mode");
    }, [](CommandContext &ctx){
        dock::TriggerDock *dock = trigger_dock(ctx);
        if (!dock->is_advanced())
            ctx.reply("SIMP");
        else
            ctx.reply(dock->setting("triggerTab").toInt() == 0 ? "ADV" : "SER");
    }, "SIMPle|ADVanced|SERial");

    // The trigger area of a logic channel header.
    static const QStringList trig_names = {"X", "RISE", "HIGH", "FALL", "LOW", "EDGE"};

    r.add(":TRIGger:CHANnel#", logic_trig, [](CommandContext &ctx){
        ctx.require(1, 1);
        view::LogicSignal *s = find_logic_signal(ctx.app(), ctx.suffix());
        s->set_trig(ctx.choice(0, trig_names));
        ctx.app().view->header_updated();
    }, [](CommandContext &ctx){
        view::LogicSignal *s = find_logic_signal(ctx.app(), ctx.suffix());
        ctx.reply(trig_names.value((int)s->get_trig(), "X"));
    }, "X|RISE|HIGH|FALL|LOW|EDGE");

    r.add(":TRIGger:CHANnel:CLEar", logic_trig, [](CommandContext &ctx){
        ctx.require(0, 0);
        for (view::Signal *s : ctx.app().session->get_signals()){
            if (s->signal_type() == SR_CHANNEL_LOGIC)
                static_cast<view::LogicSignal*>(s)->set_trig(view::LogicSignal::NONTRIG);
        }
        ctx.app().view->header_updated();
    }, NULL);

    // Advanced trigger stages.
    r.add(":TRIGger:ADVanced:STAGes", logic_trig, [](CommandContext &ctx){
        ctx.require(1, 1);
        int n = (int)ctx.integer(0, 1, TriggerStages);
        trigger_dock(ctx)->set_setting("triggerStages", n - 1);
    }, [](CommandContext &ctx){
        ctx.reply_int(trigger_dock(ctx)->setting("triggerStages").toInt() + 1);
    }, "<1..16>");

    add_pattern(r, ":TRIGger:ADVanced:STAGe#:VALue0", [](CommandContext &ctx){
        return stage_key(ctx, "stageTriggerValue0");
    }, "X01RFC", false);
    add_pattern(r, ":TRIGger:ADVanced:STAGe#:VALue1", [](CommandContext &ctx){
        return stage_key(ctx, "stageTriggerValue1");
    }, "X01RFC", false);
    add_pattern(r, ":TRIGger:ADVanced:STAGe#:VALue0:EXT32", [](CommandContext &ctx){
        return stage_key(ctx, "stageTriggerExt32Value0");
    }, "X01RFC", true);
    add_pattern(r, ":TRIGger:ADVanced:STAGe#:VALue1:EXT32", [](CommandContext &ctx){
        return stage_key(ctx, "stageTriggerExt32Value1");
    }, "X01RFC", true);

    for (int k = 0; k < 2; k++){
        const char *key = k == 0 ? "stageTriggerInv0" : "stageTriggerInv1";
        r.add(k == 0 ? ":TRIGger:ADVanced:STAGe#:INVert0" : ":TRIGger:ADVanced:STAGe#:INVert1", logic_trig,
            [key](CommandContext &ctx){
                ctx.require(1, 1);
                trigger_dock(ctx)->set_setting(stage_key(ctx, key), ctx.boolean(0) ? 1 : 0);
            }, [key](CommandContext &ctx){
                ctx.reply_bool(trigger_dock(ctx)->setting(stage_key(ctx, key)).toInt() != 0);
            }, "ON|OFF");
    }

    r.add(":TRIGger:ADVanced:STAGe#:LOGic", logic_trig, [](CommandContext &ctx){
        ctx.require(1, 1);
        trigger_dock(ctx)->set_setting(stage_key(ctx, "stageTriggerLogic"), ctx.choice(0, {"OR", "AND"}));
    }, [](CommandContext &ctx){
        ctx.reply(trigger_dock(ctx)->setting(stage_key(ctx, "stageTriggerLogic")).toInt() == 0 ? "OR" : "AND");
    }, "OR|AND");

    r.add(":TRIGger:ADVanced:STAGe#:CONTiguous", logic_trig, [](CommandContext &ctx){
        ctx.require(1, 1);
        trigger_dock(ctx)->set_setting(stage_key(ctx, "stageTriggerContiguous"), ctx.boolean(0));
    }, [](CommandContext &ctx){
        ctx.reply_bool(trigger_dock(ctx)->setting(stage_key(ctx, "stageTriggerContiguous")).toBool());
    }, "ON|OFF");

    r.add(":TRIGger:ADVanced:STAGe#:COUNt", logic_trig, [](CommandContext &ctx){
        ctx.require(1, 1);
        trigger_dock(ctx)->set_setting(stage_key(ctx, "stageTriggerCount"), (double)ctx.integer(0, 1, INT32_MAX));
    }, [](CommandContext &ctx){
        ctx.reply_int((qint64)trigger_dock(ctx)->setting(stage_key(ctx, "stageTriggerCount")).toDouble());
    }, "<count>");

    // Serial trigger.
    add_pattern(r, ":TRIGger:SERial:STARt", [](CommandContext &){ return QString("serialTriggerStart"); }, "X01RFC", false);
    add_pattern(r, ":TRIGger:SERial:STOP", [](CommandContext &){ return QString("serialTriggerStop"); }, "X01RFC", false);
    add_pattern(r, ":TRIGger:SERial:CLOCk", [](CommandContext &){ return QString("serialTriggerClock"); }, "X01RFC", false);
    add_pattern(r, ":TRIGger:SERial:STARt:EXT32", [](CommandContext &){ return QString("serialTriggerExt32Start"); }, "X01RFC", true);
    add_pattern(r, ":TRIGger:SERial:STOP:EXT32", [](CommandContext &){ return QString("serialTriggerExt32Stop"); }, "X01RFC", true);
    add_pattern(r, ":TRIGger:SERial:CLOCk:EXT32", [](CommandContext &){ return QString("serialTriggerExt32Clock"); }, "X01RFC", true);
    add_pattern(r, ":TRIGger:SERial:DATA:VALue", [](CommandContext &){ return QString("serialTriggerData"); }, "X01", false);

    r.add(":TRIGger:SERial:DATA:CHANnel", logic_trig, [](CommandContext &ctx){
        ctx.require(1, 1);
        int ch = ctx.channel(0);
        if (ch < 0 || ch >= trigger_dock(ctx)->channel_count())
            throw ScpiException(SCPI_DATA_OUT_OF_RANGE, "no such channel");
        trigger_dock(ctx)->set_setting("serialTriggerChannel", ch);
    }, [](CommandContext &ctx){
        ctx.reply_int(trigger_dock(ctx)->setting("serialTriggerChannel").toInt());
    }, "<channel>");

    r.add(":TRIGger:SERial:DATA:BITS", logic_trig, [](CommandContext &ctx){
        ctx.require(1, 1);
        trigger_dock(ctx)->set_setting("serialTriggerBits", (int)ctx.integer(0, 1, 16) - 1);
    }, [](CommandContext &ctx){
        ctx.reply_int(trigger_dock(ctx)->setting("serialTriggerBits").toInt() + 1);
    }, "<1..16>");

    //------------------------------------------------------------ DSO

    static const QStringList sources = {"AUTO", "CHAN0", "CHAN1", "AND", "OR"};

    r.add(":TRIGger:SOURce", dso_trigger_flags(), [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        require_dso_trigger_editable(app);
        int src = ctx.choice(0, sources);

        // DsoTriggerDock::check_trig_channel(): disabled channels can't trigger.
        bool b0 = app.device->channel_is_enable(0);
        bool b1 = app.device->channel_is_enable(1);
        if ((src == DSO_TRIGGER_CH0 && !b0) || (src == DSO_TRIGGER_CH1 && !b1)
                || (src == DSO_TRIGGER_CH0A1 && (!b0 || !b1)))
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "disabled channels can't be used for triggering");

        dso_set_byte(app, SR_CONF_TRIGGER_SOURCE, src);
    }, [](CommandContext &ctx){
        ctx.reply(sources.value(dso_get_byte(ctx.app(), SR_CONF_TRIGGER_SOURCE) & 0x0f, "AUTO"));
    }, "AUTO|CHAN0|CHAN1|AND|OR");

    // The channel combo box used with the AUTO source.
    r.add(":TRIGger:SOURce:CHANnel", dso_trigger_flags(), [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        require_dso_trigger_editable(app);
        int ch = ctx.channel(0);
        find_dso_signal(app, ch);
        dso_set_byte(app, SR_CONF_TRIGGER_CHANNEL, ch);
    }, [](CommandContext &ctx){
        ctx.reply_int(dso_get_byte(ctx.app(), SR_CONF_TRIGGER_CHANNEL));
    }, "<channel>");

    r.add(":TRIGger:SLOPe", dso_trigger_flags(), [](CommandContext &ctx){
        ctx.require(1, 1);
        require_dso_trigger_editable(ctx.app());
        dso_set_byte(ctx.app(), SR_CONF_TRIGGER_SLOPE, ctx.choice(0, {"POSitive", "NEGative"}));
    }, [](CommandContext &ctx){
        ctx.reply(dso_get_byte(ctx.app(), SR_CONF_TRIGGER_SLOPE) == 0 ? "POS" : "NEG");
    }, "POSitive|NEGative");

    // The hold-off slider and unit: steps of 100 ns up to 99.9 us, 100 us
    // up to 99.9 ms, 100 ms up to 1 s.
    r.add(":TRIGger:HOLDoff", dso_trigger_flags(), [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        require_dso_trigger_editable(app);
        double ns = ctx.number(0, 0.0, 1.0) * 1e9;
        double step = ns <= 99900 ? 100 : (ns <= 99900000 ? 100000 : 100000000);
        uint64_t holdoff = (uint64_t)(llround(ns / step) * step);

        if (!app.device->set_config_uint64(SR_CONF_TRIGGER_HOLDOFF, holdoff))
            throw ScpiException(SCPI_EXECUTION_ERROR, "the device refused the value");
        app.dso_trigger_dock->update_view();
    }, [](CommandContext &ctx){
        uint64_t holdoff = 0;
        ctx.app().device->get_config_uint64(SR_CONF_TRIGGER_HOLDOFF, holdoff);
        ctx.reply_number(holdoff / 1e9);
    }, "<0..1 s>");

    r.add(":TRIGger:SENSitivity", dso_trigger_flags(), [](CommandContext &ctx){
        ctx.require(1, 1);
        require_dso_trigger_editable(ctx.app());
        dso_set_byte(ctx.app(), SR_CONF_TRIGGER_MARGIN, (int)ctx.integer(0, 0, 15));
    }, [](CommandContext &ctx){
        ctx.reply_int(dso_get_byte(ctx.app(), SR_CONF_TRIGGER_MARGIN));
    }, "<0..15>");
}

} // namespace remote
} // namespace pv
