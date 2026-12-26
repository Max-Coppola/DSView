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

// Device selection, work mode, profiles (setups), data files, the GUI lock
// and DSO calibration.

#include "commands.h"
#include "remotecontroller.h"

#include <chrono>
#include <memory>
#include <thread>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <glib.h>

#include "../mainwindow.h"
#include "../sigsession.h"
#include "../deviceagent.h"
#include "../toolbars/samplingbar.h"
#include "../view/view.h"
#include "../view/devmode.h"
#include "../view/dsosignal.h"
#include "../dialogs/calibration.h"

namespace pv {
namespace remote {

struct DeviceEntry
{
    ds_device_handle    handle;
    QString             name;
};

static std::vector<DeviceEntry> device_list(AppHandles &app, int &active)
{
    std::vector<DeviceEntry> list;
    int count = 0;
    active = -1;

    struct ds_device_base_info *array = app.session->get_device_list(count, active);
    if (array == NULL)
        return list;

    for (int i = 0; i < count; i++){
        DeviceEntry e;
        e.handle = array[i].handle;
        e.name = QString::fromLocal8Bit(array[i].name);
        QString uid = QString::fromLocal8Bit(array[i].unique_id).trimmed();
        if (!uid.isEmpty())
            e.name = QString("%1 [%2]").arg(e.name, uid);
        list.push_back(e);
    }
    g_free(array);
    return list;
}

// The device selector and File > Open ask before they drop a capture that
// is not saved; a remote command needs ,FORCe (parameter param) instead.
static void require_saved(CommandContext &ctx, int param)
{
    if (ctx.has(param)){
        ctx.choice(param, {"FORCe"});
        return;
    }
    SigSession *session = ctx.app().session;
    if (session->have_hardware_data() && session->is_first_store_confirm())
        throw ScpiException(SCPI_SETTINGS_CONFLICT, "the captured data is not saved; add ,FORCE to discard it");
}

//------------------------------------------------------------ calibration

// DSO auto calibration without the waiting dialog: the same polling as
// WaitingDialog::changeText(), and "Save" once the device is done. Like the
// dialog, it keeps the GUI from changing anything meanwhile.
class AutoCalibration
{
public:
    // WaitingDialog checks the device on every 7th tick of its 300 ms timer.
    static const int PollMs = 2100;

    static AutoCalibration *running;

    AutoCalibration(CommandContext &ctx)
    {
        _ctl = ctx.controller();
        _app = ctx.app();
        _device = _app.device->handle();
        _finishing = false;

        _app.device->set_config_bool(SR_CONF_ZERO, true);
        _index_back = _app.sampling_bar->begin_zero_adj();
        _op = _ctl->begin_operation(ctx.connection(), "calibration");
        _ctl->block_gui(true);

        _timer = new QTimer(_ctl);
        _timer->setInterval(PollMs);
        QObject::connect(_timer, &QTimer::timeout, [this](){ poll(); });
        _timer->start();
        running = this;
    }

