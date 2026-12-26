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

// The Options dialog: :DEVice:OPTion reaches every option the active driver
// publishes, and :DEVice:KEYS? shows which command covers each key the
// driver saves in a profile.

#include "commands.h"
#include "remotecontroller.h"

#include <math.h>
#include <map>
#include <set>
#include <glib.h>
#include <libsigrok.h>

#include "../sigsession.h"
#include "../deviceagent.h"
#include "../toolbars/samplingbar.h"

namespace pv {
namespace remote {

enum KeyKind
{
    KEY_LIST,       // sr_list_item table, values are int16 ids
    KEY_ENUM,       // GVariant list of values
    KEY_BOOL,
    KEY_INT,
    KEY_DOUBLE,
    KEY_COMMAND,    // set through a dedicated command
};

struct DeviceKey
{
    int         key;
    const char  *name;      // the SR_CONF_ enum name
    const char  *mnemonic;  // :DEVice:OPTion name, spelled the SCPI way
    int         kind;
    double      min;
    double      max;
    const char  *command;   // the command that sets it, for KEY_COMMAND
};

#define DEVKEY(k, m, kind, min, max)  { SR_CONF_##k, "SR_CONF_" #k, m, kind, min, max, NULL }
#define CMDKEY(k, cmd)                { SR_CONF_##k, "SR_CONF_" #k, NULL, KEY_COMMAND, 0, 0, cmd }

static const DeviceKey device_keys[] = {
    // Options dialog
    DEVKEY(OPERATION_MODE,   "OPMode",     KEY_LIST,   0, 0),
    DEVKEY(PATTERN_MODE,     "PATTern",    KEY_ENUM,   0, 0),
    DEVKEY(BUFFER_OPTIONS,   "BUFFer",     KEY_LIST,   0, 0),
    DEVKEY(THRESHOLD,        "THReshold",  KEY_LIST,   0, 0),
    DEVKEY(VTH,              "VTH",        KEY_DOUBLE, 0.0, 5.0),
    DEVKEY(FILTER,           "FILTer",     KEY_LIST,   0, 0),
    DEVKEY(CHANNEL_MODE,     "CHMode",     KEY_LIST,   0, 0),
    DEVKEY(CLOCK_TYPE,       "CLKType",    KEY_BOOL,   0, 0),
    DEVKEY(CLOCK_EDGE,       "CLKEdge",    KEY_BOOL,   0, 0),
    DEVKEY(EXT_SAMPLERATE,   "EXTRate",    KEY_INT,    10000, 1000000000),
    DEVKEY(RLE_SUPPORT,      "RLESupport", KEY_BOOL,   0, 0),
    DEVKEY(MAX_HEIGHT,       "MAXHeight",  KEY_ENUM,   0, 0),
    DEVKEY(MAX_HEIGHT_VALUE, "MAXHValue",  KEY_ENUM,   0, 0),
    DEVKEY(BANDWIDTH_LIMIT,  "BWLimit",    KEY_LIST,   0, 0),
    DEVKEY(CAPTURE_RATIO,    "CAPRatio",   KEY_INT,    0, 100),
    DEVKEY(BUFFERSIZE,       "BUFSize",    KEY_ENUM,   0, 0),
    DEVKEY(RLE,              "RLE",        KEY_BOOL,   0, 0),

    // Saved in profiles, set elsewhere in the GUI
    CMDKEY(SAMPLERATE,        ":ACQuire:SRATe"),
    CMDKEY(LIMIT_SAMPLES,     ":ACQuire:POINts"),
    CMDKEY(TIMEBASE,          ":TIMebase:SCALe"),
    CMDKEY(HORIZ_TRIGGERPOS,  ":TRIGger:POSition"),
    CMDKEY(TRIGGER_SLOPE,     ":TRIGger:SLOPe"),
    CMDKEY(TRIGGER_SOURCE,    ":TRIGger:SOURce"),
    CMDKEY(TRIGGER_CHANNEL,   ":TRIGger:SOURce:CHANnel"),
    CMDKEY(TRIGGER_HOLDOFF,   ":TRIGger:HOLDoff"),
    CMDKEY(TRIGGER_MARGIN,    ":TRIGger:SENSitivity"),

    // Per channel
    CMDKEY(PROBE_EN,          ":CHANnel<n>:ENABle"),
    CMDKEY(PROBE_VDIV,        ":CHANnel<n>:SCALe"),
    CMDKEY(PROBE_COUPLING,    ":CHANnel<n>:COUPling"),
    CMDKEY(PROBE_FACTOR,      ":CHANnel<n>:PROBe"),
    CMDKEY(PROBE_OFFSET,      ":CHANnel<n>:ZERO"),
    CMDKEY(PROBE_MAP_DEFAULT, ":CHANnel<n>:MAP:DEFault"),
    CMDKEY(PROBE_MAP_UNIT,    ":CHANnel<n>:MAP:UNIT"),
    CMDKEY(PROBE_MAP_MIN,     ":CHANnel<n>:MAP:MIN"),
    CMDKEY(PROBE_MAP_MAX,     ":CHANnel<n>:MAP:MAX"),
};

static const DeviceKey* key_by_id(int key)
{
    for (const DeviceKey &k : device_keys){
        if (k.key == key)
            return &k;
    }
    return NULL;
}

static std::vector<int> key_array(DeviceAgent *dev, int list_key)
{
    std::vector<int> keys;
    GVariant *gvar = dev->get_config_list(NULL, list_key);
    if (gvar == NULL)
        return keys;

    gsize num = 0;
    const int32_t *arr = (const int32_t*)g_variant_get_fixed_array(gvar, &num, sizeof(int32_t));
    for (gsize i = 0; i < num; i++)
        keys.push_back(arr[i]);
    g_variant_unref(gvar);
    return keys;
}

// The keys the Options dialog shows for the active device and mode.
static std::vector<const DeviceKey*> available_keys(DeviceAgent *dev)
{
    std::vector<const DeviceKey*> list;

    for (int key : key_array(dev, SR_CONF_DEVICE_OPTIONS))
    {
        const DeviceKey *k = key_by_id(key);
        if (k == NULL || k->kind == KEY_COMMAND || dev->get_config_info(key) == NULL)
            continue;

        if (key == SR_CONF_BANDWIDTH_LIMIT){
            bool bw = false;
            dev->get_config_bool(SR_CONF_BANDWIDTH, bw);
            if (!bw)
                continue;
        }
        list.push_back(k);
    }

    // The channel mode radio buttons of the dialog's channel section.
    if (dev->get_work_mode() == LOGIC){
        GVariant *gvar = dev->get_config_list(NULL, SR_CONF_CHANNEL_MODE);
        if (gvar != NULL){
            g_variant_unref(gvar);
            list.push_back(key_by_id(SR_CONF_CHANNEL_MODE));
        }
    }

    return list;
}

static const DeviceKey* find_key(CommandContext &ctx, int param)
{
    QString name = ctx.string(param).toUpper();

    for (const DeviceKey *k : available_keys(ctx.app().device)){
        if (keyword_matches(name, k->mnemonic))
            return k;
    }
    throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, name + " is not an option of this device; see :DEVice:OPTion:LIST?");
}

struct ListItem
{
    int     id;
    QString name;
};

static std::vector<ListItem> list_items(DeviceAgent *dev, int key)
{
    std::vector<ListItem> items;
    GVariant *gvar = dev->get_config_list(NULL, key);
    if (gvar == NULL)
        return items;

    const sr_list_item *p = (const sr_list_item*)g_variant_get_uint64(gvar);
    while (p != NULL && p->id >= 0){
        ListItem it;
        it.id = p->id;
        it.name = QString::fromUtf8(p->name);
        items.push_back(it);
        p++;
    }
    g_variant_unref(gvar);
    return items;
}

// The values of an enumerated key; the caller unrefs them.
static std::vector<GVariant*> enum_values(DeviceAgent *dev, int key)
{
    std::vector<GVariant*> values;
    GVariant *list = dev->get_config_list(NULL, key);
    if (list == NULL)
        return values;

    GVariantIter iter;
    GVariant *gvar;
    g_variant_iter_init(&iter, list);
    while ((gvar = g_variant_iter_next_value(&iter)) != NULL)
        values.push_back(gvar);
    g_variant_unref(list);
    return values;
}

static bool same_label(const QString &a, const QString &b)
{
    QString x = a, y = b;
    x.remove(' ');
    y.remove(' ');
    return x.compare(y, Qt::CaseInsensitive) == 0;
}

static qint64 gvariant_int(GVariant *gvar)
{
    if (g_variant_is_of_type(gvar, G_VARIANT_TYPE_BYTE))   return g_variant_get_byte(gvar);
    if (g_variant_is_of_type(gvar, G_VARIANT_TYPE_INT16))  return g_variant_get_int16(gvar);
    if (g_variant_is_of_type(gvar, G_VARIANT_TYPE_UINT16)) return g_variant_get_uint16(gvar);
    if (g_variant_is_of_type(gvar, G_VARIANT_TYPE_INT32))  return g_variant_get_int32(gvar);
    if (g_variant_is_of_type(gvar, G_VARIANT_TYPE_UINT32)) return g_variant_get_uint32(gvar);
    if (g_variant_is_of_type(gvar, G_VARIANT_TYPE_INT64))  return g_variant_get_int64(gvar);
    if (g_variant_is_of_type(gvar, G_VARIANT_TYPE_UINT64)) return (qint64)g_variant_get_uint64(gvar);
    return 0;
}

// A new integer GVariant of the same type as like.
static GVariant* gvariant_like(GVariant *like, qint64 v)
{
    if (g_variant_is_of_type(like, G_VARIANT_TYPE_BYTE))   return g_variant_new_byte((guchar)v);
    if (g_variant_is_of_type(like, G_VARIANT_TYPE_INT16))  return g_variant_new_int16((gint16)v);
    if (g_variant_is_of_type(like, G_VARIANT_TYPE_UINT16)) return g_variant_new_uint16((guint16)v);
    if (g_variant_is_of_type(like, G_VARIANT_TYPE_INT32))  return g_variant_new_int32((gint32)v);
    if (g_variant_is_of_type(like, G_VARIANT_TYPE_UINT32)) return g_variant_new_uint32((guint32)v);
    if (g_variant_is_of_type(like, G_VARIANT_TYPE_INT64))  return g_variant_new_int64(v);
    return g_variant_new_uint64((guint64)v);
}

static void query_option(CommandContext &ctx, const DeviceKey *k)
{
    DeviceAgent *dev = ctx.app().device;
    GVariant *gvar = dev->get_config(k->key);
    if (gvar == NULL)
        throw ScpiException(SCPI_EXECUTION_ERROR, "the device did not report the value");

    switch (k->kind)
    {
    case KEY_LIST:{
        int id = (int)gvariant_int(gvar);
        QString name = QString::number(id);
        for (const ListItem &it : list_items(dev, k->key)){
            if (it.id == id)
                name = it.name;
        }
        ctx.reply_string(name);
        break;
    }
    case KEY_ENUM:
        ctx.reply_string(gvariant_text(gvar));
        break;
    case KEY_BOOL:
        ctx.reply_bool(g_variant_get_boolean(gvar));
        break;
    case KEY_INT:
        ctx.reply_int(gvariant_int(gvar));
        break;
    case KEY_DOUBLE:
        ctx.reply_number(g_variant_get_double(gvar));
        break;
    }
    g_variant_unref(gvar);
}

// Builds the value to set, or throws. The result may be floating.
static GVariant* option_value(CommandContext &ctx, const DeviceKey *k, int param)
{
    DeviceAgent *dev = ctx.app().device;

    switch (k->kind)
    {
    case KEY_LIST:{
        std::vector<ListItem> items = list_items(dev, k->key);
        const ScpiParam &p = ctx.param(param);
        if (p.kind == ScpiParam::Numeric){
            int id = (int)ctx.integer(param, -32768, 32767);
            for (const ListItem &it : items){
                if (it.id == id)
                    return g_variant_new_int16(id);
            }
        }
        else{
            QString text = ctx.string(param);
            for (const ListItem &it : items){
                if (same_label(it.name, text))
                    return g_variant_new_int16(it.id);
            }
        }
        throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "see :DEVice:OPTion:VALues?");
    }
    case KEY_ENUM:{
        QString text = ctx.string(param);
        std::vector<GVariant*> values = enum_values(dev, k->key);
        GVariant *found = NULL;
        for (GVariant *v : values){
            if (found == NULL && same_label(gvariant_text(v), text))
                found = g_variant_ref(v);
            g_variant_unref(v);
        }
        if (found == NULL)
            throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "see :DEVice:OPTion:VALues?");
        return found;
    }
    case KEY_BOOL:
        return g_variant_new_boolean(ctx.boolean(param));
    case KEY_INT:{
        qint64 v = ctx.integer(param, (qint64)k->min, (qint64)k->max);
        GVariant *cur = dev->get_config(k->key);
        GVariant *gvar = cur != NULL ? gvariant_like(cur, v) : g_variant_new_uint64((guint64)v);
        if (cur != NULL)
            g_variant_unref(cur);
        return gvar;
    }
    case KEY_DOUBLE:
        // In the dialog's 0.1 steps.
        return g_variant_new_double(round(ctx.number(param, k->min, k->max) * 10) / 10);
    }
    throw ScpiException(SCPI_EXECUTION_ERROR);
}

