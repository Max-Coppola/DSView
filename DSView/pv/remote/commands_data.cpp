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

// Captured data: the :DATA subsystem (transfer over the socket) and saving
// or exporting to files (:MMEMory:STORe).

#include "commands.h"
#include "remotecontroller.h"
#include "remoteconnection.h"
#include "rawdata.h"

#include <QBuffer>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "../mainwindow.h"
#include "../sigsession.h"
#include "../deviceagent.h"
#include "../storejob.h"
#include "../storesession.h"
#include "../config/appconfig.h"
#include "../data/snapshot.h"
#include "../view/signal.h"
#include "../view/dsosignal.h"
#include "../view/analogsignal.h"
#include "../view/dsldial.h"

namespace pv {
namespace remote {

static int channel_type(int mode)
{
    if (mode == LOGIC)
        return SR_CHANNEL_LOGIC;
    if (mode == DSO)
        return SR_CHANNEL_DSO;
    return SR_CHANNEL_ANALOG;
}

static data::Snapshot* captured_snapshot(AppHandles &app)
{
    if (!app.device->have_instance())
        throw ScpiException(SCPI_HARDWARE_MISSING, "no device");

    data::Snapshot *snap = app.session->get_snapshot(channel_type(app.device->get_work_mode()));
    if (snap == NULL || snap->empty())
        throw ScpiException(SCPI_DATA_CORRUPT_OR_STALE, "no captured data");
    return snap;
}

static uint64_t total_samples(int mode, data::Snapshot *snap)
{
    return mode == LOGIC ? snap->get_ring_sample_count() : snap->get_sample_count();
}

// The channels, range and snapshot :DATA? reads, checked against the
// capture. Throws on anything that does not fit.
static RawRequest make_request(CommandContext &ctx)
{
    AppHandles &app = ctx.app();
    DataSettings &ds = ctx.connection()->data_settings();

    require_idle(app);
    if (ctx.controller()->has_operation_kind("data"))
        throw ScpiException(SCPI_EXECUTION_ERROR, "busy reading data");

    RawRequest req;
    req.mode = app.device->get_work_mode();
    req.snapshot = captured_snapshot(app);

    const int type = channel_type(req.mode);

    if (ds.sources.isEmpty()){
        for (view::Signal *s : app.session->get_signals()){
            if (s->signal_type() == type && s->enabled() && req.snapshot->has_data(s->get_index()))
                req.channels.push_back(s->get_index());
        }
    }
    else{
        for (int index : ds.sources){
            view::Signal *s = find_signal(app, index);
            if (s->signal_type() != type || !s->enabled() || !req.snapshot->has_data(index))
                throw ScpiException(SCPI_SETTINGS_CONFLICT, QString("CHAN%1 has no data").arg(index));
            req.channels.push_back(index);
        }
    }

    if (req.channels.empty())
        throw ScpiException(SCPI_DATA_CORRUPT_OR_STALE, "no channel has data");

    uint64_t total = total_samples(req.mode, req.snapshot);
    req.start = ds.start;
    req.stop = (ds.stop == 0 || ds.stop > total) ? total : ds.stop;

    if (req.start >= req.stop)
        throw ScpiException(SCPI_DATA_OUT_OF_RANGE,
            QString("start %1 not below stop %2 (capture has %3 samples)").arg(req.start).arg(req.stop).arg(total));

    return req;
}

static QJsonObject preamble(CommandContext &ctx, const RawRequest &req)
{
    AppHandles &app = ctx.app();
    DataSettings &ds = ctx.connection()->data_settings();
    static const char *formats[] = {"RAW", "CSV", "VCD"};

    QJsonObject o;
    o["format"] = formats[ds.format];
    o["mode"] = mode_name(req.mode);
    o["samplerate"] = (double)app.session->cur_snap_samplerate();
    o["start"] = (double)req.start;
    o["samples"] = (double)(req.stop - req.start);
    o["total_samples"] = (double)total_samples(req.mode, req.snapshot);
    o["trigger_pos"] = (double)app.session->get_trigger_pos();
    o["triggered"] = app.session->is_triged();

    if (ds.format == DATA_RAW){
        if (req.mode == LOGIC)
            o["layout"] = "per channel: ceil(samples/8) bytes, sample k is bit k%8 of byte k/8";
        else
            o["layout"] = QString("per channel: samples x %1 byte ADC codes").arg(req.snapshot->get_unit_bytes());
        o["bytes"] = (double)RawDataJob::payload_size(req);
    }

    QJsonArray channels;
    for (int index : req.channels)
    {
        view::Signal *s = find_signal(app, index);
        QJsonObject c;
        c["index"] = index;
        c["name"] = s->get_name();

        if (req.mode == DSO){
            view::DsoSignal *d = static_cast<view::DsoSignal*>(s);
            view::dslDial *dial = d->get_vDial();
            int height = d->get_view_rect().height();
            c["vdiv_mv"] = (double)d->get_vDialValue();
            c["probe_factor"] = (double)d->get_factor();
            c["hw_offset"] = d->get_hw_offset();
            // mV = (hw_offset - code) * mv_per_code, as SigSession::add_ref_wave
            if (dial != NULL && height > 0)
                c["mv_per_code"] = d->get_scale() * (double)dial->get_value() * dial->get_factor()
                                   * DS_CONF_DSO_VDIVS / height;
        }
        else if (req.mode == ANALOG){
            view::AnalogSignal *a = static_cast<view::AnalogSignal*>(s);
            int height = a->get_totalHeight();
            c["hw_offset"] = a->get_hw_offset();
            c["unit"] = a->get_mapUnit();
            // value = (hw_offset - code) * units_per_code, as AnalogSignal::get_voltage
            if (height > 0)
                c["units_per_code"] = a->get_scale() * (a->get_mapMax() - a->get_mapMin()) / height;
        }
        channels.append(c);
    }
    o["channels"] = channels;
    return o;
}

static QString export_id(int format)
{
    return format == DATA_VCD ? "vcd" : "csv";
}

// The text formats go through the File > Export code, which takes every
// enabled channel and, outside LOGIC mode, the whole capture.
static void check_request(const DataSettings &ds, const RawRequest &req)
{
    if (ds.format == DATA_RAW)
        return;
    if (!ds.sources.isEmpty())
        throw ScpiException(SCPI_SETTINGS_CONFLICT, "CSV and VCD include every enabled channel; set :DATA:SOURce ALL");
    if (req.mode != LOGIC && (ds.start != 0 || ds.stop != 0))
        throw ScpiException(SCPI_SETTINGS_CONFLICT, "a sample range applies to LOGIC data only");
    if (req.mode != LOGIC && ds.format == DATA_VCD)
        throw ScpiException(SCPI_SETTINGS_CONFLICT, "VCD is for LOGIC data only");
}

static void read_data(CommandContext &ctx)
{
    RemoteController *ctl = ctx.controller();
    DataSettings &ds = ctx.connection()->data_settings();
    RawRequest req = make_request(ctx);

    check_request(ds, req);

    if (ds.format != DATA_RAW)
    {
        StoreJob *job = new StoreJob(ctx.app().session, ctl);
        QBuffer *buf = new QBuffer(job);
        buf->open(QIODevice::WriteOnly);

        StoreSession *store = job->store();
        store->SetExportSink(buf, ctl->max_block_bytes());
        store->SetExportFormat(export_id(ds.format));
        if (req.mode == LOGIC)
            store->SetDataRange(req.start, req.stop == total_samples(req.mode, req.snapshot) ? 0 : req.stop);
        job->set_announce(false);

        if (!job->start(StoreJob::Export)){
            QString err = job->error();
            delete job;
            throw ScpiException(SCPI_EXECUTION_ERROR, err);
        }

        std::shared_ptr<DeferredReply> reply = ctx.defer();
        int op = ctl->begin_operation(ctx.connection(), "data");
        ctl->block_gui(true);

        QObject::connect(job, &StoreJob::finished, ctl, [=](bool ok, QString err){
            if (ok)
                reply->complete(make_block(buf->data()));
            else if (job->store()->IsTooLarge())
                reply->fail(SCPI_TOO_MUCH_DATA, QString("more than %1 bytes; save to a file instead").arg(ctl->max_block_bytes()));
            else
                reply->fail(SCPI_EXECUTION_ERROR, err);
            ctl->end_operation(op);
            ctl->block_gui(false);
            job->deleteLater();
        });
        return;
    }

    uint64_t size = RawDataJob::payload_size(req);
    if (size > ctl->max_block_bytes())
        throw ScpiException(SCPI_TOO_MUCH_DATA,
            QString("%1 bytes, the limit is %2; read a smaller range or save to a file").arg(size).arg(ctl->max_block_bytes()));

    RawDataJob *job = new RawDataJob(req, ctl);
    std::shared_ptr<DeferredReply> reply = ctx.defer();
    int op = ctl->begin_operation(ctx.connection(), "data");
    ctl->block_gui(true);

    QObject::connect(job, &RawDataJob::finished, ctl, [=](){
        reply->complete(make_block(job->result()));
        ctl->end_operation(op);
        ctl->block_gui(false);
        job->deleteLater();
    });

    job->start();
}

// Rough upper bounds for CSV and VCD, exact for RAW.
static uint64_t estimate_size(CommandContext &ctx)
{
    DataSettings &ds = ctx.connection()->data_settings();
    RawRequest req = make_request(ctx);
    check_request(ds, req);
    uint64_t n = req.stop - req.start;
    uint64_t nch = req.channels.size();

    if (ds.format == DATA_RAW)
        return RawDataJob::payload_size(req);
    if (ds.format == DATA_VCD)
        return 1024 + n * (nch * 4 + 16);
    return 1024 + n * (nch * 10 + 24);
}

static QString checked_file(CommandContext &ctx, const QString &name, const QString &suffix)
{
    QString path = resolve_path(ctx, name);
    QFileInfo info(path);

    if (!suffix.isEmpty() && info.suffix().compare(suffix, Qt::CaseInsensitive) != 0)
        path += "." + suffix;

    if (!QFileInfo(info.absolutePath()).isDir())
        throw ScpiException(SCPI_FILE_NAME_NOT_FOUND, "no such directory: " + info.absolutePath());

    return path;
}

static void run_store_job(CommandContext &ctx, StoreJob *job, StoreJob::Kind kind)
{
    RemoteController *ctl = ctx.controller();

    if (!job->start(kind)){
        QString err = job->error();
        delete job;
        throw ScpiException(SCPI_MASS_STORAGE_ERROR, err);
    }

    int op = ctl->begin_operation(ctx.connection(), "store");
    ctl->block_gui(true);

    QObject::connect(job, &StoreJob::finished, ctl, [=](bool ok, QString err){
        ctl->end_operation(op, ok ? SCPI_NO_ERROR : SCPI_MASS_STORAGE_ERROR, err);
        ctl->block_gui(false);
        job->deleteLater();
    });
}

static void set_store_range(CommandContext &ctx, StoreSession *store)
{
    AppHandles &app = ctx.app();
    DataSettings &ds = ctx.connection()->data_settings();

    if (app.device->get_work_mode() != LOGIC){
        if (ds.start != 0 || ds.stop != 0)
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "a sample range applies to LOGIC data only");
        return;
    }

