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

// Channels: the channel section of the Options dialog, the channel headers
// of the view (name, colour, order, DSO enable / V/div / coupling / probe
// factor / zero / trigger level) and the analog probe options.

#include "commands.h"
#include "remotecontroller.h"

#include <algorithm>
#include <math.h>
#include <QColor>
#include <glib.h>

#include "../sigsession.h"
#include "../deviceagent.h"
#include "../toolbars/samplingbar.h"
#include "../view/view.h"
#include "../view/signal.h"
#include "../view/logicsignal.h"
#include "../view/dsosignal.h"
#include "../view/analogsignal.h"
#include "../view/dsldial.h"

namespace pv {
namespace remote {

static void refresh_view(AppHandles &app)
{
    app.view->set_all_update(true);
    app.view->viewport_update();
    app.view->header_updated();
}

static std::vector<sr_channel*> device_probes(AppHandles &app)
{
    std::vector<sr_channel*> list;
    for (const GSList *l = app.device->get_channels(); l; l = l->next)
        list.push_back((sr_channel*)l->data);
    return list;
}

static sr_channel* find_probe(AppHandles &app, int index)
{
    for (sr_channel *p : device_probes(app)){
        if (p->index == index)
            return p;
    }
    throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, QString("no channel %1").arg(index));
}

static view::Signal* signal_or_null(AppHandles &app, int index)
{
    for (view::Signal *s : app.session->get_signals()){
        if (s->get_index() == index)
            return s;
    }
    return NULL;
}

// LOGIC and ANALOG channels are switched on and off in the Options dialog;
// these are its checks, as errors instead of message boxes.
static void set_probes_enabled(AppHandles &app, const std::vector<int> &indexes, bool enable, bool all)
{
    QString error;
    bool ok = app.sampling_bar->apply_device_options([&](QString &err){
        std::vector<sr_channel*> probes = device_probes(app);
        std::vector<bool> next;
        for (sr_channel *p : probes)
            next.push_back(p->enabled);

        bool stream = false;
        int vld = (int)probes.size();
        if (app.device->get_work_mode() == LOGIC && app.device->get_config_bool(SR_CONF_STREAM, stream) && stream)
            app.device->get_config_int16(SR_CONF_VLD_CH_NUM, vld);

        for (size_t i = 0; i < probes.size(); i++){
            if (all || std::find(indexes.begin(), indexes.end(), probes[i]->index) != indexes.end())
                next[i] = enable;
        }

        // "Enable All" in stream mode turns on as many as the mode allows.
        if (all && enable && stream){
            for (size_t i = 0; i < next.size(); i++)
                next[i] = (int)i < vld;
        }

        int count = (int)std::count(next.begin(), next.end(), true);
        if (count > vld){
            err = QString("stream mode allows %1 channels").arg(vld);
            return false;
        }
        if (count == 0){
            err = "at least one channel must stay enabled";
            return false;
        }

        for (size_t i = 0; i < probes.size(); i++)
            probes[i]->enabled = next[i];
        return true;
    }, error);

    if (!ok)
        throw ScpiException(SCPI_SETTINGS_CONFLICT, error);
}

//------------------------------------------------------------ probe options

static bool probe_key_available(AppHandles &app, int key)
{
    GVariant *gvar = app.device->get_config_list(NULL, SR_CONF_PROBE_CONFIGS);
    if (gvar == NULL)
        return false;
    gsize num = 0;
    const int32_t *keys = (const int32_t*)g_variant_get_fixed_array(gvar, &num, sizeof(int32_t));
    bool found = false;
    for (gsize i = 0; i < num; i++){
        if (keys[i] == key)
            found = true;
    }
    g_variant_unref(gvar);
    return found;
}

static void require_probe_key(AppHandles &app, int key)
{
    if (!probe_key_available(app, key))
        throw ScpiException(SCPI_SETTINGS_CONFLICT, "not a setting of this device");
}

// Values of a dictionary-style list (SR_CONF_PROBE_VDIV "vdivs" (at),
// SR_CONF_PROBE_COUPLING "coupling" (ay)).
static std::vector<uint64_t> probe_list(AppHandles &app, int key, const char *name, const char *type)
{
    std::vector<uint64_t> values;
    GVariant *dict = app.device->get_config_list(NULL, key);
    if (dict == NULL)
        return values;

    GVariant *list = g_variant_lookup_value(dict, name, G_VARIANT_TYPE(type));
    if (list != NULL){
        gsize num = 0;
        if (QString(type) == "at"){
            const uint64_t *v = (const uint64_t*)g_variant_get_fixed_array(list, &num, sizeof(uint64_t));
            values.assign(v, v + num);
        }
        else{
            const uint8_t *v = (const uint8_t*)g_variant_get_fixed_array(list, &num, sizeof(uint8_t));
            values.assign(v, v + num);
        }
        g_variant_unref(list);
    }
    g_variant_unref(dict);
    return values;
}

static QStringList map_units(AppHandles &app)
{
    QStringList units;
    GVariant *list = app.device->get_config_list(NULL, SR_CONF_PROBE_MAP_UNIT);
    if (list == NULL)
        return units;

    gsize num = 0;
    const gchar **strv = g_variant_get_strv(list, &num);
    for (gsize i = 0; i < num; i++)
        units.append(QString::fromUtf8(strv[i]));
    g_free(strv);
    g_variant_unref(list);
    return units;
}

// ANALOG probe options are committed with the Options dialog's OK.
static void set_probe_option(AppHandles &app, sr_channel *probe, int key, GVariant *value)
{
    g_variant_ref_sink(value);
    QString error;
    bool ok = app.sampling_bar->apply_device_options([&](QString &err){
        if (!app.device->set_config(key, value, probe, NULL)){
            err = "the device refused the value";
            return false;
        }
        return true;
    }, error);
    g_variant_unref(value);

    if (!ok)
        throw ScpiException(SCPI_EXECUTION_ERROR, error);
}

static const QStringList couplings = {"DC", "AC", "GND"};

//------------------------------------------------------------ registration

void register_channel_commands(CommandRegistry &r, RemoteController *ctl)
{
    (void)ctl;

    r.add(":CHANnel:COUNt", CMD_NEED_DEVICE, NULL, [](CommandContext &ctx){
        ctx.reply_int((qint64)device_probes(ctx.app()).size());
    });

    r.add(":CHANnel:LIST", CMD_NEED_DEVICE, NULL, [](CommandContext &ctx){
        QStringList list;
        for (sr_channel *p : device_probes(ctx.app()))
            list.append(QString("CHAN%1").arg(p->index));
        ctx.reply(list.join(","));
    });

    // LOGIC / ANALOG: the Options dialog's channel checkboxes. DSO: the
    // header's EN/DIS button, which works during a capture.
    r.add(":CHANnel#:ENABle", CMD_NEED_DEVICE | CMD_NOT_FILE, [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        int index = ctx.suffix();
        bool enable = ctx.boolean(0);

        if (app.device->get_work_mode() == DSO){
            view::DsoSignal *s = find_dso_signal(app, index);
            if (app.device->is_hardware_logic() && index == 0 && !enable)
                throw ScpiException(SCPI_SETTINGS_CONFLICT, "channel 0 can't be disabled on this device");
            s->set_enable(enable);
            return;
        }

        require_idle(app);
        find_probe(app, index);
        set_probes_enabled(app, std::vector<int>(1, index), enable, false);
    }, [](CommandContext &ctx){
        AppHandles &app = ctx.app();
        int index = ctx.suffix();
        if (app.device->get_work_mode() == DSO)
            ctx.reply_bool(find_dso_signal(app, index)->enabled());
        else
            ctx.reply_bool(find_probe(app, index)->enabled);
    }, "ON|OFF");

    r.add(":CHANnel:ENABle:ALL", CMD_LOGIC | CMD_ANALOG | CMD_NOT_FILE | CMD_STOPPED, [](CommandContext &ctx){
        ctx.require(1, 1);
        require_idle(ctx.app());
        set_probes_enabled(ctx.app(), std::vector<int>(), ctx.boolean(0), true);
    }, NULL, "ON|OFF");

    // The name in the channel header (LOGIC and ANALOG; DSO names are
    // fixed in the GUI).
    r.add(":CHANnel#:LABel", CMD_LOGIC | CMD_ANALOG, [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        int index = ctx.suffix();
        QString name = ctx.string(0);
        find_probe(app, index);

        view::Signal *s = signal_or_null(app, index);
        if (s != NULL)
            app.session->set_trace_name(s, name);
        else
            app.device->set_channel_name(index, name.toUtf8().data());
        app.view->header_updated();
    }, [](CommandContext &ctx){
        AppHandles &app = ctx.app();
        sr_channel *p = find_probe(app, ctx.suffix());
        ctx.reply_string(QString::fromUtf8(p->name));
    }, "\"<name>\"");

    r.add(":CHANnel#:COLor", CMD_NEED_DEVICE, [](CommandContext &ctx){
        ctx.require(1, 1);
        QColor c(ctx.string(0));
        if (!c.isValid())
            throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "\"#RRGGBB\" expected");
        find_signal(ctx.app(), ctx.suffix())->set_colour(c);
        refresh_view(ctx.app());
    }, [](CommandContext &ctx){
        ctx.reply_string(find_signal(ctx.app(), ctx.suffix())->get_colour().name().toUpper());
    }, "\"#RRGGBB\"");

