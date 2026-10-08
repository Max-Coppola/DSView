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

#include "commandregistry.h"
#include "remotecontroller.h"
#include "remoteconnection.h"

#include <math.h>

namespace pv {
namespace remote {

//------------------------------------------------------------ DeferredReply

DeferredReply::DeferredReply(RemoteConnection *conn, bool query)
{
    _conn = conn;
    _query = query;
    _done = false;
}

void DeferredReply::complete(const QByteArray &response)
{
    if (_done)
        return;
    _done = true;
    if (_conn)
        _conn->deferred_done(_query, response, SCPI_NO_ERROR, QString());
}

void DeferredReply::fail(int code, const QString &detail)
{
    if (_done)
        return;
    _done = true;
    if (_conn)
        _conn->deferred_done(_query, QByteArray(), code, detail);
}

//------------------------------------------------------------ CommandContext

CommandContext::CommandContext(RemoteController *ctl, RemoteConnection *conn,
                               const ScpiUnit &unit, const std::vector<int> &suffixes)
    : _ctl(ctl), _conn(conn), _unit(unit), _suffixes(suffixes), _has_reply(false),
      _params_seen(false)
{
}

AppHandles& CommandContext::app()
{
    return _ctl->app();
}

int CommandContext::suffix(int index) const
{
    if (index < 0 || index >= (int)_suffixes.size())
        throw ScpiException(SCPI_HEADER_SUFFIX_OUT_OF_RANGE);
    return _suffixes[index];
}

void CommandContext::require(int min, int max) const
{
    if (count() < min)
        throw ScpiException(SCPI_MISSING_PARAMETER);
    if (max >= 0 && count() > max)
        throw ScpiException(SCPI_PARAMETER_NOT_ALLOWED);
}

const ScpiParam& CommandContext::param(int i) const
{
    if (i >= count())
        throw ScpiException(SCPI_MISSING_PARAMETER);
    return _unit.params[i];
}

double CommandContext::number(int i) const
{
    const ScpiParam &p = param(i);
    double v = 0;

    if (p.kind != ScpiParam::Numeric)
        throw ScpiException(SCPI_DATA_TYPE_ERROR, "number expected");
    if (!parse_number(p.text, v))
        throw ScpiException(SCPI_INVALID_SUFFIX, p.text);
    return v;
}

double CommandContext::number(int i, double min, double max) const
{
    double v = number(i);
    if (v < min || v > max)
        throw ScpiException(SCPI_DATA_OUT_OF_RANGE,
            QString("%1 not in %2..%3").arg(format_number(v), format_number(min), format_number(max)));
    return v;
}

qint64 CommandContext::integer(int i, qint64 min, qint64 max) const
{
    double v = number(i);
    if (v != floor(v))
        throw ScpiException(SCPI_DATA_TYPE_ERROR, "integer expected");
    if (v < (double)min || v > (double)max)
        throw ScpiException(SCPI_DATA_OUT_OF_RANGE,
            QString("%1 not in %2..%3").arg(format_number(v)).arg(min).arg(max));
    return (qint64)v;
}

bool CommandContext::boolean(int i) const
{
    const ScpiParam &p = param(i);

    if (p.kind == ScpiParam::Character){
        if (p.text == "ON")
            return true;
        if (p.text == "OFF")
            return false;
        throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "ON, OFF, 1 or 0 expected");
    }

    double v = number(i);
    return v != 0;
}

QString CommandContext::string(int i) const
{
    const ScpiParam &p = param(i);
    if (p.kind == ScpiParam::Block)
        throw ScpiException(SCPI_DATA_TYPE_ERROR, "string expected");
    return p.text;
}

QByteArray CommandContext::block(int i) const
{
    const ScpiParam &p = param(i);
    if (p.kind == ScpiParam::Block)
        return p.block;
    if (p.kind == ScpiParam::String)
        return p.text.toUtf8();
    throw ScpiException(SCPI_DATA_TYPE_ERROR, "block expected");
}

int CommandContext::choice(int i, const QStringList &choices) const
{
    const ScpiParam &p = param(i);
    QString t = p.text.toUpper();

    if (p.kind == ScpiParam::Block)
        throw ScpiException(SCPI_DATA_TYPE_ERROR);

    for (int k = 0; k < choices.size(); k++){
        if (keyword_matches(t, choices[k]))
            return k;
    }

    QStringList names;
    for (const QString &c : choices)
        names.append(c);
    throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, names.join("|") + " expected");
}

