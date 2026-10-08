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

#ifndef DSVIEW_PV_REMOTE_COMMANDREGISTRY_H
#define DSVIEW_PV_REMOTE_COMMANDREGISTRY_H

#include <functional>
#include <memory>
#include <vector>
#include <QString>
#include <QStringList>
#include <QByteArray>
#include <QPointer>

#include "scpi.h"

namespace pv {
namespace remote {

class RemoteController;
class RemoteConnection;
struct AppHandles;

// Command flags. A command with none of the mode flags is valid in every
// work mode.
enum CommandFlag
{
    CMD_STOPPED     = 1 << 0,   // the set form needs the capture stopped
    CMD_NO_GUARD    = 1 << 1,   // the set form may run while a GUI dialog is open
    CMD_NEED_DEVICE = 1 << 2,   // needs an active device
    CMD_LOGIC       = 1 << 3,
    CMD_DSO         = 1 << 4,
    CMD_ANALOG      = 1 << 5,
    CMD_NOT_FILE    = 1 << 6,   // not for a loaded data file
    CMD_HARDWARE    = 1 << 7,   // real hardware only (no demo, no file)
    CMD_QUERY_STOPPED = 1 << 8, // the query form needs the capture stopped too
};

class CommandContext;
typedef std::function<void(CommandContext &ctx)> Handler;

// A reply whose value is known only later (*OPC?, :DATA?). The connection
// holds further commands until complete() or fail() is called.
class DeferredReply
{
public:
    DeferredReply(RemoteConnection *conn, bool query);

    void complete(const QByteArray &response);
    void fail(int code, const QString &detail = QString());

    inline bool is_query() const{
        return _query;
    }

    inline bool is_done() const{
        return _done;
    }

private:
    QPointer<RemoteConnection>  _conn;
    bool                        _query;
    bool                        _done;
};

class CommandContext
{
public:
    CommandContext(RemoteController *ctl, RemoteConnection *conn, const ScpiUnit &unit,
                   const std::vector<int> &suffixes);

    inline RemoteController* controller(){
        return _ctl;
    }

    inline RemoteConnection* connection(){
        return _conn;
    }

    AppHandles& app();

    inline bool is_query() const{
        return _unit.query;
    }

    // Numeric header suffix, e.g. 3 in :CHANnel3:SCALe. Index counts the
    // suffixed keywords from the left.
    int suffix(int index = 0) const;

    inline int suffix_count() const{
        return (int)_suffixes.size();
    }

    inline int count() const{
        _params_seen = true;
        return (int)_unit.params.size();
    }

    // Whether the handler looked at its parameters; one that did not takes
    // none, and the dispatcher refuses extra ones (-108).
    inline bool params_seen() const{
        return _params_seen;
    }

    inline bool has(int i) const{
        return i < count();
    }

    // Throws -109 when fewer than min, -108 when more than max parameters.
    void require(int min, int max = -1) const;

    const ScpiParam& param(int i) const;
    double number(int i) const;
    double number(int i, double min, double max) const;
    qint64 integer(int i, qint64 min, qint64 max) const;
    bool boolean(int i) const;
    QString string(int i) const;
    QByteArray block(int i) const;

    // Index into choices (spelled the SCPI way, "SINGle"), -224 if none.
    int choice(int i, const QStringList &choices) const;

    // "CHAN3", "CHANnel3" or a plain number.
    int channel(int i) const;

    // Replies. A query must give exactly one.
    void reply(const QString &text);
    void reply_raw(const QByteArray &data);
    void reply_int(qint64 value);
    void reply_number(double value);
    void reply_bool(bool value);
    void reply_string(const QString &text);
    void reply_choice(const QString &spelled);  // replies the short form
    void reply_block(const QByteArray &data);

    inline bool has_reply() const{
        return _has_reply;
    }

    inline const QByteArray& reply_data() const{
        return _reply;
    }

    std::shared_ptr<DeferredReply> defer();

    inline std::shared_ptr<DeferredReply> deferred() const{
        return _deferred;
    }

private:
    RemoteController    *_ctl;
    RemoteConnection    *_conn;
    const ScpiUnit      &_unit;
    std::vector<int>    _suffixes;
    QByteArray          _reply;
    bool                _has_reply;
    mutable bool        _params_seen;
    std::shared_ptr<DeferredReply> _deferred;
};

struct PatternNode
{
    QString spelled;    // "CHANnel"
    bool    optional;
    bool    suffix;     // takes a numeric suffix: CHANnel<n>
};

struct Command
{
    QString     pattern;    // ":CHANnel#:SCALe", "*IDN", ":SYSTem:ERRor[:NEXT]"
    int         flags;
    Handler     set;
    Handler     query;
    QString     params;     // parameter synopsis for the help listing:
                            // "<set> ? <query>" when the query takes some
    std::vector<PatternNode> nodes;
};

class CommandRegistry
{
public:
    // Pattern syntax: keywords spelled the SCPI way, '#' after a keyword for
    // a numeric suffix, [:KEYword] for an optional keyword.
    void add(const QString &pattern, int flags, Handler set, Handler query,
             const QString &params = QString());

    const Command* find(const QStringList &nodes, std::vector<int> &suffixes) const;

    // One line per command form, for :SYSTem:HELP:HEADers?
    QStringList headers() const;

    inline const std::vector<Command>& commands() const{
        return _commands;
    }

private:
    static std::vector<PatternNode> compile(const QString &pattern);
    static bool match(const std::vector<PatternNode> &pattern, size_t pi,
                      const QStringList &nodes, int ni, std::vector<int> &suffixes);

    std::vector<Command> _commands;
};

} // namespace remote
} // namespace pv

#endif // DSVIEW_PV_REMOTE_COMMANDREGISTRY_H