    data::Snapshot *snap = captured_snapshot(app);
    uint64_t total = total_samples(LOGIC, snap);
    uint64_t stop = (ds.stop == 0 || ds.stop >= total) ? 0 : ds.stop;

    if (ds.start >= total || (stop != 0 && ds.start >= stop))
        throw ScpiException(SCPI_DATA_OUT_OF_RANGE, "start is past the end of the range");

    store->SetDataRange(ds.start, stop);
}

void register_data_commands(CommandRegistry &r, RemoteController *ctl)
{
    (void)ctl;

    r.add(":DATA:FORMat", CMD_NO_GUARD, [](CommandContext &ctx){
        ctx.require(1, 1);
        ctx.connection()->data_settings().format = ctx.choice(0, {"RAW", "CSV", "VCD"});
    }, [](CommandContext &ctx){
        static const char *names[] = {"RAW", "CSV", "VCD"};
        ctx.reply(names[ctx.connection()->data_settings().format]);
    }, "RAW|CSV|VCD");

    r.add(":DATA:SOURce", CMD_NO_GUARD, [](CommandContext &ctx){
        ctx.require(1);
        QList<int> list;
        if (ctx.count() == 1 && ctx.param(0).kind == ScpiParam::Character && ctx.param(0).text == "ALL"){
            ctx.connection()->data_settings().sources = list;
            return;
        }
        for (int i = 0; i < ctx.count(); i++){
            int ch = ctx.channel(i);
            if (!list.contains(ch))
                list.append(ch);
        }
        ctx.connection()->data_settings().sources = list;
    }, [](CommandContext &ctx){
        QList<int> &list = ctx.connection()->data_settings().sources;
        if (list.isEmpty()){
            ctx.reply("ALL");
            return;
        }
        QStringList names;
        for (int ch : list)
            names.append(QString("CHAN%1").arg(ch));
        ctx.reply(names.join(","));
    }, "ALL|CHAN<n>{,CHAN<n>}");

    r.add(":DATA:STARt", CMD_NO_GUARD, [](CommandContext &ctx){
        ctx.require(1, 1);
        ctx.connection()->data_settings().start = (uint64_t)ctx.integer(0, 0, Q_INT64_C(0x7fffffffffffffff));
    }, [](CommandContext &ctx){
        ctx.reply_int((qint64)ctx.connection()->data_settings().start);
    }, "<sample>");

    r.add(":DATA:STOP", CMD_NO_GUARD, [](CommandContext &ctx){
        ctx.require(1, 1);
        ctx.connection()->data_settings().stop = (uint64_t)ctx.integer(0, 0, Q_INT64_C(0x7fffffffffffffff));
    }, [](CommandContext &ctx){
        ctx.reply_int((qint64)ctx.connection()->data_settings().stop);
    }, "<sample, 0 = end>");

    // The Original/Compressed choice of the export dialog: whether a LOGIC
    // CSV keeps rows that repeat the previous one.
    r.add(":DATA:ORIGinal", 0, [](CommandContext &ctx){
        ctx.require(1, 1);
        AppConfig &app = AppConfig::Instance();
        app.appOptions.originalData = ctx.boolean(0);
        app.SaveApp();
    }, [](CommandContext &ctx){
        ctx.reply_bool(AppConfig::Instance().appOptions.originalData);
    }, "ON|OFF");

    r.add(":DATA:PREamble", CMD_NEED_DEVICE, NULL, [](CommandContext &ctx){
        RawRequest req = make_request(ctx);
        check_request(ctx.connection()->data_settings(), req);
        QJsonDocument doc(preamble(ctx, req));
        ctx.reply(QString::fromUtf8(doc.toJson(QJsonDocument::Compact)));
    });

    r.add(":DATA:SIZE", CMD_NEED_DEVICE, NULL, [](CommandContext &ctx){
        ctx.reply_int((qint64)estimate_size(ctx));
    });

    r.add(":DATA[:DATA]", CMD_NEED_DEVICE, NULL, [](CommandContext &ctx){
        read_data(ctx);
    });

    //------------------------------------------------------------ files

    r.add(":MMEMory:CDIRectory", CMD_NO_GUARD, [](CommandContext &ctx){
        ctx.require(1, 1);
        QString dir = resolve_path(ctx, ctx.string(0));
        if (!QFileInfo(dir).isDir())
            throw ScpiException(SCPI_FILE_NAME_NOT_FOUND, "no such directory: " + dir);
        ctx.connection()->data_settings().directory = dir;
    }, [](CommandContext &ctx){
        QString dir = ctx.connection()->data_settings().directory;
        ctx.reply_string(dir.isEmpty() ? QDir::homePath() : dir);
    }, "\"<directory>\"");

    // Save: the whole capture, or for LOGIC the :DATA:STARt/STOP range, to a
    // .dsl file, as File > Save does.
    r.add(":MMEMory:STORe:DATA", CMD_NEED_DEVICE, [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        require_idle(app);
        captured_snapshot(app);

        QString path = checked_file(ctx, ctx.string(0), "dsl");
        StoreJob *job = new StoreJob(app.session, ctx.controller());
        StoreSession *store = job->store();

        try{
            set_store_range(ctx, store);
        }
        catch (...){
            delete job;
            throw;
        }

        store->SetFileName(path);
        store->_sessionDataGetter = app.main;
        run_store_job(ctx, job, StoreJob::Save);
    }, NULL, "\"<file.dsl>\"");

    // Export, as File > Export does. The format comes from the second
    // parameter or from the file extension.
    r.add(":MMEMory:STORe:EXPort", CMD_NEED_DEVICE, [](CommandContext &ctx){
        ctx.require(1, 2);
        AppHandles &app = ctx.app();
        require_idle(app);
        captured_snapshot(app);

        static const QStringList formats = {"CSV", "VCD", "GNUPlot", "SRZip"};
        static const char *ids[] = {"csv", "vcd", "gnuplot", "srzip"};
        QString name = ctx.string(0);
        int fmt = -1;

        if (ctx.has(1)){
            fmt = ctx.choice(1, formats);
        }
        else{
            QString suffix = QFileInfo(name).suffix().toLower();
            for (int i = 0; i < 4; i++){
                if (suffix == ids[i])
                    fmt = i;
            }
            if (fmt < 0)
                throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "give the format or a .csv/.vcd/.gnuplot/.srzip name");
        }

        if (app.device->get_work_mode() != LOGIC && fmt != 0)
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "only CSV is available in " + mode_name(app.device->get_work_mode()) + " mode");

        QString path = checked_file(ctx, name, ids[fmt]);
        StoreJob *job = new StoreJob(app.session, ctx.controller());
        StoreSession *store = job->store();

        try{
            set_store_range(ctx, store);
        }
        catch (...){
            delete job;
            throw;
        }

        store->SetFileName(path);
        store->SetExportFormat(ids[fmt]);
        run_store_job(ctx, job, StoreJob::Export);
    }, NULL, "\"<file>\"[,CSV|VCD|GNUPlot|SRZip]");
}

} // namespace remote
} // namespace pv