int CommandContext::channel(int i) const
{
    const ScpiParam &p = param(i);

    if (p.kind == ScpiParam::Numeric)
        return (int)integer(i, 0, 63);

    QString t = p.text.toUpper();
    int digits = t.size();
    while (digits > 0 && t.at(digits - 1).isDigit())
        digits--;

    QString name = t.left(digits);
    if (digits < t.size() && (name == "CHAN" || name == "CHANNEL" || name == "CH"))
        return t.mid(digits).toInt();

    throw ScpiException(SCPI_ILLEGAL_PARAMETER_VALUE, "CHAN<n> expected");
}

void CommandContext::reply_raw(const QByteArray &data)
{
    _reply = data;
    _has_reply = true;
}

void CommandContext::reply(const QString &text)
{
    reply_raw(text.toUtf8());
}

void CommandContext::reply_int(qint64 value)
{
    reply(format_int(value));
}

void CommandContext::reply_number(double value)
{
    reply(format_number(value));
}

void CommandContext::reply_bool(bool value)
{
    reply(value ? "1" : "0");
}

void CommandContext::reply_string(const QString &text)
{
    reply(quote_string(text));
}

void CommandContext::reply_choice(const QString &spelled)
{
    reply(short_form(spelled));
}

void CommandContext::reply_block(const QByteArray &data)
{
    reply_raw(make_block(data));
}

std::shared_ptr<DeferredReply> CommandContext::defer()
{
    if (!_deferred)
        _deferred = std::make_shared<DeferredReply>(_conn, _unit.query);
    return _deferred;
}

//------------------------------------------------------------ CommandRegistry

std::vector<PatternNode> CommandRegistry::compile(const QString &pattern)
{
    std::vector<PatternNode> nodes;
    QString p = pattern;
    bool optional = false;
    QString word;

    auto flush = [&](){
        if (word.isEmpty())
            return;
        PatternNode n;
        n.optional = optional;
        n.suffix = word.endsWith('#');
        n.spelled = n.suffix ? word.left(word.size() - 1) : word;
        nodes.push_back(n);
        word.clear();
    };

    for (QChar c : p){
        if (c == '['){
            flush();
            optional = true;
        }
        else if (c == ']'){
            flush();
            optional = false;
        }
        else if (c == ':'){
            flush();
        }
        else{
            word.append(c);
        }
    }
    flush();
    return nodes;
}

void CommandRegistry::add(const QString &pattern, int flags, Handler set, Handler query,
                          const QString &params)
{
    Command cmd;
    cmd.pattern = pattern;
    cmd.flags = flags;
    cmd.set = set;
    cmd.query = query;
    cmd.params = params;
    cmd.nodes = compile(pattern);
    _commands.push_back(cmd);
}

bool CommandRegistry::match(const std::vector<PatternNode> &pattern, size_t pi,
                            const QStringList &nodes, int ni, std::vector<int> &suffixes)
{
    if (pi == pattern.size())
        return ni == nodes.size();

    const PatternNode &pn = pattern[pi];

    if (ni < nodes.size())
    {
        const QString &in = nodes[ni];
        bool hit = false;
        int value = -1;

        if (pn.suffix){
            int digits = in.size();
            while (digits > 0 && in.at(digits - 1).isDigit())
                digits--;
            if (digits < in.size() && keyword_matches(in.left(digits), pn.spelled)){
                bool ok = false;
                value = in.mid(digits).toInt(&ok);
                hit = ok;
            }
        }
        else{
            hit = keyword_matches(in, pn.spelled);
        }

        if (hit){
            size_t mark = suffixes.size();
            if (pn.suffix)
                suffixes.push_back(value);
            if (match(pattern, pi + 1, nodes, ni + 1, suffixes))
                return true;
            suffixes.resize(mark);
        }
    }

    if (pn.optional)
        return match(pattern, pi + 1, nodes, ni, suffixes);

    return false;
}

const Command* CommandRegistry::find(const QStringList &nodes, std::vector<int> &suffixes) const
{
    for (const Command &cmd : _commands){
        suffixes.clear();
        if (match(cmd.nodes, 0, nodes, 0, suffixes))
            return &cmd;
    }
    suffixes.clear();
    return NULL;
}

QStringList CommandRegistry::headers() const
{
    QStringList list;
    for (const Command &cmd : _commands){
        QString h = cmd.pattern;
        h.replace("#", "<n>");

        // "<set params> ? <query params>"; a query-only command's params
        // are its query's.
        QString set_params = cmd.params;
        QString query_params;
        int split = cmd.params.indexOf(" ? ");
        if (split >= 0){
            set_params = cmd.params.left(split);
            query_params = cmd.params.mid(split + 3);
        }
        else if (!cmd.set){
            query_params = cmd.params;
        }

        if (cmd.set)
            list.append(set_params.isEmpty() ? h : h + " " + set_params);
        if (cmd.query)
            list.append(query_params.isEmpty() ? h + "?" : h + "? " + query_params);
    }
    return list;
}

} // namespace remote
} // namespace pv
