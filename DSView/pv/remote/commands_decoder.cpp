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

// Protocol decoders: the protocol dock (add, delete, format), the decoder
// options dialog (channels, options, range, shown rows) and the protocol
// list (rows, export).
//
// Decoders are numbered from 0 in the dock's order. A stacked decoder is
// a chain of layers, layer 0 being the one that reads the logic channels;
// commands without :LAYer<k> act on layer 0. Changes are staged as in the
// dialog: :DECoder<n>:APPLy is its OK, and a capture applies them too.

#include "commands.h"
#include "remotecontroller.h"

#include <limits>
#include <memory>
#include <QBuffer>
#include <QFileInfo>
#include <QTextStream>
#include <libsigrokdecode.h>

#include "../sigsession.h"
#include "../dock/protocoldock.h"
#include "../view/view.h"
#include "../view/cursor.h"
#include "../view/decodetrace.h"
#include "../data/decoderstack.h"
#include "../data/decode/decoder.h"
#include "../data/decode/row.h"
#include "../data/decode/annotationtable.h"
#include "../utility/encoding.h"

namespace pv {
namespace remote {

using data::decode::Decoder;
using data::decode::Row;

// The decoder a header suffix names: its position in the protocol dock.
static int decoder_index(CommandContext &ctx)
{
    int index = ctx.suffix(0);
    if (index < 0 || index >= ctx.app().protocol_dock->protocol_count())
        throw ScpiException(SCPI_HEADER_SUFFIX_OUT_OF_RANGE,
                            QString("no decoder %1; see :DECoder:COUNt?").arg(index));
    return index;
}

static view::DecodeTrace* decoder_trace(CommandContext &ctx)
{
    view::DecodeTrace *trace = ctx.app().session->get_decoder_trace(decoder_index(ctx));
    if (trace == NULL)
        throw ScpiException(SCPI_EXECUTION_ERROR, "decoder not found");
    return trace;
}

static Decoder* decoder_layer(CommandContext &ctx)
{
    view::DecodeTrace *trace = decoder_trace(ctx);
    int layer = ctx.suffix_count() > 1 ? ctx.suffix(1) : 0;
    std::list<Decoder*> &stack = trace->decoder()->stack();

    if (layer < 0 || layer >= (int)stack.size())
        throw ScpiException(SCPI_HEADER_SUFFIX_OUT_OF_RANGE,
                            QString("no layer %1; see :DECoder<n>:LAYer:COUNt?").arg(layer));

    auto it = stack.begin();
    std::advance(it, layer);
    return *it;
}

static std::vector<const srd_channel*> decoder_pins(Decoder *dec, bool optional_too)
{
    std::vector<const srd_channel*> pins;
    for (const GSList *l = dec->decoder()->channels; l; l = l->next)
        pins.push_back((const srd_channel*)l->data);
    if (optional_too){
        for (const GSList *l = dec->decoder()->opt_channels; l; l = l->next)
            pins.push_back((const srd_channel*)l->data);
    }
    return pins;
}

static const srd_channel* find_pin(CommandContext &ctx, Decoder *dec, int param)
{
    QString id = ctx.string(param);
    for (const srd_channel *pin : decoder_pins(dec, true)){
        if (id.compare(QString::fromUtf8(pin->id), Qt::CaseInsensitive) == 0)
            return pin;
    }
    throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, id + " is not a channel of this decoder");
}

static const srd_decoder_option* find_option(CommandContext &ctx, Decoder *dec, int param)
{
    QString id = ctx.string(param);
    for (const GSList *l = dec->decoder()->options; l; l = l->next){
        const srd_decoder_option *opt = (const srd_decoder_option*)l->data;
        if (id.compare(QString::fromUtf8(opt->id), Qt::CaseInsensitive) == 0)
            return opt;
    }
    throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, id + " is not an option of this decoder");
}

static void reply_value(CommandContext &ctx, GVariant *v)
{
    if (g_variant_is_of_type(v, G_VARIANT_TYPE_STRING))
        ctx.reply_string(gvariant_text(v));
    else
        ctx.reply(gvariant_text(v));
}

