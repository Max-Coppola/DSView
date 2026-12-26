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

// Display and application settings: theme, language, docks, the time
// view's zoom and scroll, screenshots, and :SYSTem:OPTion, a generic path to
// every application option (AppOptions) with the same save and broadcast as
// the dialog that edits it.

#include "commands.h"
#include "remotecontroller.h"

#include <QBuffer>
#include <QColor>
#include <QCoreApplication>
#include <QEvent>
#include <QFileInfo>
#include <QImageWriter>
#include <QMetaObject>
#include <QPixmap>
#include <math.h>
#include <algorithm>

#include "../mainwindow.h"
#include "../sigsession.h"
#include "../deviceagent.h"
#include "../log.h"
#include "../config/appconfig.h"
#include "../interface/icallbacks.h"
#include "../toolbars/trigbar.h"
#include "../view/view.h"

namespace pv {
namespace remote {

//------------------------------------------------------------ view

// Brings the view's size up to date: showing or hiding a dock resizes it
// only when the posted layout request runs. Throws if it has no width.
static void update_view_size(AppHandles &app)
{
    QCoreApplication::sendPostedEvents(NULL, QEvent::LayoutRequest);

    if (app.view->get_view_width() <= 0)
        throw ScpiException(SCPI_EXECUTION_ERROR, "the waveform view has no size");
}

//------------------------------------------------------------ screenshot

static const QStringList image_formats = {"PNG", "JPEG", "BMP"};

// The window as Qt draws it rather than as read back from the screen, so it
// is complete while other windows cover it.
static QPixmap grab_window(AppHandles &app)
{
    QPixmap pixmap = app.main->window()->grab();
    if (pixmap.isNull())
        throw ScpiException(SCPI_EXECUTION_ERROR, "can't grab the window");
    return pixmap;
}

//------------------------------------------------------------ application options

enum OptionEffect
{
    EFFECT_SAVE,        // saved; read where it is used
    EFFECT_APP,         // options dialog: DSV_MSG_APP_OPTIONS_CHANGED
    EFFECT_FONT,        // options dialog: DSV_MSG_FONT_OPTIONS_CHANGED
    EFFECT_LOG,         // log options dialog
    EFFECT_REMOTE,      // the remote servers restart
    EFFECT_HISTORY,     // user history: SaveHistory
    EFFECT_TRACE,       // View::set_trace_height_factor
    EFFECT_SPLIT,       // TrigBar split button
};

struct AppOption
{
    QString         name;   // the field name, as in the config file
    OptionEffect    effect;
    bool            *b;
    int             *i;
    float           *f;
    QString         *s;
    QColor          *c;
    bool            alpha;  // a colour with an alpha channel
    double          min;
    double          max;
    QStringList     spelled;    // a string with fixed values: their mnemonics
    QStringList     values;     //   and the stored values
};

static std::vector<AppOption>& app_options()
{
    static std::vector<AppOption> list;
    if (!list.empty())
        return list;

    AppConfig &cfg = AppConfig::Instance();
    AppOptions &o = cfg.appOptions;
    UserHistory &h = cfg.userHistory;

    auto make = [](const char *name, OptionEffect effect){
        AppOption a;
        a.name = name;
        a.effect = effect;
        a.b = NULL;
        a.i = NULL;
        a.f = NULL;
        a.s = NULL;
        a.c = NULL;
        a.alpha = false;
        a.min = 0;
        a.max = 0;
        return a;
    };
    auto add_bool = [&](const char *name, bool &v, OptionEffect effect){
        AppOption a = make(name, effect);
        a.b = &v;
        list.push_back(a);
    };
    auto add_int = [&](const char *name, int &v, int min, int max, OptionEffect effect){
        AppOption a = make(name, effect);
        a.i = &v;
        a.min = min;
        a.max = max;
        list.push_back(a);
    };
    auto add_float = [&](const char *name, float &v, double min, double max, OptionEffect effect){
        AppOption a = make(name, effect);
        a.f = &v;
        a.min = min;
        a.max = max;
        list.push_back(a);
    };
    auto add_string = [&](const char *name, QString &v, OptionEffect effect){
        AppOption a = make(name, effect);
        a.s = &v;
        list.push_back(a);
    };
    auto add_color = [&](const char *name, QColor &v, bool alpha, OptionEffect effect){
        AppOption a = make(name, effect);
        a.c = &v;
        a.alpha = alpha;
        list.push_back(a);
    };

    float font_min = 0;
    float font_max = 0;
    AppConfig::GetFontSizeRange(&font_min, &font_max);

    add_bool("quickScroll", o.quickScroll, EFFECT_APP);
    add_bool("originalData", o.originalData, EFFECT_SAVE);
    add_bool("ableSaveLog", o.ableSaveLog, EFFECT_LOG);
    add_bool("appendLogMode", o.appendLogMode, EFFECT_LOG);
    add_int("logLevel", o.logLevel, 0, 5, EFFECT_LOG);
    add_bool("transDecoderDlg", o.transDecoderDlg, EFFECT_SAVE);
    add_bool("trigPosDisplayInMid", o.trigPosDisplayInMid, EFFECT_APP);
    add_bool("displayProfileInBar", o.displayProfileInBar, EFFECT_APP);
    add_bool("swapBackBufferAlways", o.swapBackBufferAlways, EFFECT_APP);
    add_bool("autoScrollLatestData", o.autoScrollLatestData, EFFECT_APP);
    add_bool("verticalScrollIsZoom", o.verticalScrollIsZoom, EFFECT_APP);
    add_float("fontSize", o.fontSize, font_min, font_max, EFFECT_FONT);
    add_float("traceHeightFactor", o.traceHeightFactor, view::View::MinTraceHeightFactor,
              view::View::MaxTraceHeightFactor, EFFECT_TRACE);

    AppOption units = make("rulerTimeUnits", EFFECT_APP);
    units.s = &o.rulerTimeUnits;
    units.spelled = QStringList{"TIME", "SAMPles"};
    units.values = QStringList{RULER_UNIT_TIME, RULER_UNIT_SAMPLES};
    list.push_back(units);
    add_bool("rulerTimeFromStart", o.rulerTimeFromStart, EFFECT_APP);
    // 0 is the style's default size.
    add_int("toolbarIconSize", o.toolbarIconSize, 0, MaxToolbarIconSize, EFFECT_APP);

    add_bool("antialias", o.antialias, EFFECT_APP);
    add_int("minDecoderFontWidthPercent", o.minDecoderFontWidthPercent, 25, 250, EFFECT_APP);
    add_int("maxDecoderFontWidthPercent", o.maxDecoderFontWidthPercent, 25, 250, EFFECT_APP);
    add_bool("decoderDynamicFontWidth", o.decoderDynamicFontWidth, EFFECT_APP);
    add_bool("dontAskSaveOnExit", o.dontAskSaveOnExit, EFFECT_APP);
    add_float("logicSignalLineWidth", o.logicSignalLineWidth, 1.0, 4.0, EFFECT_APP);
    add_bool("logicChannelDivider", o.logicChannelDivider, EFFECT_APP);
    add_bool("logicSnapVScroll", o.logicSnapVScroll, EFFECT_APP);
    add_bool("showTimeBar", o.showTimeBar, EFFECT_APP);
    add_bool("colorLogicHigh", o.colorLogicHigh, EFFECT_APP);
    add_color("logicHighColor", o.logicHighColor, false, EFFECT_APP);
    add_bool("colorLogicLow", o.colorLogicLow, EFFECT_APP);
    add_color("logicLowColor", o.logicLowColor, false, EFFECT_APP);
    add_bool("fillLogicHigh", o.fillLogicHigh, EFFECT_APP);
    add_color("logicFillColor", o.logicFillColor, true, EFFECT_APP);
    add_bool("showSamplePoints", o.showSamplePoints, EFFECT_APP);
    add_bool("cursorDeltaBand", o.cursorDeltaBand, EFFECT_APP);
    add_bool("cursorBandShade", o.cursorBandShade, EFFECT_APP);
    add_bool("dsoSplitChannels", o.dsoSplitChannels, EFFECT_SPLIT);
    add_float("dsoSignalLineWidth", o.dsoSignalLineWidth, 1.0, 4.0, EFFECT_APP);
    add_int("dsoPersistenceMs", o.dsoPersistenceMs, 0, 10000, EFFECT_APP);

    add_bool("remoteTcpEnable", o.remoteTcpEnable, EFFECT_REMOTE);
    add_int("remoteTcpPort", o.remoteTcpPort, 1, 65535, EFFECT_REMOTE);
    add_bool("remoteBindAny", o.remoteBindAny, EFFECT_REMOTE);
    add_bool("remoteLocalEnable", o.remoteLocalEnable, EFFECT_REMOTE);
    add_string("remoteLocalName", o.remoteLocalName, EFFECT_REMOTE);
    add_int("remoteMaxBlockMB", o.remoteMaxBlockMB, 1, 999, EFFECT_REMOTE);

    // The "don't show again" choices of the startup hints.
    add_bool("showDocuments", h.showDocuments, EFFECT_HISTORY);
    add_bool("showDriverHint", h.showDriverHint, EFFECT_HISTORY);

    return list;
}

static AppOption& find_option(const QString &name)
{
    for (AppOption &a : app_options()){
        if (a.name.compare(name, Qt::CaseInsensitive) == 0)
            return a;
    }
    throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "unknown option \"" + name + "\"; see :SYSTem:OPTion:LIST?");
}

static void reply_option(CommandContext &ctx, const AppOption &a)
{
    if (a.b != NULL)
        ctx.reply_bool(*a.b);
    else if (a.i != NULL)
        ctx.reply_int(*a.i);
    else if (a.f != NULL)
        ctx.reply_number(*a.f);
    else if (a.c != NULL)
        ctx.reply_string(a.c->name(a.alpha ? QColor::HexArgb : QColor::HexRgb));
    else if (!a.values.isEmpty()){
        int k = a.values.indexOf(*a.s);
        ctx.reply_choice(a.spelled[k < 0 ? 0 : k]);
    }
    else
        ctx.reply_string(*a.s);
}

// What the dialog that edits the option does after OK.
static void apply_option_effect(AppHandles &app, const AppOption &a)
{
    AppConfig &cfg = AppConfig::Instance();

    switch (a.effect)
    {
    case EFFECT_SAVE:
        cfg.SaveApp();
        break;

    case EFFECT_APP:
        cfg.SaveApp();
        app.session->broadcast_msg(DSV_MSG_APP_OPTIONS_CHANGED);
        break;

    case EFFECT_FONT:
        cfg.SaveApp();
        app.session->broadcast_msg(DSV_MSG_FONT_OPTIONS_CHANGED);
        break;

    case EFFECT_LOG:
        cfg.SaveApp();
        dsv_log_level(cfg.appOptions.logLevel);
        if (cfg.appOptions.ableSaveLog)
            dsv_log_enalbe_logfile(false);
        dsv_set_log_file_enable(cfg.appOptions.ableSaveLog);
        break;

    case EFFECT_REMOTE:
        cfg.SaveApp();
        // After this command's reply. Open connections stay, unless both
        // servers are now off.
        QMetaObject::invokeMethod(app.main, "restart_remote", Qt::QueuedConnection);
        break;

    case EFFECT_HISTORY:
        cfg.SaveHistory();
        break;

    case EFFECT_TRACE:
        app.view->set_trace_height_factor(*a.f);
        break;

    case EFFECT_SPLIT:
        cfg.SaveApp();
        app.trig_bar->set_dso_split(*a.b);
        break;
    }
}

static void set_option(CommandContext &ctx, AppOption &a)
{
    AppHandles &app = ctx.app();
    AppOptions &o = AppConfig::Instance().appOptions;

    if (a.b != NULL){
        bool v = ctx.boolean(1);
        if (v == *a.b)
            return;
        *a.b = v;
    }
    else if (a.i != NULL){
        int v = (int)ctx.integer(1, (qint64)a.min, (qint64)a.max);
        if (a.i == &o.toolbarIconSize && v != 0 && v < MinToolbarIconSize)
            throw ScpiException(SCPI_DATA_OUT_OF_RANGE, QString("0 or %1 to %2")
                                .arg(MinToolbarIconSize).arg(MaxToolbarIconSize));
        if (v == *a.i)
            return;
        *a.i = v;

        // The dialog's two width spin boxes push each other.
        if (a.i == &o.minDecoderFontWidthPercent && o.maxDecoderFontWidthPercent < v)
            o.maxDecoderFontWidthPercent = v;
        if (a.i == &o.maxDecoderFontWidthPercent && o.minDecoderFontWidthPercent > v)
            o.minDecoderFontWidthPercent = v;
    }
    else if (a.f != NULL){
        float v = (float)ctx.number(1, a.min, a.max);
        if (v == *a.f)
            return;
        *a.f = v;
    }
    else if (a.c != NULL){
        QColor v(ctx.string(1).trimmed());
        if (!v.isValid())
            throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "not a colour: \"" + ctx.string(1) + "\"");
        if (!a.alpha)
            v.setAlpha(255);
        if (v == *a.c)
            return;
        *a.c = v;
    }
    else if (!a.values.isEmpty()){
        QString v = a.values[ctx.choice(1, a.spelled)];
        if (v == *a.s)
            return;
        *a.s = v;
    }
    else{
        QString v = ctx.string(1);
        if (v == *a.s)
            return;
        *a.s = v;
    }