static QString option_values(CommandContext &ctx, const DeviceKey *k)
{
    DeviceAgent *dev = ctx.app().device;
    QStringList list;

    switch (k->kind)
    {
    case KEY_LIST:
        for (const ListItem &it : list_items(dev, k->key))
            list.append(quote_string(it.name));
        break;
    case KEY_ENUM:
        for (GVariant *v : enum_values(dev, k->key)){
            list.append(quote_string(gvariant_text(v)));
            g_variant_unref(v);
        }
        break;
    case KEY_BOOL:
        list << "0" << "1";
        break;
    default:
        list << format_number(k->min) << format_number(k->max);
        break;
    }
    return list.join(",");
}

// The channels that were on before a mode change, as far as they still
// exist. If none of them does, the first ones the mode allows are on.
static void restore_channels(AppHandles &app, const std::map<int, bool> &chosen)
{
    std::vector<sr_channel*> probes = device_probes(app);
    int on = 0;
    for (sr_channel *p : probes){
        auto it = chosen.find(p->index);
        if (it != chosen.end())
            p->enabled = it->second;
        on += p->enabled ? 1 : 0;
    }

    if (on == 0){
        const int limit = stream_channel_limit(app);
        for (size_t i = 0; i < probes.size(); i++)
            probes[i]->enabled = limit < 0 || (int)i < limit;
    }
}