// The decoder option dialog's value for opt: an entry of its list, or a
// number or text of the option's type. The result is owned (not floating).
static GVariant* option_value(CommandContext &ctx, const srd_decoder_option *opt, int param)
{
    if (opt->values != NULL)
    {
        const ScpiParam &p = ctx.param(param);
        for (const GSList *l = opt->values; l; l = l->next){
            GVariant *v = (GVariant*)l->data;
            bool match;
            if (g_variant_is_of_type(v, G_VARIANT_TYPE_STRING))
                match = ctx.string(param).compare(gvariant_text(v), Qt::CaseInsensitive) == 0;
            else if (p.kind == ScpiParam::Numeric)
                match = g_variant_is_of_type(v, G_VARIANT_TYPE_INT64)
                            ? (double)g_variant_get_int64(v) == ctx.number(param)
                            : g_variant_get_double(v) == ctx.number(param);
            else
                match = ctx.string(param) == gvariant_text(v);
            if (match)
                return g_variant_ref(v);
        }
        throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "see :DECoder<n>:OPTion:VALues?");
    }

    GVariant *v;
    if (g_variant_is_of_type(opt->def, G_VARIANT_TYPE_INT64))
        v = g_variant_new_int64(ctx.integer(param, std::numeric_limits<qint64>::min(), std::numeric_limits<qint64>::max()));
    else if (g_variant_is_of_type(opt->def, G_VARIANT_TYPE_DOUBLE))
        v = g_variant_new_double(ctx.number(param));
    else if (g_variant_is_of_type(opt->def, G_VARIANT_TYPE_STRING))
        v = g_variant_new_string(ctx.string(param).toUtf8().data());
    else
        throw ScpiException(SCPI_EXECUTION_ERROR, "unsupported option type");
    return g_variant_ref_sink(v);
}

static std::vector<Row> stack_rows(data::DecoderStack *stack)
{
    std::vector<Row> rows;
    std::map<const Row, bool> map = stack->get_rows_gshow();
    for (auto &kv : map)
        rows.push_back(kv.first);
    return rows;
}

static Row stack_row(CommandContext &ctx, data::DecoderStack *stack, int suffix_index)
{
    std::vector<Row> rows = stack_rows(stack);
    int r = ctx.suffix(suffix_index);
    if (r < 0 || r >= (int)rows.size())
        throw ScpiException(SCPI_HEADER_SUFFIX_OUT_OF_RANGE,
                            QString("no row %1; see :DECoder<n>:ROW:LIST?").arg(r));
    return rows[r];
}

// The rows of the protocol list to export, picked on the GUI thread:
// indexes into stack_rows(), or empty for the rows the protocol list shows.
struct TableRows
{
    std::vector<Row> rows;
    std::vector<data::decode::AnnotationTableRow> table;    // points into rows
};

static std::shared_ptr<TableRows> pick_rows(data::DecoderStack *stack, const QList<int> &select)
{
    auto picked = std::make_shared<TableRows>();
    std::vector<Row> all = stack_rows(stack);
    std::map<const Row, bool> lshow = stack->get_rows_lshow();

    for (size_t i = 0; i < all.size(); i++){
        if (select.isEmpty() ? lshow[all[i]] : select.contains((int)i))
            picked->rows.push_back(all[i]);
    }
    for (const Row &row : picked->rows){
        data::decode::AnnotationTableRow r;
        r.title = row.title();
        r.row = &row;
        picked->table.push_back(r);
    }
    return picked;
}

// The protocol list's table; runs on a worker thread.
static QByteArray annotation_table(data::DecoderStack *stack, const TableRows &rows)
{
    QBuffer buf;
    buf.open(QIODevice::WriteOnly);
    QTextStream out(&buf);
    encoding::set_utf8(out);
    data::decode::write_annotation_table(stack, rows.table, ",", 0, std::numeric_limits<uint64_t>::max(),
                                         out, std::function<void(int)>(), NULL);
    out.flush();
    return buf.data();
}

// A decoder whose annotations can be read: none of them is decoding.
static data::DecoderStack* decoded_stack(CommandContext &ctx)
{
    data::DecoderStack *stack = decoder_trace(ctx)->decoder();
    if (ctx.app().session->is_decoding())
        throw ScpiException(SCPI_EXECUTION_ERROR, "decoding; wait with *OPC?");
    return stack;
}