    apply_option_effect(app, a);
}

// "BOOL", "INT,<min>,<max>", "FLOAT,<min>,<max>", "CHOICE,<a>,<b>,...",
// "COLOR", "COLOR,ALPHA" or "STRING".
static QString option_info(const AppOption &a)
{
    if (a.b != NULL)
        return "BOOL";
    if (a.i != NULL)
        return "INT," + format_int((qint64)a.min) + "," + format_int((qint64)a.max);
    if (a.f != NULL)
        return "FLOAT," + format_number(a.min) + "," + format_number(a.max);
    if (a.c != NULL)
        return a.alpha ? "COLOR,ALPHA" : "COLOR";
    if (!a.values.isEmpty()){
        QStringList list;
        for (const QString &c : a.spelled)
            list.append(short_form(c));
        return "CHOICE," + list.join(",");
    }
    return "STRING";
}

//------------------------------------------------------------ registration

void register_display_commands(CommandRegistry &r)
{
    static const QStringList themes = {"DARK", "LIGHT", "LATTe", "FRAPpe"};
    static const QStringList theme_styles = {THEME_STYLE_DARK, THEME_STYLE_LIGHT,
                                             THEME_STYLE_LATTE, THEME_STYLE_FRAPPE};

    r.add(":DISPlay:THEMe", 0, [](CommandContext &ctx){
        ctx.require(1, 1);
        ctx.app().main->switchTheme(theme_styles[ctx.choice(0, themes)]);
    }, [](CommandContext &ctx){
        int k = theme_styles.indexOf(AppConfig::Instance().frameOptions.style);
        ctx.reply_choice(themes[k < 0 ? 0 : k]);
    }, "DARK|LIGHT|LATTe|FRAPpe");

    static const QStringList languages = {"EN", "CN", "DE"};
    static const std::vector<int> language_ids = {LAN_EN, LAN_CN, LAN_DE};

    r.add(":SYSTem:LANGuage", 0, [](CommandContext &ctx){
        ctx.require(1, 1);
        ctx.app().main->switchLanguage(language_ids[ctx.choice(0, languages)]);
    }, [](CommandContext &ctx){
        int lang = AppConfig::Instance().frameOptions.language;
        int k = 0;
        for (int i = 0; i < (int)language_ids.size(); i++){
            if (language_ids[i] == lang)
                k = i;
        }
        ctx.reply_choice(languages[k]);
    }, "EN|CN|DE");

    //------------------------------------------------------------ docks

    struct DockCommand
    {
        const char                  *pattern;
        toolbars::TrigBar::DockKind dock;
    };
    static const DockCommand docks[] = {
        {":DISPlay:DOCK:TRIGger", toolbars::TrigBar::DOCK_TRIGGER},
        {":DISPlay:DOCK:PROTocol", toolbars::TrigBar::DOCK_PROTOCOL},
        {":DISPlay:DOCK:MEASure", toolbars::TrigBar::DOCK_MEASURE},
        {":DISPlay:DOCK:SEARch", toolbars::TrigBar::DOCK_SEARCH},
    };

    // The dock buttons of the trigger bar. Each work mode remembers its own
    // set of open docks.
    for (const DockCommand &d : docks)
    {
        const toolbars::TrigBar::DockKind dock = d.dock;

        r.add(d.pattern, CMD_NEED_DEVICE, [dock](CommandContext &ctx){
            ctx.require(1, 1);
            bool show = ctx.boolean(0);
            toolbars::TrigBar *bar = ctx.app().trig_bar;

            if (!bar->dock_available(dock)){
                if (show)
                    throw ScpiException(SCPI_SETTINGS_CONFLICT, "not available in "
                                        + mode_name(ctx.app().device->get_work_mode()) + " mode");
                return;
            }
            bar->set_dock_shown(dock, show);
        }, [dock](CommandContext &ctx){
            toolbars::TrigBar *bar = ctx.app().trig_bar;
            ctx.reply_bool(bar->dock_available(dock) && bar->dock_shown(dock));
        }, "ON|OFF");
    }

    r.add(":DISPlay:DSO:SPLit", CMD_DSO, [](CommandContext &ctx){
        ctx.require(1, 1);
        ctx.app().trig_bar->set_dso_split(ctx.boolean(0));
    }, [](CommandContext &ctx){
        ctx.reply_bool(AppConfig::Instance().appOptions.dsoSplitChannels);
    }, "ON|OFF");

    // Ctrl+Shift+wheel. Applies to the logic traces.
    r.add(":DISPlay:TRACe:HEIGht", 0, [](CommandContext &ctx){
        ctx.require(1, 1);
        ctx.app().view->set_trace_height_factor(
            ctx.number(0, view::View::MinTraceHeightFactor, view::View::MaxTraceHeightFactor));
    }, [](CommandContext &ctx){
        ctx.reply_number(ctx.app().view->get_trace_height_factor());
    }, "<factor>");

    //------------------------------------------------------------ time view

    // Horizontal zoom, in seconds per pixel. In DSO mode the zoom is the
    // time base (:TIMebase:SCALe).
    r.add(":DISPlay:VIEW:SCALe", CMD_LOGIC | CMD_ANALOG, [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        update_view_size(app);

        double scale = ctx.number(0);
        if (!(scale > 0))
            throw ScpiException(SCPI_DATA_OUT_OF_RANGE, "the scale must be positive");

        // Keep the time at the left edge.
        double left = app.view->x_offset() * app.view->scale();
        scale = std::max(std::min(scale, app.view->get_maxscale()), app.view->get_minscale());
        app.view->set_scale_offset(scale, (int64_t)llround(left / scale));
    }, [](CommandContext &ctx){
        ctx.reply_number(ctx.app().view->scale());
    }, "<s/pixel>");

    r.add(":DISPlay:VIEW:SCALe:RANGe", CMD_LOGIC | CMD_ANALOG, NULL, [](CommandContext &ctx){
        view::View *v = ctx.app().view;
        ctx.reply(format_number(v->get_minscale()) + "," + format_number(v->get_maxscale()));
    });

    // Horizontal scroll: the time at the left edge of the view.
    r.add(":DISPlay:VIEW:OFFSet", CMD_NEED_DEVICE, [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        update_view_size(app);

        double scale = app.view->scale();
        app.view->set_scale_offset(scale, (int64_t)llround(ctx.number(0) / scale));
    }, [](CommandContext &ctx){
        view::View *v = ctx.app().view;
        ctx.reply_number(v->x_offset() * v->scale());
    }, "<s>");

    // Zoom out to the whole capture.
    r.add(":DISPlay:VIEW:FIT", CMD_LOGIC | CMD_ANALOG, [](CommandContext &ctx){
        ctx.require(0, 0);
        AppHandles &app = ctx.app();
        update_view_size(app);

        app.view->auto_set_max_scale();
        app.view->set_scale_offset(app.view->get_maxscale(), 0);
    }, NULL);

    r.add(":DISPlay:VIEW:WIDTh", 0, NULL, [](CommandContext &ctx){
        update_view_size(ctx.app());
        ctx.reply_int(ctx.app().view->get_view_width());
    });

    //------------------------------------------------------------ screenshot

    // The File toolbar's screenshot, without the file dialog. The format
    // follows the file's suffix (.png when it has none).
    r.add(":MMEMory:STORe:IMAGe", 0, [](CommandContext &ctx){
        ctx.require(1, 1);
        QString file = resolve_path(ctx, ctx.string(0));
        QString suffix = QFileInfo(file).suffix().toLower();

        if (suffix.isEmpty()){
            suffix = "png";
            file += ".png";
        }
        if (!QImageWriter::supportedImageFormats().contains(suffix.toLatin1()))
            throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "unsupported image format: " + suffix);

        if (!grab_window(ctx.app()).save(file, suffix.toLatin1().data()))
            throw ScpiException(SCPI_MASS_STORAGE_ERROR, "can't write " + file);
    }, NULL, "\"<file>\"");

    r.add(":HCOPy:DATA", 0, NULL, [](CommandContext &ctx){
        ctx.require(0, 1);
        int k = ctx.has(0) ? ctx.choice(0, image_formats) : 0;

        QByteArray data;
        QBuffer buf(&data);
        buf.open(QIODevice::WriteOnly);
        if (!grab_window(ctx.app()).save(&buf, image_formats[k].toLatin1().data()))
            throw ScpiException(SCPI_EXECUTION_ERROR, "can't encode the image");
        ctx.reply_block(data);
    }, "[PNG|JPEG|BMP]");

    //------------------------------------------------------------ application options

    r.add(":SYSTem:OPTion", 0, [](CommandContext &ctx){
        ctx.require(2, 2);
        set_option(ctx, find_option(ctx.string(0)));
    }, [](CommandContext &ctx){
        ctx.require(1, 1);
        reply_option(ctx, find_option(ctx.string(0)));
    }, "\"<name>\",<value> ? \"<name>\"");

    r.add(":SYSTem:OPTion:LIST", 0, NULL, [](CommandContext &ctx){
        QStringList names;
        for (const AppOption &a : app_options())
            names.append(a.name);
        ctx.reply(names.join(","));
    });

    r.add(":SYSTem:OPTion:INFO", 0, NULL, [](CommandContext &ctx){
        ctx.require(1, 1);
        ctx.reply(option_info(find_option(ctx.string(0))));
    }, "\"<name>\"");
}

} // namespace remote
} // namespace pv