    // Position in the channel list of the view (drag in the header).
    r.add(":CHANnel#:ORDer", CMD_LOGIC, [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        view::Signal *target = find_logic_signal(app, ctx.suffix());

        std::vector<view::Signal*> list;
        for (view::Signal *s : app.session->get_signals())
            list.push_back(s);
        std::stable_sort(list.begin(), list.end(), [](view::Signal *a, view::Signal *b){
            return a->get_view_index() < b->get_view_index();
        });

        int pos = (int)ctx.integer(0, 0, (qint64)list.size() - 1);
        list.erase(std::find(list.begin(), list.end(), target));
        list.insert(list.begin() + pos, target);

        for (size_t i = 0; i < list.size(); i++)
            list[i]->set_view_index((int)i);
        app.view->update_all_trace_postion();
    }, [](CommandContext &ctx){
        AppHandles &app = ctx.app();
        view::Signal *target = find_logic_signal(app, ctx.suffix());
        int pos = 0;
        for (view::Signal *s : app.session->get_signals()){
            if (s->get_view_index() < target->get_view_index())
                pos++;
        }
        ctx.reply_int(pos);
    }, "<position>");

    //------------------------------------------------------------ V/div

    // DSO: the V/div dial, in volts per division as the header shows it
    // (probe factor included). ANALOG: the probe option, in volts.
    r.add(":CHANnel#:SCALe", CMD_DSO | CMD_ANALOG, [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        double v = ctx.number(0);

        if (app.device->get_work_mode() == DSO){
            view::DsoSignal *s = find_dso_signal(app, ctx.suffix());
            if (!s->enabled())
                throw ScpiException(SCPI_SETTINGS_CONFLICT, "the channel is disabled");
            double mv = v * 1000.0 / s->get_vDial()->get_factor();
            if (!s->set_vdiv((uint64_t)llround(mv)))
                throw ScpiException(SCPI_DATA_OUT_OF_RANGE, format_number(v) + " V/div; see :CHANnel<n>:SCALe:LIST?");
            return;
        }

        require_idle(app);
        require_probe_key(app, SR_CONF_PROBE_VDIV);
        sr_channel *probe = find_probe(app, ctx.suffix());
        uint64_t mv = (uint64_t)llround(v * 1000.0);
        std::vector<uint64_t> list = probe_list(app, SR_CONF_PROBE_VDIV, "vdivs", "at");
        if (std::find(list.begin(), list.end(), mv) == list.end())
            throw ScpiException(SCPI_DATA_OUT_OF_RANGE, format_number(v) + " V/div; see :CHANnel<n>:SCALe:LIST?");
        set_probe_option(app, probe, SR_CONF_PROBE_VDIV, g_variant_new_uint64(mv));
    }, [](CommandContext &ctx){
        AppHandles &app = ctx.app();
        if (app.device->get_work_mode() == DSO){
            view::DsoSignal *s = find_dso_signal(app, ctx.suffix());
            ctx.reply_number(s->get_vDialValue() * (double)s->get_vDial()->get_factor() / 1000.0);
            return;
        }
        uint64_t mv = 0;
        app.device->get_config_uint64(SR_CONF_PROBE_VDIV, mv, find_probe(app, ctx.suffix()), NULL);
        ctx.reply_number(mv / 1000.0);
    }, "<V/div>");