void register_device_commands(CommandRegistry &r)
{
    const int flags = CMD_NEED_DEVICE | CMD_STOPPED | CMD_NOT_FILE;

    r.add(":DEVice:OPTion:LIST", CMD_NEED_DEVICE, NULL, [](CommandContext &ctx){
        QStringList names;
        for (const DeviceKey *k : available_keys(ctx.app().device))
            names.append(QString(k->mnemonic).toUpper());
        ctx.reply(names.join(","));
    });

    r.add(":DEVice:OPTion:VALues", CMD_NEED_DEVICE, NULL, [](CommandContext &ctx){
        ctx.require(1, 1);
        ctx.reply(option_values(ctx, find_key(ctx, 0)));
    }, "<option>");

    // Set: :DEVice:OPTion <option>,<value>. Query: :DEVice:OPTion? <option>.
    r.add(":DEVice:OPTion", flags, [](CommandContext &ctx){
        ctx.require(2, 2);
        const DeviceKey *k = find_key(ctx, 0);
        AppHandles &app = ctx.app();
        GVariant *value = option_value(ctx, k, 1);

        // Own exactly one reference; set_config() takes and drops its own.
        if (g_variant_is_floating(value))
            g_variant_ref_sink(value);

        // Setting the value an option already has changes nothing, and must
        // not fail on a driver that refuses it.
        GVariant *current = app.device->get_config(k->key);
        bool same = current != NULL && g_variant_equal(current, value);
        if (current != NULL)
            g_variant_unref(current);
        if (same){
            g_variant_unref(value);
            return;
        }

        // The driver turns every channel on when the operation or channel
        // mode changes; a script keeps the channels it chose.
        std::map<int, bool> chosen;
        if (app.device->get_work_mode() == LOGIC
                && (k->key == SR_CONF_OPERATION_MODE || k->key == SR_CONF_CHANNEL_MODE)){
            for (sr_channel *p : device_probes(app))
                chosen[p->index] = p->enabled;
        }

        QString error;
        bool ok = app.sampling_bar->change_device_options([&](QString &err){
            if (!app.device->set_config(k->key, value)){
                err = "the device refused the value";
                return false;
            }
            if (!chosen.empty())
                restore_channels(app, chosen);
            return true;
        }, error);

        g_variant_unref(value);

        if (!ok)
            throw ScpiException(SCPI_EXECUTION_ERROR, error);

        // Choosing a protocol pattern of the demo device loads its data with
        // a capture, as in the GUI; *OPC waits for it and its decoders.
        if (app.session->is_working())
            ctx.controller()->begin_operation(ctx.connection(), "capture");
    }, [](CommandContext &ctx){
        ctx.require(1, 1);
        query_option(ctx, find_key(ctx, 0));
    }, "<option>,<value> ? <option>");

    // Every key the driver publishes for the active mode, the command that
    // sets it and the key's display name, which is also its name in a
    // profile. UNMAPPED marks a key no command covers.
    r.add(":DEVice:KEYS", CMD_NEED_DEVICE, NULL, [](CommandContext &ctx){
        DeviceAgent *dev = ctx.app().device;
        std::set<int> keys;
        for (int key : key_array(dev, SR_CONF_DEVICE_OPTIONS))
            keys.insert(key);
        for (int key : key_array(dev, SR_CONF_DEVICE_SESSIONS))
            keys.insert(key);
        for (int key : key_array(dev, SR_CONF_PROBE_CONFIGS))
            keys.insert(key);

        QStringList lines;
        for (int key : keys){
            const DeviceKey *k = key_by_id(key);
            QString line;
            if (k == NULL)
                line = QString("%1,UNMAPPED").arg(key);
            else if (k->kind == KEY_COMMAND)
                line = QString("%1,%2").arg(k->name, k->command);
            else
                line = QString("%1,:DEVice:OPTion %2").arg(k->name, QString(k->mnemonic).toUpper());

            const struct sr_config_info *info = dev->get_config_info(key);
            line += "," + quote_string(info != NULL && info->name != NULL ? QString(info->name) : QString());
            lines.append(line);
        }
        ctx.reply_block((lines.join("\n") + "\n").toUtf8());
    });
}

} // namespace remote
} // namespace pv