    void finish(bool save)
    {
        if (_finishing)
            return;
        _finishing = true;
        _timer->stop();

        DeviceAgent *dev = _app.device;
        _ctl->run_job([dev, save](){
            if (save){
                dev->set_config_bool(SR_CONF_ZERO_SET, true);
            }
            else{
                dev->set_config_bool(SR_CONF_ZERO, false);
                dev->set_config_bool(SR_CONF_ZERO_LOAD, true);
            }
        }, [this, save](){
            _app.sampling_bar->end_zero_adj(_index_back, !save);
            end(SCPI_NO_ERROR, QString());
        });
    }

private:
    void poll()
    {
        DeviceAgent *dev = _app.device;

        // Unplugged, or another device selected: nothing to save to.
        if (!dev->have_instance() || dev->handle() != _device){
            _timer->stop();
            end(SCPI_HARDWARE_MISSING, "the device went away");
            return;
        }

        bool comb_comp_en = false;
        bool zero_fgain = false;

        if (dev->get_config_bool(SR_CONF_PROBE_COMB_COMP_EN, comb_comp_en) && comb_comp_en){
            if (dev->get_config_bool(SR_CONF_ZERO_COMB_FGAIN, zero_fgain) && zero_fgain){
                for (auto s : _app.session->get_signals()){
                    if (s->signal_type() == SR_CHANNEL_DSO){
                        view::DsoSignal *dsoSig = (view::DsoSignal*)s;
                        dsoSig->set_enable(dsoSig->get_index() == 0);
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                dev->set_config_bool(SR_CONF_ZERO_COMB, true);
            }
        }

        bool zero = true;
        if (dev->get_config_bool(SR_CONF_ZERO, zero) && !zero)
            finish(true);
    }

    void end(int code, const QString &detail)
    {
        _ctl->block_gui(false);
        _ctl->end_operation(_op, code, detail);
        _timer->deleteLater();
        running = NULL;
        delete this;
    }

    RemoteController    *_ctl;
    AppHandles          _app;
    ds_device_handle    _device;
    QTimer              *_timer;
    int                 _index_back;
    int                 _op;
    bool                _finishing;
};

AutoCalibration *AutoCalibration::running = NULL;

// Saving, reloading or resetting calibration data takes a while; the GUI
// runs it off its thread behind a progress dialog.
static void calibration_store(CommandContext &ctx, int key)
{
    RemoteController *ctl = ctx.controller();
    DeviceAgent *dev = ctx.app().device;
    view::View *view = ctx.app().view;
    int op = ctl->begin_operation(ctx.connection(), "calibration");

    ctl->run_job([dev, key](){
        dev->set_config_bool(key, true);
    }, [ctl, op, view](){
        if (view->calibration_dialog() != NULL)
            view->calibration_dialog()->update_device_info();
        ctl->end_operation(op);
    });
}

// The three controls of each channel in the manual calibration panel.
enum ManualValue
{
    MANUAL_GAIN,
    MANUAL_OFFSET,
    MANUAL_COMPENSATION,
};

static void manual_value(CommandContext &ctx, ManualValue what)
{
    AppHandles &app = ctx.app();
    sr_channel *probe = suffix_probe(ctx);

    if (!ctx.is_query())
    {
        ctx.require(1, 1);

        if (what == MANUAL_GAIN){
            uint64_t def = 0;
            int range = 0;
            app.device->get_config_uint64(SR_CONF_PROBE_VGAIN_DEFAULT, def, probe, NULL);
            app.device->get_config_uint16(SR_CONF_PROBE_VGAIN_RANGE, range, probe, NULL);
            qint64 v = ctx.integer(0, -range / 2, range / 2);
            app.device->set_config_uint64(SR_CONF_PROBE_VGAIN, def + v, probe, NULL);
        }
        else if (what == MANUAL_OFFSET){
            int margin = 0;
            app.device->get_config_uint16(SR_CONF_PROBE_PREOFF_MARGIN, margin, probe, NULL);
            app.device->set_config_uint16(SR_CONF_PROBE_PREOFF, (int)ctx.integer(0, 0, margin), probe, NULL);
        }
        else{
            bool en = false;
            if (!app.device->get_config_bool(SR_CONF_PROBE_COMB_COMP_EN, en) || !en)
                throw ScpiException(SCPI_SETTINGS_CONFLICT, "this device has no compensation setting");
            app.device->set_config_int16(SR_CONF_PROBE_COMB_COMP, (int)ctx.integer(0, -127, 127), probe, NULL);
        }

        if (app.view->calibration_dialog() != NULL)
            app.view->calibration_dialog()->update_device_info();
        return;
    }

    if (what == MANUAL_GAIN){
        uint64_t gain = 0, def = 0;
        app.device->get_config_uint64(SR_CONF_PROBE_VGAIN, gain, probe, NULL);
        app.device->get_config_uint64(SR_CONF_PROBE_VGAIN_DEFAULT, def, probe, NULL);
        ctx.reply_int((qint64)gain - (qint64)def);
    }
    else if (what == MANUAL_OFFSET){
        int v = 0;
        app.device->get_config_uint16(SR_CONF_PROBE_PREOFF, v, probe, NULL);
        ctx.reply_int(v);
    }
    else{
        int v = 0;
        app.device->get_config_int16(SR_CONF_PROBE_COMB_COMP, v, probe, NULL);
        ctx.reply_int(v);
    }
}

//------------------------------------------------------------ registration

void register_system_commands(CommandRegistry &r)
{
    r.add(":SYSTem:DEVice:LIST", 0, NULL, [](CommandContext &ctx){
        int active = -1;
        QStringList names;
        for (const DeviceEntry &e : device_list(ctx.app(), active))
            names.append(quote_string(e.name));
        ctx.reply(names.join(","));
    });

    // The device selector. FORCe drops captured data that is not saved.
    r.add(":SYSTem:DEVice[:SELect]", CMD_STOPPED, [](CommandContext &ctx){
        ctx.require(1, 2);
        AppHandles &app = ctx.app();
        int active = -1;
        std::vector<DeviceEntry> list = device_list(app, active);
        int index = (int)ctx.integer(0, 0, (qint64)list.size() - 1);

        require_idle(app);
        if (index == active)
            return;
        require_saved(ctx, 1);

        QString error;
        if (!app.sampling_bar->select_device(list[index].handle, &error))
            throw ScpiException(SCPI_SETTINGS_CONFLICT, error);
    }, [](CommandContext &ctx){
        int active = -1;
        device_list(ctx.app(), active);
        ctx.reply_int(active);
    }, "<index>[,FORCe]");

    r.add(":SYSTem:DEVice:INFO", CMD_NEED_DEVICE, NULL, [](CommandContext &ctx){
        DeviceAgent *dev = ctx.app().device;
        QJsonObject o;
        o["name"] = dev->name();
        o["driver"] = dev->driver_name();
        o["kind"] = dev->is_file() ? "FILE" : (dev->is_demo() ? "DEMO" : "HARDWARE");
        o["mode"] = mode_name(dev->get_work_mode());

        int v = 0;
        uint64_t u = 0;
        if (dev->get_config_byte(SR_CONF_USB_SPEED, v))
            o["usb_speed"] = v;
        if (dev->get_config_int16(SR_CONF_TOTAL_CH_NUM, v))
            o["total_channels"] = v;
        if (dev->get_config_int16(SR_CONF_VLD_CH_NUM, v))
            o["valid_channels"] = v;
        if (dev->get_config_uint64(SR_CONF_HW_DEPTH, u))
            o["hw_depth"] = (double)u;
        if (dev->get_config_uint64(SR_CONF_MAX_DSO_SAMPLERATE, u))
            o["max_dso_samplerate"] = (double)u;

        QJsonArray modes;
        for (int m : {LOGIC, DSO, ANALOG}){
            if (ctx.app().view->dev_mode()->has_mode(m))
                modes.append(mode_name(m));
        }
        o["modes"] = modes;
        ctx.reply(QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
    });

    // The work mode menu of the view.
    r.add(":SYSTem:MODE", CMD_NEED_DEVICE | CMD_STOPPED | CMD_NOT_FILE, [](CommandContext &ctx){
        ctx.require(1, 1);
        static const int modes[] = {LOGIC, DSO, ANALOG};
        int mode = modes[ctx.choice(0, {"LOGic", "DSO", "ANALog"})];
        AppHandles &app = ctx.app();

        require_idle(app);
        if (!app.view->dev_mode()->has_mode(mode))
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "this device has no " + mode_name(mode) + " mode");
        app.view->dev_mode()->switch_mode(mode);
    }, [](CommandContext &ctx){
        ctx.reply(mode_name(ctx.app().device->get_work_mode()));
    }, "LOGic|DSO|ANALog");

    //------------------------------------------------------------ setups

    // The device profile (.dsc JSON): every setting the File > Config menu
    // stores, as a block.
    r.add(":SYSTem:SETup", CMD_NEED_DEVICE | CMD_STOPPED | CMD_NOT_FILE, [](CommandContext &ctx){
        ctx.require(1, 1);
        require_idle(ctx.app());
        QString error;
        if (!ctx.app().main->apply_profile_json(ctx.block(0), error))
            throw ScpiException(SCPI_SETTINGS_CONFLICT, error);
    }, [](CommandContext &ctx){
        QByteArray json = ctx.app().main->profile_json();
        if (json.isEmpty())
            throw ScpiException(SCPI_EXECUTION_ERROR, "the profile could not be generated");
        ctx.reply_block(json);
    }, "<block>");

    r.add(":SYSTem:SETup:DEFault", CMD_NEED_DEVICE | CMD_STOPPED | CMD_NOT_FILE, [](CommandContext &ctx){
        ctx.require(0, 0);
        require_idle(ctx.app());
        QString error;
        if (!ctx.app().main->load_default_profile(error))
            throw ScpiException(SCPI_SETTINGS_CONFLICT, error);
    }, NULL);

    // Reset: stop and load the device's default profile.
    r.add("*RST", CMD_NEED_DEVICE | CMD_NOT_FILE, [](CommandContext &ctx){
        ctx.require(0, 0);
        AppHandles &app = ctx.app();
        if (app.session->is_working())
            app.session->stop_capture();
        if (app.session->is_working())
            throw ScpiException(SCPI_EXECUTION_ERROR, "the capture did not stop");
        if (app.session->is_saving())
            throw ScpiException(SCPI_EXECUTION_ERROR, "busy saving data");

        QString error;
        if (!app.main->load_default_profile(error))
            throw ScpiException(SCPI_SETTINGS_CONFLICT, error);
    }, NULL);

    r.add(":MMEMory:STORe:SETup", CMD_NEED_DEVICE | CMD_NOT_FILE, [](CommandContext &ctx){
        ctx.require(1, 1);
        QString path = output_path(ctx, ctx.string(0), "dsc");
        QString error;
        if (!ctx.app().main->store_profile_file(path, error))
            throw ScpiException(SCPI_MASS_STORAGE_ERROR, error);
    }, NULL, "\"<file.dsc>\"");

    r.add(":MMEMory:LOAD:SETup", CMD_NEED_DEVICE | CMD_STOPPED | CMD_NOT_FILE, [](CommandContext &ctx){
        ctx.require(1, 1);
        require_idle(ctx.app());
        QString path = input_path(ctx, ctx.string(0));
        QString error;
        if (!ctx.app().main->load_profile_file(path, error))
            throw ScpiException(SCPI_SETTINGS_CONFLICT, error);
    }, NULL, "\"<file.dsc>\"");

    // File > Open. The file becomes the device and its data loads like a
    // capture; *OPC waits for it.
    r.add(":MMEMory:LOAD:DATA", CMD_STOPPED, [](CommandContext &ctx){
        ctx.require(1, 2);
        AppHandles &app = ctx.app();
        require_idle(app);
        QString path = input_path(ctx, ctx.string(0));
        require_saved(ctx, 1);

        QString error;
        if (!app.main->open_data_file(path, error))
            throw ScpiException(SCPI_SETTINGS_CONFLICT, error);

        // The data loads in a capture that starts 100 ms after the device
        // switch, then the file's decoders run; the operation ends once
        // both are done (or the capture did not start within 5 s).
        static const int PollMs = 100;
        static const int StartPolls = 50;
        RemoteController *ctl = ctx.controller();
        int op = ctl->begin_operation(ctx.connection(), "load");
        QTimer *timer = new QTimer(ctl);
        auto started = std::make_shared<bool>(false);
        auto polls = std::make_shared<int>(0);
        SigSession *session = app.session;

        QObject::connect(timer, &QTimer::timeout, [=](){
            ++*polls;
            if (session->is_working())
                *started = true;
            bool done = (*started && !session->is_working() && !session->is_decoding())
                     || (!*started && *polls > StartPolls);
            if (done){
                timer->stop();
                timer->deleteLater();
                ctl->end_operation(op);
            }
        });
        timer->start(PollMs);
    }, NULL, "\"<file.dsl>\"[,FORCe]");

    //------------------------------------------------------------ GUI lock

    r.add(":SYSTem:RWLock", CMD_NO_GUARD, [](CommandContext &ctx){
        ctx.require(0, 0);
        ctx.controller()->set_rw_lock(ctx.connection(), true);
    }, [](CommandContext &ctx){
        ctx.reply_bool(ctx.controller()->is_rw_locked());
    });

    r.add(":SYSTem:REMote", CMD_NO_GUARD, [](CommandContext &ctx){
        ctx.require(0, 0);
        ctx.controller()->set_rw_lock(ctx.connection(), false);
    }, NULL);

    // From any connection, so a second client can give the GUI back when
    // the one that locked it hangs.
    r.add(":SYSTem:LOCal", CMD_NO_GUARD, [](CommandContext &ctx){
        ctx.require(0, 0);
        ctx.controller()->set_rw_lock(NULL, false);
    }, NULL);

    //------------------------------------------------------------ calibration

    const int cal = CMD_DSO | CMD_HARDWARE;

    // Auto calibration: as Options > Auto Calibration followed by "Save" in
    // the waiting dialog. *OPC waits for it.
    r.add(":CALibration:AUTO", cal | CMD_STOPPED, [](CommandContext &ctx){
        ctx.require(0, 0);
        bool have = false;
        if (!ctx.app().device->get_config_bool(SR_CONF_HAVE_ZERO, have) || !have)
            throw ScpiException(SCPI_SETTINGS_CONFLICT, "this device has no auto calibration");
        if (AutoCalibration::running != NULL)
            throw ScpiException(SCPI_EXECUTION_ERROR, "calibration running");
        require_idle(ctx.app());
        new AutoCalibration(ctx);
    }, NULL);

    // Aborts a running auto calibration, or answers "No" to a pending one
    // (the prompt the Start button shows).
    r.add(":CALibration:AUTO:ABORt", cal | CMD_NO_GUARD, [](CommandContext &ctx){
        ctx.require(0, 0);
        if (AutoCalibration::running != NULL)
            AutoCalibration::running->finish(false);
        else
            ctx.app().device->set_config_bool(SR_CONF_ZERO, false);
    }, NULL);

    r.add(":CALibration:AUTO:STATe", cal, NULL, [](CommandContext &ctx){
        bool zero = false;
        ctx.app().device->get_config_bool(SR_CONF_ZERO, zero);
        if (AutoCalibration::running != NULL)
            ctx.reply("RUNNING");
        else
            ctx.reply(zero ? "PENDING" : "IDLE");
    });

    // The manual calibration panel (Options > Manual Calibration).
    r.add(":CALibration:MANual", cal, [](CommandContext &ctx){
        ctx.require(1, 1);
        view::View *view = ctx.app().view;
        if (ctx.boolean(0)){
            ctx.app().device->set_config_bool(SR_CONF_CALI, true);
            view->check_calibration();
        }
        else if (view->calibration_dialog() != NULL){
            static_cast<QDialog*>(view->calibration_dialog())->reject(); // closes the panel, clears SR_CONF_CALI
        }
        else{
            ctx.app().device->set_config_bool(SR_CONF_CALI, false);
        }
    }, [](CommandContext &ctx){
        bool cali = false;
        ctx.app().device->get_config_bool(SR_CONF_CALI, cali);
        ctx.reply_bool(cali);
    }, "ON|OFF");

    r.add(":CALibration:MANual:CHANnel#:GAIN", cal, [](CommandContext &ctx){
        manual_value(ctx, MANUAL_GAIN);
    }, [](CommandContext &ctx){
        manual_value(ctx, MANUAL_GAIN);
    }, "<offset from default gain>");

    r.add(":CALibration:MANual:CHANnel#:OFFSet", cal, [](CommandContext &ctx){
        manual_value(ctx, MANUAL_OFFSET);
    }, [](CommandContext &ctx){
        manual_value(ctx, MANUAL_OFFSET);
    }, "<value>");

    r.add(":CALibration:MANual:CHANnel#:COMPensation", cal, [](CommandContext &ctx){
        manual_value(ctx, MANUAL_COMPENSATION);
    }, [](CommandContext &ctx){
        manual_value(ctx, MANUAL_COMPENSATION);
    }, "<-127..127>");

    // The manual calibration panel's Save, Abort (reload) and Reset buttons.
    r.add(":CALibration:SAVE", cal, [](CommandContext &ctx){
        ctx.require(0, 0);
        calibration_store(ctx, SR_CONF_ZERO_SET);
    }, NULL);

    r.add(":CALibration:LOAD", cal, [](CommandContext &ctx){
        ctx.require(0, 0);
        calibration_store(ctx, SR_CONF_ZERO_LOAD);
    }, NULL);

    r.add(":CALibration:DEFault", cal, [](CommandContext &ctx){
        ctx.require(0, 0);
        calibration_store(ctx, SR_CONF_ZERO_DEFAULT);
    }, NULL);
}

} // namespace remote
} // namespace pv