static int cursor_number(view::View *view, uint64_t key)
{
    if (key == 0)
        return 0;
    int index = view->get_cursor_index_by_key(key);
    return index < 0 ? 0 : index + 1;
}

void register_decoder_commands(CommandRegistry &r)
{
    const int edit = CMD_LOGIC | CMD_STOPPED;

    r.add(":DECoder:CATalog", 0, NULL, [](CommandContext &ctx){
        QStringList list;
        for (const QString &id : ctx.app().protocol_dock->protocol_catalog())
            list.append(quote_string(id));
        ctx.reply(list.join(","));
    });

    // The add button of the protocol dock, for a decoder id.
    r.add(":DECoder:ADD", edit, [](CommandContext &ctx){
        ctx.require(1, 1);
        dock::ProtocolDock *dock = ctx.app().protocol_dock;
        QString id = ctx.string(0);
        if (!dock->protocol_catalog().contains(id))
            throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "no decoder " + id + "; see :DECoder:CATalog?");

        QString error;
        if (!dock->add_protocol(id, error))
            throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, error);

        // The whole capture, as the options dialog starts out.
        view::DecodeTrace *trace = ctx.app().session->get_decoder_trace(dock->protocol_count() - 1);
        if (trace != NULL)
            trace->set_decode_cursors(0, 0);
    }, NULL, "\"<decoder id>\"");

    r.add(":DECoder:COUNt", 0, NULL, [](CommandContext &ctx){
        ctx.reply_int(ctx.app().protocol_dock->protocol_count());
    });

    r.add(":DECoder:LIST", 0, NULL, [](CommandContext &ctx){
        QStringList list;
        dock::ProtocolDock *dock = ctx.app().protocol_dock;
        for (int i = 0; i < dock->protocol_count(); i++)
            list.append(quote_string(dock->protocol_id(i)));
        ctx.reply(list.join(","));
    });

    r.add(":DECoder:CLEar", edit, [](CommandContext &ctx){
        ctx.require(0, 0);
        ctx.app().protocol_dock->del_all_protocol();
    }, NULL);

    r.add(":DECoder#:DELete", edit, [](CommandContext &ctx){
        ctx.require(0, 0);
        ctx.app().protocol_dock->remove_protocol(decoder_index(ctx));
    }, NULL);

    r.add(":DECoder#:LAYer:COUNt", 0, NULL, [](CommandContext &ctx){
        ctx.reply_int((qint64)decoder_trace(ctx)->decoder()->stack().size());
    });

    r.add(":DECoder#[:LAYer#]:ID", 0, NULL, [](CommandContext &ctx){
        ctx.reply_string(QString::fromUtf8(decoder_layer(ctx)->decoder()->id));
    });

    //------------------------------------------------------------ channels

    r.add(":DECoder#[:LAYer#]:CHANnel:LIST", 0, NULL, [](CommandContext &ctx){
        QStringList list;
        for (const srd_channel *pin : decoder_pins(decoder_layer(ctx), true))
            list.append(quote_string(QString::fromUtf8(pin->id)));
        ctx.reply(list.join(","));
    });

    r.add(":DECoder#[:LAYer#]:CHANnel:REQuired", 0, NULL, [](CommandContext &ctx){
        QStringList list;
        for (const srd_channel *pin : decoder_pins(decoder_layer(ctx), false))
            list.append(quote_string(QString::fromUtf8(pin->id)));
        ctx.reply(list.join(","));
    });

    // The channel selectors of the options dialog. -1 unassigns.
    r.add(":DECoder#[:LAYer#]:CHANnel", edit, [](CommandContext &ctx){
        ctx.require(2, 2);
        view::DecodeTrace *trace = decoder_trace(ctx);
        Decoder *dec = decoder_layer(ctx);
        const srd_channel *pin = find_pin(ctx, dec, 0);
        int ch = (ctx.param(1).kind == ScpiParam::Numeric && ctx.number(1) == -1) ? -1 : ctx.channel(1);

        std::map<const srd_channel*, int> probes = dec->staged_probes();
        if (ch < 0){
            probes.erase(pin);
        }
        else{
            // The dialog offers the enabled logic channels.
            find_logic_signal(ctx.app(), ch);
            probes[pin] = ch;
        }
        dec->set_probes(probes);

        std::list<int> index_list;
        for (auto &kv : probes)
            index_list.push_back(kv.second);
        if (!index_list.empty())
            trace->set_index_list(index_list);
    }, [](CommandContext &ctx){
        ctx.require(1, 1);
        Decoder *dec = decoder_layer(ctx);
        const srd_channel *pin = find_pin(ctx, dec, 0);
        auto probes = dec->staged_probes();
        auto it = probes.find(pin);
        ctx.reply_int(it == probes.end() ? -1 : it->second);
    }, "\"<pin>\",<channel|-1> ? \"<pin>\"");

    //------------------------------------------------------------ options

    r.add(":DECoder#[:LAYer#]:OPTion:LIST", 0, NULL, [](CommandContext &ctx){
        QStringList list;
        for (const GSList *l = decoder_layer(ctx)->decoder()->options; l; l = l->next)
            list.append(quote_string(QString::fromUtf8(((const srd_decoder_option*)l->data)->id)));
        ctx.reply(list.join(","));
    });

    // The allowed values of an option, or its type (INT, FLOAT, STRING)
    // when any value of that type is accepted.
    r.add(":DECoder#[:LAYer#]:OPTion:VALues", 0, NULL, [](CommandContext &ctx){
        ctx.require(1, 1);
        const srd_decoder_option *opt = find_option(ctx, decoder_layer(ctx), 0);
        if (opt->values == NULL){
            if (g_variant_is_of_type(opt->def, G_VARIANT_TYPE_INT64))
                ctx.reply("INT");
            else if (g_variant_is_of_type(opt->def, G_VARIANT_TYPE_DOUBLE))
                ctx.reply("FLOAT");
            else
                ctx.reply("STRING");
            return;
        }
        QStringList list;
        for (const GSList *l = opt->values; l; l = l->next){
            GVariant *v = (GVariant*)l->data;
            list.append(g_variant_is_of_type(v, G_VARIANT_TYPE_STRING) ? quote_string(gvariant_text(v)) : gvariant_text(v));
        }
        ctx.reply(list.join(","));
    }, "\"<option>\"");

    r.add(":DECoder#[:LAYer#]:OPTion", edit, [](CommandContext &ctx){
        ctx.require(2, 2);
        Decoder *dec = decoder_layer(ctx);
        const srd_decoder_option *opt = find_option(ctx, dec, 0);
        GVariant *v = option_value(ctx, opt, 1);
        dec->set_option(opt->id, v);
        g_variant_unref(v);
    }, [](CommandContext &ctx){
        ctx.require(1, 1);
        Decoder *dec = decoder_layer(ctx);
        const srd_decoder_option *opt = find_option(ctx, dec, 0);
        auto options = dec->staged_options();
        auto it = options.find(opt->id);
        reply_value(ctx, (it != options.end() && it->second != NULL) ? it->second : opt->def);
    }, "\"<option>\",<value> ? \"<option>\"");

    //------------------------------------------------------------ range

    // The start and end cursor choice of the options dialog: cursor
    // numbers as in the GUI (1 = Cursor1), 0 for the start or end of data.
    r.add(":DECoder#:RANGe", edit, [](CommandContext &ctx){
        ctx.require(2, 2);
        view::View *view = ctx.app().view;
        view::DecodeTrace *trace = decoder_trace(ctx);
        int count = (int)view->get_cursorList().size();
        int c1 = (int)ctx.integer(0, 0, count);
        int c2 = (int)ctx.integer(1, 0, count);
        if (c1 > 0 && c1 == c2)
            throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "start and end cursor are the same");

        uint64_t k1 = c1 > 0 ? view->get_cursor_by_index(c1 - 1)->get_key() : 0;
        uint64_t k2 = c2 > 0 ? view->get_cursor_by_index(c2 - 1)->get_key() : 0;
        trace->set_decode_cursors(k1, k2);
    }, [](CommandContext &ctx){
        view::View *view = ctx.app().view;
        view::DecodeTrace *trace = decoder_trace(ctx);
        ctx.reply(QString("%1,%2").arg(cursor_number(view, trace->decode_cursor1()))
                                  .arg(cursor_number(view, trace->decode_cursor2())));
    }, "<start cursor>,<end cursor>");

    // The options dialog's OK: applies what was set and decodes again.
    // *OPC waits for the decode.
    r.add(":DECoder#:APPLy", edit, [](CommandContext &ctx){
        ctx.require(0, 0);
        view::DecodeTrace *trace = decoder_trace(ctx);

        // The dialog works out the range again whenever it opens, so it
        // fits the current data.
        trace->set_decode_cursors(trace->decode_cursor1(), trace->decode_cursor2());

        QString error;
        if (!trace->commit_settings(error))
            throw ScpiException(SCPI_SETTINGS_CONFLICT, error);

        // The dialog decodes again only when something changed; APPLy
        // always does, and the stack skips the work unless flagged.
        trace->decoder()->set_options_changed(true);

        if (ctx.app().session->redecode(ctx.suffix())){
            ctx.controller()->begin_operation(ctx.connection(), "decode");
            ctx.controller()->end_after_decoding("decode");
        }
    }, NULL);

    //------------------------------------------------------------ display

    // The eye buttons of the options dialog: a whole layer, or one row.
    r.add(":DECoder#[:LAYer#]:SHOW", CMD_LOGIC, [](CommandContext &ctx){
        ctx.require(1, 1);
        decoder_layer(ctx)->show(ctx.boolean(0));
        ctx.app().view->signals_changed(NULL);
    }, [](CommandContext &ctx){
        ctx.reply_bool(decoder_layer(ctx)->shown());
    }, "ON|OFF");

    r.add(":DECoder#:ROW:LIST", 0, NULL, [](CommandContext &ctx){
        QStringList list;
        for (const Row &row : stack_rows(decoder_trace(ctx)->decoder()))
            list.append(quote_string(row.title()));
        ctx.reply(list.join(","));
    });

    r.add(":DECoder#:ROW#:SHOW", CMD_LOGIC, [](CommandContext &ctx){
        ctx.require(1, 1);
        data::DecoderStack *stack = decoder_trace(ctx)->decoder();
        stack->set_rows_gshow(stack_row(ctx, stack, 1), ctx.boolean(0));
        ctx.app().view->signals_changed(NULL);
    }, [](CommandContext &ctx){
        data::DecoderStack *stack = decoder_trace(ctx)->decoder();
        ctx.reply_bool(stack->get_rows_gshow()[stack_row(ctx, stack, 1)]);
    }, "ON|OFF");

    // Rows shown in the protocol list viewer (and so exported).
    r.add(":DECoder#:LIST:ROW#:SHOW", CMD_LOGIC, [](CommandContext &ctx){
        ctx.require(1, 1);
        data::DecoderStack *stack = decoder_trace(ctx)->decoder();
        stack->set_rows_lshow(stack_row(ctx, stack, 1), ctx.boolean(0));
        ctx.app().protocol_dock->update_model();
    }, [](CommandContext &ctx){
        data::DecoderStack *stack = decoder_trace(ctx)->decoder();
        ctx.reply_bool(stack->get_rows_lshow()[stack_row(ctx, stack, 1)]);
    }, "ON|OFF");

    r.add(":DECoder#:LABel", CMD_LOGIC, [](CommandContext &ctx){
        ctx.require(1, 1);
        ctx.app().session->set_decoder_row_label(decoder_index(ctx), ctx.string(0));
        ctx.app().view->signals_changed(NULL);
    }, [](CommandContext &ctx){
        ctx.reply_string(decoder_trace(ctx)->get_name());
    }, "\"<label>\"");

    // Position in the view's list of channels and decoders, as
    // :CHANnel<n>:ORDer.
    r.add(":DECoder#:ORDer", CMD_LOGIC, [](CommandContext &ctx){
        ctx.require(1, 1);
        AppHandles &app = ctx.app();
        view::DecodeTrace *trace = decoder_trace(ctx);
        int count = (int)ordered_traces(app).size();
        move_trace(app, trace, (int)ctx.integer(0, 0, count - 1));
    }, [](CommandContext &ctx){
        ctx.reply_int(trace_position(ctx.app(), decoder_trace(ctx)));
    }, "<position>");

    r.add(":DECoder#:COLor", CMD_LOGIC, [](CommandContext &ctx){
        ctx.require(1, 1);
        QColor c(ctx.string(0));
        if (!c.isValid())
            throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "\"#RRGGBB\" expected");
        ctx.app().session->set_decoder_base_colour(decoder_index(ctx), c);
        ctx.app().view->signals_changed(NULL);
    }, [](CommandContext &ctx){
        ctx.reply_string(decoder_trace(ctx)->get_colour().name().toUpper());
    }, "\"#RRGGBB\"");

    // The data format combo box of the protocol dock entry.
    r.add(":DECoder#:FORMat", CMD_LOGIC, [](CommandContext &ctx){
        ctx.require(1, 1);
        int index = decoder_index(ctx);
        dock::ProtocolDock *dock = ctx.app().protocol_dock;
        QStringList allowed = dock->protocol_formats(index);
        QString fmt = ctx.string(0).toLower();
        if (!allowed.contains(fmt))
            throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "one of " + allowed.join(" "));
        dock->set_protocol_format(index, fmt);
    }, [](CommandContext &ctx){
        ctx.reply(ctx.app().protocol_dock->protocol_format(decoder_index(ctx)).toUpper());
    }, "HEX|DEC|OCT|BIN|ASCII");

    //------------------------------------------------------------ results

    // RUN or IDLE, progress in percent, number of annotations.
    r.add(":DECoder#:STATus", 0, NULL, [](CommandContext &ctx){
        data::DecoderStack *stack = decoder_trace(ctx)->decoder();
        ctx.reply(QString("%1,%2,%3").arg(stack->IsRunning() ? "RUN" : "IDLE")
                                    .arg(stack->get_progress())
                                    .arg((qulonglong)stack->get_result_count()));
    });

    // The protocol list as CSV ("Id,Time[ns],<rows>"), as Export in the
    // protocol list does. Optional parameters pick rows by their position in
    // :DECoder<n>:ROW:LIST?; without them, the rows the protocol list shows.
    r.add(":DECoder#:DATA", CMD_LOGIC | CMD_QUERY_STOPPED, NULL, [](CommandContext &ctx){
        data::DecoderStack *stack = decoded_stack(ctx);

        QList<int> select;
        for (int i = 0; i < ctx.count(); i++)
            select.append((int)ctx.integer(i, 0, (qint64)stack_rows(stack).size() - 1));
        std::shared_ptr<TableRows> rows = pick_rows(stack, select);

        RemoteController *ctl = ctx.controller();
        std::shared_ptr<DeferredReply> reply = ctx.defer();
        int op = ctl->begin_operation(ctx.connection(), "data");
        auto result = std::make_shared<QByteArray>();

        ctl->run_job([stack, rows, result](){
            *result = annotation_table(stack, *rows);
        }, [ctl, reply, op, result](){
            if ((quint64)result->size() > ctl->max_block_bytes())
                reply->fail(SCPI_TOO_MUCH_DATA, "save it with :MMEMory:STORe:DECoder<n> instead");
            else
                reply->complete(make_block(*result));
            ctl->end_operation(op);
        });
    }, "[<row>{,<row>}]");

    // Export of the protocol list to a file (the dialog's CSV and TXT
    // formats write the same table).
    r.add(":MMEMory:STORe:DECoder#", CMD_LOGIC | CMD_STOPPED, [](CommandContext &ctx){
        ctx.require(1, 1);
        data::DecoderStack *stack = decoded_stack(ctx);

        QString name = ctx.string(0);
        if (QFileInfo(name).suffix().isEmpty())
            name += ".csv";
        QString path = output_path(ctx, name, QString());
        std::shared_ptr<TableRows> rows = pick_rows(stack, QList<int>());

        RemoteController *ctl = ctx.controller();
        int op = ctl->begin_operation(ctx.connection(), "store");
        auto ok = std::make_shared<bool>(false);

        ctl->run_job([stack, rows, path, ok](){
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
                return;
            file.write(annotation_table(stack, *rows));
            *ok = true;
        }, [ctl, op, ok, path](){
            ctl->end_operation(op, *ok ? SCPI_NO_ERROR : SCPI_MASS_STORAGE_ERROR, "can't write " + path);
        });
    }, NULL, "\"<file>\"");
}

} // namespace remote
} // namespace pv
