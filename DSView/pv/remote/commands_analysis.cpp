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

// The DSO analysis dialogs of the trigger bar: math, FFT, Lissajous and
// reference waveforms. Each dialog applies all of its fields together; a
// command reads the current values, changes one and applies them the same
// way, so the dialog shows the result the next time it opens.

#include "commands.h"
#include "remotecontroller.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>
#include <limits>
#include <algorithm>
#include <math.h>

#include "../sigsession.h"
#include "../deviceagent.h"
#include "../view/view.h"
#include "../view/dsosignal.h"
#include "../view/mathtrace.h"
#include "../view/spectrumtrace.h"
#include "../view/lissajoustrace.h"
#include "../data/mathstack.h"
#include "../data/spectrumstack.h"
#include "../data/dsosnapshot.h"
#include "../dialogs/lissajousoptions.h"

namespace pv {
namespace remote {

static std::vector<view::DsoSignal*> dso_signals(AppHandles &app)
{
    std::vector<view::DsoSignal*> list;
    for (view::Signal *s : app.session->get_signals()){
        if (s->signal_type() == SR_CHANNEL_DSO)
            list.push_back(static_cast<view::DsoSignal*>(s));
    }
    return list;
}

static view::DsoSignal* dso_by_index(AppHandles &app, int index)
{
    for (view::DsoSignal *s : dso_signals(app)){
        if (s->get_index() == index)
            return s;
    }
    return NULL;
}

//------------------------------------------------------------ math

struct MathConfig
{
    bool    enable;
    int     src1;
    int     src2;
    int     type;
    int     width;
};

static const QStringList math_ops = {
    "ADD", "SUBtract", "MULtiply", "DIVide", "INTegral", "DIFFerential",
    "ABSolute", "SQUare", "SQRT", "LOWPass", "HIGHpass",
};

// The range of the dialog's filter width box.
static const int MathWidthMax = 100000;

// Values set while there is no math trace (there is none until both
// sources are picked, nor after a device or mode change).
static MathConfig pending_math = {false, -1, -1, data::MathStack::MATH_ADD, 10};

// The math dialog's values: from the math trace, or what was set so far,
// switched off.
static MathConfig current_math(AppHandles &app)
{
    MathConfig c;
    view::MathTrace *math = app.session->get_math_trace();

    if (math != NULL){
        c.enable = math->enabled();
        c.src1 = math->src1();
        c.src2 = math->src2();
        c.type = math->get_math_stack()->get_type();
        c.width = math->get_math_stack()->get_filter_width();
    }
    else{
        c = pending_math;
        c.enable = false;
    }
    return c;
}

// MathOptions::Apply() with c.
static void apply_math(AppHandles &app, MathConfig c)
{
    data::MathStack::MathType type = (data::MathStack::MathType)c.type;

    // Unary operators only use the first source.
    if (data::MathStack::is_unary(type) && c.src2 == -1)
        c.src2 = c.src1;

    view::DsoSignal *s1 = dso_by_index(app, c.src1);
    view::DsoSignal *s2 = dso_by_index(app, c.src2);

    if (c.enable && (s1 == NULL || s2 == NULL))
        throw ScpiException(SCPI_SETTINGS_CONFLICT, "pick the sources with :MATH:SOURce1 and :MATH:SOURce2 first");

    pending_math = c;
    if (s1 != NULL && s2 != NULL)
        app.session->math_rebuild(c.enable, s1, s2, type, c.width);
}

//------------------------------------------------------------ FFT

struct FftConfig
{
    bool        enable;
    int         channel;
    uint64_t    length;
    int         interval;
    int         window;
    bool        dc_ignore;
    int         view_mode;
    int         dbv_range;
};

static const QStringList fft_windows = {"RECTangle", "HANN", "HAMMing", "BLACkman", "FLATtop"};
static const QStringList fft_views = {"LINear", "DBV"};

static view::SpectrumTrace* any_spectrum(AppHandles &app)
{
    std::vector<view::SpectrumTrace*> &list = app.session->get_spectrum_traces();
    if (list.empty())
        throw ScpiException(SCPI_SETTINGS_CONFLICT, "no DSO channels");
    return list.front();
}

static uint64_t fft_sample_limit(AppHandles &app)
{
    uint64_t limit = 0;
    if (app.device->get_config_uint64(SR_CONF_MAX_DSO_SAMPLELIMITS, limit))
        limit = limit * 0.5;
    return limit;
}

// The FFT dialog's lengths: those below half the device's DSO sample limit.
static std::vector<uint64_t> fft_lengths(AppHandles &app)
{
    std::vector<uint64_t> list;
    uint64_t limit = fft_sample_limit(app);
    for (uint64_t len : any_spectrum(app)->get_length_support()){
        if (len < limit)
            list.push_back(len);
    }
    return list;
}

static std::vector<int> fft_intervals(AppHandles &app, uint64_t length)
{
    std::vector<int> list;
    const int max_interval = length > 0 ? (int)(fft_sample_limit(app) / length) : 1;
    for (int i = 1; i <= max_interval; i *= 2)
        list.push_back(i);
    return list;
}

// The values last applied. The dialog reads its values back from the
// enabled spectrum; these keep what was set while the FFT is off.
static FftConfig pending_fft;
static bool have_pending_fft = false;

// The FFT dialog's values: from the enabled spectrum, else what was set
// (switched off, and only what the current device allows), else its
// defaults.
static FftConfig current_fft(AppHandles &app)
{
    FftConfig c;
    std::vector<uint64_t> lengths = fft_lengths(app);
    std::vector<view::DsoSignal*> sigs = dso_signals(app);

    c.enable = false;
    c.channel = sigs.empty() ? 0 : sigs.front()->get_index();
    c.length = lengths.empty() ? 0 : lengths.back();
    c.interval = 1;
    c.window = 0;
    c.dc_ignore = true;
    c.view_mode = (int)any_spectrum(app)->get_view_modes_support().size() - 1;
    c.dbv_range = any_spectrum(app)->get_dbv_ranges().front();

    if (have_pending_fft && dso_by_index(app, pending_fft.channel) != NULL){
        uint64_t length = c.length;
        c = pending_fft;
        c.enable = false;
        if (std::find(lengths.begin(), lengths.end(), c.length) == lengths.end())
            c.length = length;
        std::vector<int> intervals = fft_intervals(app, c.length);
        if (std::find(intervals.begin(), intervals.end(), c.interval) == intervals.end())
            c.interval = 1;
    }

    for (view::SpectrumTrace *t : app.session->get_spectrum_traces()){
        if (t->enabled()){
            data::SpectrumStack *stack = t->get_spectrum_stack();
            c.enable = true;
            c.channel = t->get_index();
            c.length = stack->get_sample_num();
            c.interval = stack->get_sample_interval();
            c.window = stack->get_windows_index();
            c.dc_ignore = stack->dc_ignored();
            c.view_mode = t->view_mode();
            c.dbv_range = t->dbv_range();
            break;
        }
    }
    return c;
}

// FftOptions::accept() with c.
static void apply_fft(AppHandles &app, const FftConfig &c)
{
    pending_fft = c;
    have_pending_fft = true;

    for (view::SpectrumTrace *t : app.session->get_spectrum_traces())
    {
        t->set_enable(false);
        if (t->get_index() == c.channel){
            data::SpectrumStack *stack = t->get_spectrum_stack();
            stack->set_dc_ignore(c.dc_ignore);
            stack->set_sample_num(c.length);
            stack->set_sample_interval(c.interval);
            stack->set_windows_index(c.window);
            t->set_view_mode(c.view_mode);
            t->set_dbv_range(c.dbv_range);
            t->set_enable(c.enable);

            if (app.session->is_stopped_status() && t->enabled())
                stack->calc_fft();
        }
    }
    app.session->spectrum_rebuild();
}

static view::SpectrumTrace* enabled_spectrum(AppHandles &app)
{
    for (view::SpectrumTrace *t : app.session->get_spectrum_traces()){
        if (t->enabled())
            return t;
    }
    throw ScpiException(SCPI_SETTINGS_CONFLICT, "the FFT is off");
}

//------------------------------------------------------------ Lissajous

struct LissajousConfig
{
    bool    enable;
    int     x;
    int     y;
    int     percent;
};

// The dialog's slider: from the share that holds WellLen samples up to
// 100 % (just 100 for short captures). It starts at its minimum.
static int lissajous_min_percent(AppHandles &app)
{
    const uint64_t limit = app.session->cur_samplelimits();
    if (limit <= (uint64_t)dialogs::LissajousOptions::WellLen)
        return 100;
    return (int)ceil(dialogs::LissajousOptions::WellLen * 100.0 / limit);
}

static LissajousConfig current_lissajous(AppHandles &app)
{
    LissajousConfig c;
    view::LissajousTrace *t = app.session->get_lissajous_trace();
    if (t != NULL){
        c.enable = t->enabled();
        c.x = t->xIndex();
        c.y = t->yIndex();
        c.percent = t->percent();
    }
    else{
        c.enable = false;
        c.x = -1;
        c.y = -1;
        c.percent = lissajous_min_percent(app);
    }
    return c;
}

// LissajousOptions::accept() with c.
static void apply_lissajous(AppHandles &app, const LissajousConfig &c)
{
    bool enable = c.x != -1 && c.y != -1 && c.enable;
    if (c.enable && !enable)
        throw ScpiException(SCPI_SETTINGS_CONFLICT, "pick the sources with :LISSajous:XSOurce and :YSOurce first");

    app.session->lissajous_rebuild(enable, c.x, c.y, c.percent);

    for (view::DsoSignal *s : dso_signals(app))
        s->set_show(!enable);

    view::MathTrace *math = app.session->get_math_trace();
    if (math != NULL && math->enabled())
        math->set_show(!enable);
}

static int dso_channel_param(CommandContext &ctx, int param)
{
    return find_dso_signal(ctx.app(), ctx.channel(param))->get_index();
}

static QByteArray doubles_le(const std::vector<double> &values)
{
    QByteArray out;
    out.resize((int)(values.size() * sizeof(double)));
    char *p = out.data();
    for (double v : values){
        qToLittleEndian(v, p);
        p += sizeof(double);
    }
    return out;
}

void register_analysis_commands(CommandRegistry &r)
{
    const int dso = CMD_DSO;

    //------------------------------------------------------------ math

    r.add(":MATH:ENABle", dso, [](CommandContext &ctx){
        ctx.require(1, 1);
        MathConfig c = current_math(ctx.app());
        c.enable = ctx.boolean(0);
        apply_math(ctx.app(), c);
    }, [](CommandContext &ctx){
        ctx.reply_bool(current_math(ctx.app()).enable);
    }, "ON|OFF");

    r.add(":MATH:OPERation", dso, [](CommandContext &ctx){
        ctx.require(1, 1);
        MathConfig c = current_math(ctx.app());
        c.type = ctx.choice(0, math_ops);
        apply_math(ctx.app(), c);
    }, [](CommandContext &ctx){
        ctx.reply(short_form(math_ops.value(current_math(ctx.app()).type, "ADD")));
    }, "ADD|SUBtract|MULtiply|DIVide|INTegral|DIFFerential|ABSolute|SQUare|SQRT|LOWPass|HIGHpass");

    for (int k = 0; k < 2; k++)
    {
        r.add(k == 0 ? ":MATH:SOURce1" : ":MATH:SOURce2", dso, [k](CommandContext &ctx){
            ctx.require(1, 1);
            MathConfig c = current_math(ctx.app());
            (k == 0 ? c.src1 : c.src2) = dso_channel_param(ctx, 0);
            apply_math(ctx.app(), c);
        }, [k](CommandContext &ctx){
            MathConfig c = current_math(ctx.app());
            int src = k == 0 ? c.src1 : c.src2;
            ctx.reply(src < 0 ? QString("NONE") : QString("CHAN%1").arg(src));
        }, "CHAN<n>");
    }

    // The moving-average window of the low and high pass filters.
    r.add(":MATH:WIDTh", dso, [](CommandContext &ctx){
        ctx.require(1, 1);
        MathConfig c = current_math(ctx.app());
        c.width = (int)ctx.integer(0, 1, MathWidthMax);
        apply_math(ctx.app(), c);
    }, [](CommandContext &ctx){
        ctx.reply_int(current_math(ctx.app()).width);
    }, "<1..100000>");

    //------------------------------------------------------------ FFT

    r.add(":FFT:ENABle", dso, [](CommandContext &ctx){
        ctx.require(1, 1);
        FftConfig c = current_fft(ctx.app());
        c.enable = ctx.boolean(0);
        apply_fft(ctx.app(), c);
    }, [](CommandContext &ctx){
        ctx.reply_bool(current_fft(ctx.app()).enable);
    }, "ON|OFF");

    r.add(":FFT:SOURce", dso, [](CommandContext &ctx){
        ctx.require(1, 1);
        FftConfig c = current_fft(ctx.app());
        c.channel = dso_channel_param(ctx, 0);
        apply_fft(ctx.app(), c);
    }, [](CommandContext &ctx){
        ctx.reply(QString("CHAN%1").arg(current_fft(ctx.app()).channel));
    }, "CHAN<n>");

    r.add(":FFT:LENGth", dso, [](CommandContext &ctx){
        ctx.require(1, 1);
        FftConfig c = current_fft(ctx.app());
        uint64_t len = (uint64_t)ctx.integer(0, 1, std::numeric_limits<qint64>::max());
        std::vector<uint64_t> list = fft_lengths(ctx.app());
        if (std::find(list.begin(), list.end(), len) == list.end())
            throw ScpiException(SCPI_DATA_OUT_OF_RANGE, "see :FFT:LENGth:LIST?");
        c.length = len;
        // The dialog rebuilds the interval list for the new length.
        std::vector<int> intervals = fft_intervals(ctx.app(), len);
        if (std::find(intervals.begin(), intervals.end(), c.interval) == intervals.end())
            c.interval = 1;
        apply_fft(ctx.app(), c);
    }, [](CommandContext &ctx){
        ctx.reply_int((qint64)current_fft(ctx.app()).length);
    }, "<samples>");

    r.add(":FFT:LENGth:LIST", dso, NULL, [](CommandContext &ctx){
        QStringList list;
        for (uint64_t v : fft_lengths(ctx.app()))
            list.append(format_int((qint64)v));
        ctx.reply(list.join(","));
    });

    r.add(":FFT:INTerval", dso, [](CommandContext &ctx){
        ctx.require(1, 1);
        FftConfig c = current_fft(ctx.app());
        int v = (int)ctx.integer(0, 1, std::numeric_limits<int>::max());
        std::vector<int> list = fft_intervals(ctx.app(), c.length);
        if (std::find(list.begin(), list.end(), v) == list.end())
            throw ScpiException(SCPI_DATA_OUT_OF_RANGE, "see :FFT:INTerval:LIST?");
        c.interval = v;
        apply_fft(ctx.app(), c);
    }, [](CommandContext &ctx){
        ctx.reply_int(current_fft(ctx.app()).interval);
    }, "<samples>");

    r.add(":FFT:INTerval:LIST", dso, NULL, [](CommandContext &ctx){
        QStringList list;
        for (int v : fft_intervals(ctx.app(), current_fft(ctx.app()).length))
            list.append(format_int(v));
        ctx.reply(list.join(","));
    });

    r.add(":FFT:WINDow", dso, [](CommandContext &ctx){
        ctx.require(1, 1);
        FftConfig c = current_fft(ctx.app());
        c.window = ctx.choice(0, fft_windows);
        apply_fft(ctx.app(), c);
    }, [](CommandContext &ctx){
        ctx.reply(short_form(fft_windows.value(current_fft(ctx.app()).window, "RECTangle")));
    }, "RECTangle|HANN|HAMMing|BLACkman|FLATtop");

    r.add(":FFT:DCIGnore", dso, [](CommandContext &ctx){
        ctx.require(1, 1);
        FftConfig c = current_fft(ctx.app());
        c.dc_ignore = ctx.boolean(0);
        apply_fft(ctx.app(), c);
    }, [](CommandContext &ctx){
        ctx.reply_bool(current_fft(ctx.app()).dc_ignore);
    }, "ON|OFF");

    r.add(":FFT:VIEW", dso, [](CommandContext &ctx){
        ctx.require(1, 1);
        FftConfig c = current_fft(ctx.app());
        c.view_mode = ctx.choice(0, fft_views);
        apply_fft(ctx.app(), c);
    }, [](CommandContext &ctx){
        ctx.reply(short_form(fft_views.value(current_fft(ctx.app()).view_mode, "DBV")));
    }, "LINear|DBV");

    // The dBV range of the plot.
    r.add(":FFT:RANGe", dso, [](CommandContext &ctx){
        ctx.require(1, 1);
        FftConfig c = current_fft(ctx.app());
        int v = (int)ctx.integer(0, 0, std::numeric_limits<int>::max());
        std::vector<int> list = any_spectrum(ctx.app())->get_dbv_ranges();
        if (std::find(list.begin(), list.end(), v) == list.end())
            throw ScpiException(SCPI_DATA_OUT_OF_RANGE, "see :FFT:RANGe:LIST?");
        c.dbv_range = v;
        apply_fft(ctx.app(), c);
    }, [](CommandContext &ctx){
        ctx.reply_int(current_fft(ctx.app()).dbv_range);
    }, "<dBV>");

    r.add(":FFT:RANGe:LIST", dso, NULL, [](CommandContext &ctx){
        QStringList list;
        for (int v : any_spectrum(ctx.app())->get_dbv_ranges())
            list.append(format_int(v));
        ctx.reply(list.join(","));
    });

    // The spectrum's frequency axis: bin k is at k * bin_hz.
    r.add(":FFT:PREamble", dso, NULL, [](CommandContext &ctx){
        view::SpectrumTrace *t = enabled_spectrum(ctx.app());
        data::SpectrumStack *stack = t->get_spectrum_stack();
        view::DsoSignal *source = dso_by_index(ctx.app(), t->get_index());
        double samplerate = source != NULL ? source->data()->samplerate() : 0;
        QJsonObject o;
        o["channel"] = t->get_index();
        o["length"] = (double)stack->get_sample_num();
        o["interval"] = stack->get_sample_interval();
        o["bins"] = (double)(stack->get_sample_num() / 2 + 1);
        o["bin_hz"] = (samplerate > 0) ? samplerate / stack->get_sample_interval() / stack->get_sample_num() : 0.0;
        o["format"] = "float64 little endian, linear RMS magnitude";
        ctx.reply(QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
    });

    r.add(":FFT:DATA", dso, NULL, [](CommandContext &ctx){
        std::vector<double> spectrum = enabled_spectrum(ctx.app())->get_spectrum_stack()->get_fft_spectrum();
        if (spectrum.empty())
            throw ScpiException(SCPI_DATA_CORRUPT_OR_STALE, "no spectrum yet");
        ctx.reply_block(doubles_le(spectrum));
    });

    //------------------------------------------------------------ Lissajous

    r.add(":LISSajous:ENABle", dso, [](CommandContext &ctx){
        ctx.require(1, 1);
        LissajousConfig c = current_lissajous(ctx.app());
        c.enable = ctx.boolean(0);
        apply_lissajous(ctx.app(), c);
    }, [](CommandContext &ctx){
        ctx.reply_bool(current_lissajous(ctx.app()).enable);
    }, "ON|OFF");

    for (int k = 0; k < 2; k++)
    {
        r.add(k == 0 ? ":LISSajous:XSOurce" : ":LISSajous:YSOurce", dso, [k](CommandContext &ctx){
            ctx.require(1, 1);
            LissajousConfig c = current_lissajous(ctx.app());
            (k == 0 ? c.x : c.y) = dso_channel_param(ctx, 0);
            apply_lissajous(ctx.app(), c);
        }, [k](CommandContext &ctx){
            LissajousConfig c = current_lissajous(ctx.app());
            int v = k == 0 ? c.x : c.y;
            ctx.reply(v < 0 ? QString("NONE") : QString("CHAN%1").arg(v));
        }, "CHAN<n>");
    }

    r.add(":LISSajous:PERCent", dso, [](CommandContext &ctx){
        ctx.require(1, 1);
        LissajousConfig c = current_lissajous(ctx.app());
        c.percent = (int)ctx.integer(0, lissajous_min_percent(ctx.app()), 100);
        apply_lissajous(ctx.app(), c);
    }, [](CommandContext &ctx){
        ctx.reply_int(current_lissajous(ctx.app()).percent);
    }, "<percent>");

    //------------------------------------------------------------ reference

    // The reference dialog's Save and Clear buttons.
    r.add(":REFerence:SAVE", dso, [](CommandContext &ctx){
        ctx.require(1, 1);
        view::DsoSignal *s = find_dso_signal(ctx.app(), ctx.channel(0));
        if (s->data() == NULL || s->data()->empty())
            throw ScpiException(SCPI_DATA_CORRUPT_OR_STALE, "no captured data");
        size_t before = ctx.app().session->get_ref_waves().size();
        ctx.app().session->add_ref_wave(s);
        if (ctx.app().session->get_ref_waves().size() == before)
            throw ScpiException(SCPI_EXECUTION_ERROR, "the waveform could not be saved");
    }, NULL, "CHAN<n>");

    r.add(":REFerence:CLEar", dso, [](CommandContext &ctx){
        ctx.require(0, 0);
        ctx.app().session->clear_ref_waves();
    }, NULL);

    r.add(":REFerence:COUNt", dso, NULL, [](CommandContext &ctx){
        ctx.reply_int((qint64)ctx.app().session->get_ref_waves().size());
    });

    // A reference waveform: its source, scaling and 8-bit codes (as :DATA?
    // RAW for a DSO channel: mV = (hw_offset - code) * mv_per_code).
    r.add(":REFerence#:PREamble", dso, NULL, [](CommandContext &ctx){
        std::vector<SigSession::RefWave> &waves = ctx.app().session->get_ref_waves();
        int k = ctx.suffix();
        if (k < 1 || k > (int)waves.size())
            throw ScpiException(SCPI_HEADER_SUFFIX_OUT_OF_RANGE, "see :REFerence:COUNt?");
        const SigSession::RefWave &w = waves[k - 1];
        QJsonObject o;
        o["name"] = w.name;
        o["source"] = w.index;
        o["samples"] = (double)w.samples.size();
        o["samplerate"] = w.samplerate;
        o["hw_offset"] = w.hw_offset;
        o["mv_per_code"] = w.mv_per_code;
        ctx.reply(QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
    });

    r.add(":REFerence#:DATA", dso, NULL, [](CommandContext &ctx){
        std::vector<SigSession::RefWave> &waves = ctx.app().session->get_ref_waves();
        int k = ctx.suffix();
        if (k < 1 || k > (int)waves.size())
            throw ScpiException(SCPI_HEADER_SUFFIX_OUT_OF_RANGE, "see :REFerence:COUNt?");
        const std::vector<uint8_t> &s = waves[k - 1].samples;
        ctx.reply_block(QByteArray((const char*)s.data(), (int)s.size()));
    });
}

} // namespace remote
} // namespace pv
