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

#ifndef DSVIEW_PV_REMOTE_SCPI_H
#define DSVIEW_PV_REMOTE_SCPI_H

#include <exception>
#include <vector>
#include <QString>
#include <QStringList>
#include <QByteArray>

// The SCPI syntax layer of the remote interface: program message parsing,
// numeric parameters and response formatting. It knows nothing about DSView.

namespace pv {
namespace remote {

// SCPI-99 error codes used by the remote interface.
enum ScpiErrorCode
{
    SCPI_NO_ERROR                   = 0,
    SCPI_SYNTAX_ERROR               = -102,
    SCPI_DATA_TYPE_ERROR            = -104,
    SCPI_PARAMETER_NOT_ALLOWED      = -108,
    SCPI_MISSING_PARAMETER          = -109,
    SCPI_UNDEFINED_HEADER           = -113,
    SCPI_HEADER_SUFFIX_OUT_OF_RANGE = -114,
    SCPI_INVALID_SUFFIX             = -131,
    SCPI_STRING_DATA_ERROR          = -150,
    SCPI_BLOCK_DATA_ERROR           = -160,
    SCPI_EXECUTION_ERROR            = -200,
    SCPI_INIT_IGNORED               = -213,
    SCPI_SETTINGS_CONFLICT          = -221,
    SCPI_DATA_OUT_OF_RANGE          = -222,
    SCPI_TOO_MUCH_DATA              = -223,
    SCPI_ILLEGAL_PARAMETER_VALUE    = -224,
    SCPI_DATA_CORRUPT_OR_STALE      = -230,
    SCPI_HARDWARE_MISSING           = -241,
    SCPI_MASS_STORAGE_ERROR         = -250,
    SCPI_FILE_NAME_NOT_FOUND        = -256,
    SCPI_QUEUE_OVERFLOW             = -350,
};

const char* scpi_error_text(int code);

// Thrown by command handlers and the parser. The dispatcher turns it into
// an error queue entry such as -222,"Data out of range; 0.1 Hz".
class ScpiException : public std::exception
{
public:
    ScpiException(int code, const QString &detail = QString());

    inline int code() const{
        return _code;
    }

    inline const QString& detail() const{
        return _detail;
    }

    // The quoted error string without the code: "Data out of range; detail".
    QString message() const;

    const char* what() const noexcept override;

private:
    int         _code;
    QString     _detail;
    QByteArray  _what;
};

struct ScpiParam
{
    enum Kind {
        Numeric,    // 1.5E6, -3, #HFF, 10MHZ
        Character,  // ON, CHAN0, RISE
        String,     // "text" or 'text', quotes removed
        Block,      // #<d><len><bytes>
    };

    Kind        kind;
    QString     text;   // Numeric, Character and String
    QByteArray  block;  // Block
};

// One program message unit, e.g. ":ACQ:SRAT 1E6" or "*OPC?".
struct ScpiUnit
{
    bool        common;     // IEEE 488.2 common command (*XXX)
    bool        query;      // header ends with '?'
    bool        absolute;   // header starts with ':'
    QStringList nodes;      // header keywords, upper case, without ':' and '?'
    std::vector<ScpiParam> params;
};

struct ParsedMessage
{
    std::vector<ScpiUnit> units;
    int         error;          // 0, or the syntax error that ended the parse
    QString     error_detail;
};

// Splits one program message (a received line without its terminator) into
// units. A syntax error ends the parse: the units before it still run, and
// the rest of the message is discarded.
ParsedMessage parse_program_message(const QByteArray &msg);

// Finds the end of the first program message in buf: the offset of the
// '\n' that ends it. A newline inside a definite-length block belongs to
// the block. Returns -1 while the message is incomplete; then, if it is
// waiting for the rest of a block, needed is the buffer size it waits for.
int find_message_end(const QByteArray &buf, qint64 &needed);

// Splits a numeric suffix off a keyword: "CHAN12" gives "CHAN" and 12.
// Returns -1 if there is none, or it is too large.
int split_suffix(const QString &word, QString &keyword);

// Parses decimal numbers with optional SI multiplier and unit
// ("100MHZ", "10 ms", "1.5E-6", "20u", "#HFF", "#B1010").
// SCPI multipliers: EX PE T G MA K M U N P F A (M is milli, MA is mega,
// MHZ is the one exception: megahertz).
bool parse_number(const QString &text, double &value);

QString format_number(double value);
QString format_int(qint64 value);
QString quote_string(const QString &text);
QByteArray make_block(const QByteArray &data);

// Matches an input keyword against a header keyword spelled the SCPI way,
// e.g. "CHANnel": accepts the short form "CHAN" or the long form "CHANNEL".
bool keyword_matches(const QString &input, const QString &spelled);

// Short form of an SCPI spelled keyword: "CHANnel" -> "CHAN".
QString short_form(const QString &spelled);

} // namespace remote
} // namespace pv

#endif // DSVIEW_PV_REMOTE_SCPI_H