    r.add(":CHANnel#:SCALe:LIST", CMD_DSO | CMD_ANALOG, NULL, [](CommandContext &ctx){
        AppHandles &app = ctx.app();
        QStringList list;
        if (app.device->get_work_mode() == DSO){
            view::DsoSignal *s = find_dso_signal(app, ctx.suffix());
            view::dslDial *dial = s->get_vDial();
            for (uint64_t i = 0; i < dial->get_count(); i++)
                list.append(format_number(dial->get_value(i) * (double)dial->get_factor() / 1000.0));
        }
        else{
            for (uint64_t mv : probe_list(app, SR_CONF_PROBE_VDIV, "vdivs", "at"))
                list.append(format_number(mv / 1000.0));
        }
        ctx.reply(list.join(","));
    });

    //------------------------------------------------------------ coupling

    r.add(":CHANnel#:COUPling", CMD_DSO | CMD_ANALOG | CMD_NOT_FILE, [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        int coupling = ctx.choice(0, couplings);

        std::vector<uint64_t> allowed = probe_list(app, SR_CONF_PROBE_COUPLING, "coupling", "ay");
        if (!allowed.empty() && std::find(allowed.begin(), allowed.end(), (uint64_t)coupling) == allowed.end())
            throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "this device has no " + couplings[coupling] + " coupling");

        if (app.device->get_work_mode() == DSO){
            view::DsoSignal *s = find_dso_signal(app, ctx.suffix());
            if (!s->enabled())
                throw ScpiException(SCPI_SETTINGS_CONFLICT, "the channel is disabled");
            s->set_acCoupling((uint8_t)coupling);
            refresh_view(app);
            return;
        }

        require_idle(app);
        require_probe_key(app, SR_CONF_PROBE_COUPLING);
        set_probe_option(app, find_probe(app, ctx.suffix()), SR_CONF_PROBE_COUPLING,
                         g_variant_new_byte((guchar)coupling));
    }, [](CommandContext &ctx){
        AppHandles &app = ctx.app();
        int c = 0;
        if (app.device->get_work_mode() == DSO)
            c = find_dso_signal(app, ctx.suffix())->get_acCoupling();
        else
            app.device->get_config_byte(SR_CONF_PROBE_COUPLING, c, find_probe(app, ctx.suffix()), NULL);
        ctx.reply(couplings.value(c, "DC"));
    }, "DC|AC|GND");

    //------------------------------------------------------------ DSO header

    r.add(":CHANnel#:PROBe", CMD_DSO, [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        view::DsoSignal *s = find_dso_signal(app, ctx.suffix());
        qint64 f = ctx.integer(0, 1, 100);
        if (f != 1 && f != 10 && f != 100)
            throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "1, 10 or 100 expected");
        if (!s->enabled())
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "the channel is disabled");
        s->set_factor((uint64_t)f);
        app.view->dso_factor_updated();
    }, [](CommandContext &ctx){
        ctx.reply_int((qint64)find_dso_signal(ctx.app(), ctx.suffix())->get_factor());
    }, "1|10|100");

    // The zero marker: 0 at the top of the channel, 1 at the bottom.
    r.add(":CHANnel#:ZERO", CMD_DSO | CMD_ANALOG, [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        double ratio = ctx.number(0, 0.0, 1.0);

        if (app.device->get_work_mode() == DSO){
            view::DsoSignal *s = find_dso_signal(app, ctx.suffix());
            if (!s->enabled())
                throw ScpiException(SCPI_SETTINGS_CONFLICT, "the channel is disabled");
            s->move_zero(ratio);
        }
        else{
            view::AnalogSignal *s = find_analog_signal(app, ctx.suffix());
            if (app.session->is_running_status())
                throw ScpiException(SCPI_SETTINGS_CONFLICT, "capture running");
            s->set_zero_ratio(ratio);
        }
        refresh_view(app);
    }, [](CommandContext &ctx){
        AppHandles &app = ctx.app();
        if (app.device->get_work_mode() == DSO)
            ctx.reply_number(find_dso_signal(app, ctx.suffix())->get_zero_ratio());
        else
            ctx.reply_number(find_analog_signal(app, ctx.suffix())->get_zero_ratio());
    }, "<0..1>");

    // The trigger level marker of a DSO channel, 0 top .. 1 bottom.
    r.add(":CHANnel#:TRIGger:LEVel", CMD_DSO, [](CommandContext &ctx){
        ctx.require(1, 1);
        view::DsoSignal *s = find_dso_signal(ctx.app(), ctx.suffix());
        if (!s->enabled())
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "the channel is disabled");
        s->set_trig_ratio(ctx.number(0, 0.0, 1.0), true);
        refresh_view(ctx.app());
    }, [](CommandContext &ctx){
        ctx.reply_number(find_dso_signal(ctx.app(), ctx.suffix())->get_trig_vrate());
    }, "<0..1>");

    // The AUTO button of a DSO channel header.
    r.add(":CHANnel#:AUTO", CMD_DSO | CMD_HARDWARE, [](CommandContext &ctx){
        ctx.require(0, 0);
        view::DsoSignal *s = find_dso_signal(ctx.app(), ctx.suffix());
        if (!ctx.app().session->is_working())
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "only while a capture runs");
        if (!s->enabled())
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "the channel is disabled");
        s->auto_start();
    }, NULL);

    //------------------------------------------------------------ ANALOG map

    r.add(":CHANnel#:MAP:DEFault", CMD_ANALOG | CMD_STOPPED, [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        require_probe_key(app, SR_CONF_PROBE_MAP_DEFAULT);
        set_probe_option(app, find_probe(app, ctx.suffix()), SR_CONF_PROBE_MAP_DEFAULT,
                         g_variant_new_boolean(ctx.boolean(0)));
    }, [](CommandContext &ctx){
        ctx.reply_bool(find_analog_signal(ctx.app(), ctx.suffix())->get_mapDefault());
    }, "ON|OFF");

    r.add(":CHANnel#:MAP:UNIT", CMD_ANALOG | CMD_STOPPED, [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        require_probe_key(app, SR_CONF_PROBE_MAP_UNIT);
        sr_channel *probe = find_probe(app, ctx.suffix());
        bool def = false;
        app.device->get_config_bool(SR_CONF_PROBE_MAP_DEFAULT, def, probe, NULL);
        if (def)
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "turn :CHANnel<n>:MAP:DEFault off first");
        QString unit = ctx.string(0);
        if (!map_units(app).contains(unit))
            throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "one of " + map_units(app).join(" "));
        set_probe_option(app, probe, SR_CONF_PROBE_MAP_UNIT, g_variant_new_string(unit.toUtf8().data()));
    }, [](CommandContext &ctx){
        ctx.reply_string(find_analog_signal(ctx.app(), ctx.suffix())->get_mapUnit());
    }, "\"<unit>\"");

    for (int k = 0; k < 2; k++)
    {
        const int key = k == 0 ? SR_CONF_PROBE_MAP_MIN : SR_CONF_PROBE_MAP_MAX;
        r.add(k == 0 ? ":CHANnel#:MAP:MIN" : ":CHANnel#:MAP:MAX", CMD_ANALOG | CMD_STOPPED, [key](CommandContext &ctx){
            ctx.require(1, 1);
            AppHandles &app = ctx.app();
            require_probe_key(app, key);
            sr_channel *probe = find_probe(app, ctx.suffix());
            bool def = false;
            app.device->get_config_bool(SR_CONF_PROBE_MAP_DEFAULT, def, probe, NULL);
            if (def)
                throw ScpiException(SCPI_SETTINGS_CONFLICT, "turn :CHANnel<n>:MAP:DEFault off first");
            double v = ctx.number(0, -999999.99, 999999.99);
            set_probe_option(app, probe, key, g_variant_new_double(round(v * 100) / 100));
        }, [key](CommandContext &ctx){
            view::AnalogSignal *s = find_analog_signal(ctx.app(), ctx.suffix());
            ctx.reply_number(key == SR_CONF_PROBE_MAP_MIN ? s->get_mapMin() : s->get_mapMax());
        }, "<value>");
    }
}

} // namespace remote
} // namespace pv
