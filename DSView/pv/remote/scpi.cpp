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

#include "scpi.h"

#include <math.h>
#include <QRegularExpression>

namespace pv {
namespace remote {

const char* scpi_error_text(int code)
{
    switch (code)
    {
    case SCPI_NO_ERROR:                     return "No error";
    case SCPI_SYNTAX_ERROR:                 return "Syntax error";
    case SCPI_DATA_TYPE_ERROR:              return "Data type error";
    case SCPI_PARAMETER_NOT_ALLOWED:        return "Parameter not allowed";
    case SCPI_MISSING_PARAMETER:            return "Missing parameter";
    case SCPI_UNDEFINED_HEADER:             return "Undefined header";
    case SCPI_HEADER_SUFFIX_OUT_OF_RANGE:   return "Header suffix out of range";
    case SCPI_INVALID_SUFFIX:               return "Invalid suffix";
    case SCPI_STRING_DATA_ERROR:            return "String data error";
    case SCPI_BLOCK_DATA_ERROR:             return "Block data error";
    case SCPI_EXECUTION_ERROR:              return "Execution error";
    case SCPI_INIT_IGNORED:                 return "Init ignored";
    case SCPI_SETTINGS_CONFLICT:            return "Settings conflict";
    case SCPI_DATA_OUT_OF_RANGE:            return "Data out of range";
    case SCPI_TOO_MUCH_DATA:                return "Too much data";
    case SCPI_ILLEGAL_PARAMETER_VALUE:      return "Illegal parameter value";
    case SCPI_DATA_CORRUPT_OR_STALE:        return "Data corrupt or stale";
    case SCPI_HARDWARE_MISSING:             return "Hardware missing";
    case SCPI_MASS_STORAGE_ERROR:           return "Mass storage error";
    case SCPI_FILE_NAME_NOT_FOUND:          return "File name not found";
    case SCPI_QUEUE_OVERFLOW:               return "Queue overflow";
    }
    return "Error";
}

ScpiException::ScpiException(int code, const QString &detail)
{
    _code = code;
    _detail = detail;
    _what = QString("%1,%2").arg(code).arg(message()).toUtf8();
}

QString ScpiException::message() const
{
    QString msg = scpi_error_text(_code);
    if (!_detail.isEmpty())
        msg += "; " + _detail;
    return msg;
}

const char* ScpiException::what() const noexcept
{
    return _what.constData();
}

//------------------------------------------------------------------ parsing

static inline bool is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

static inline bool is_alpha(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static inline bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

namespace {

class MessageParser
{
public:
    MessageParser(const QByteArray &msg) : _m(msg), _p(0) {}

    void parse(std::vector<ScpiUnit> &units)
    {
        for (;;)
        {
            skip_space();
            if (at_end())
                break;

            ScpiUnit unit;
            parse_header(unit);

            if (!at_end() && !is_space(cur()) && cur() != ';')
                throw ScpiException(SCPI_SYNTAX_ERROR, "unexpected character after header");

            skip_space();

            if (!at_end() && cur() != ';')
            {
                for (;;)
                {
                    unit.params.push_back(parse_param());
                    skip_space();
                    if (!at_end() && cur() == ','){
                        _p++;
                        skip_space();
                        continue;
                    }
                    break;
                }
            }

            units.push_back(unit);

            skip_space();
            if (at_end())
                break;
            if (cur() != ';')
                throw ScpiException(SCPI_SYNTAX_ERROR, "expected ';' or ','");
            _p++;
        }
    }

private:
    inline bool at_end() const{
        return _p >= _m.size();
    }

    inline char cur() const{
        return _m.at(_p);
    }

    void skip_space()
    {
        while (!at_end() && is_space(cur()))
            _p++;
    }

    QString read_keyword()
    {
        int start = _p;
        if (at_end() || !is_alpha(cur()))
            throw ScpiException(SCPI_SYNTAX_ERROR, "keyword expected");
        while (!at_end() && (is_alpha(cur()) || is_digit(cur()) || cur() == '_'))
            _p++;
        return QString::fromLatin1(_m.mid(start, _p - start)).toUpper();
    }

    void parse_header(ScpiUnit &unit)
    {
        unit.common = false;
        unit.query = false;
        unit.absolute = false;

        if (cur() == '*'){
            _p++;
            unit.common = true;
            unit.nodes.append("*" + read_keyword());
        }
        else{
            if (cur() == ':'){
                unit.absolute = true;
                _p++;
            }
            unit.nodes.append(read_keyword());
            while (!at_end() && cur() == ':'){
                _p++;
                unit.nodes.append(read_keyword());
            }
        }

        if (!at_end() && cur() == '?'){
            unit.query = true;
            _p++;
        }
    }

    ScpiParam parse_param()
    {
        ScpiParam param;

        if (at_end())
            throw ScpiException(SCPI_MISSING_PARAMETER);

        char c = cur();

        if (c == '"' || c == '\''){
            param.kind = ScpiParam::String;
            param.text = read_string(c);
            return param;
        }

        if (c == '#' && _p + 1 < _m.size())
        {
            char n = _m.at(_p + 1);

            if (n >= '1' && n <= '9'){
                param.kind = ScpiParam::Block;
                param.block = read_block();
                return param;
            }
            if (n == '0'){ // indefinite length: the rest of the message
                param.kind = ScpiParam::Block;
                param.block = _m.mid(_p + 2);
                _p = _m.size();
                return param;
            }
            // #H.., #B.., #Q.. non-decimal numbers
            param.kind = ScpiParam::Numeric;
            param.text = read_until_separator();
            return param;
        }

        if (is_digit(c) || c == '+' || c == '-' || c == '.'){
            param.kind = ScpiParam::Numeric;
            param.text = read_until_separator();
            return param;
        }

        if (is_alpha(c)){
            param.kind = ScpiParam::Character;
            param.text = read_keyword();
            return param;
        }

        throw ScpiException(SCPI_SYNTAX_ERROR, QString("unexpected '%1'").arg(QChar(c)));
    }

    QString read_string(char quote)
    {
        QByteArray out;
        _p++;

        for (;;)
        {
            if (at_end())
                throw ScpiException(SCPI_STRING_DATA_ERROR, "unterminated string");

            char c = cur();
            _p++;

            if (c == quote){
                if (!at_end() && cur() == quote){
                    out.append(quote);
                    _p++;
                    continue;
                }
                break;
            }
            out.append(c);
        }

        return QString::fromUtf8(out);
    }

    QByteArray read_block()
    {
        int digits = _m.at(_p + 1) - '0';
        int len_pos = _p + 2;

        if (len_pos + digits > _m.size())
            throw ScpiException(SCPI_BLOCK_DATA_ERROR, "truncated length");

        qint64 len = 0;
        for (int k = len_pos; k < len_pos + digits; k++){
            if (!is_digit(_m.at(k)))
                throw ScpiException(SCPI_BLOCK_DATA_ERROR, "bad length");
            len = len * 10 + (_m.at(k) - '0');
        }

        int data_pos = len_pos + digits;
        if (data_pos + len > _m.size())
            throw ScpiException(SCPI_BLOCK_DATA_ERROR, "truncated data");

        _p = data_pos + len;
        return _m.mid(data_pos, len);
    }

    // Numeric parameters run to the next ',' or ';', which keeps
    // "10 ms" (space before the suffix) together.
    QString read_until_separator()
    {
        int start = _p;
        while (!at_end() && cur() != ',' && cur() != ';')
            _p++;
        return QString::fromLatin1(_m.mid(start, _p - start)).trimmed();
    }

    const QByteArray &_m;
    int _p;
};

} // namespace

ParsedMessage parse_program_message(const QByteArray &msg)
{
    ParsedMessage result;
    result.error = 0;

    MessageParser parser(msg);
    try{
        parser.parse(result.units);
    }
    catch (const ScpiException &e){
        result.error = e.code();
        result.error_detail = e.detail();
    }
    return result;
}

int find_message_end(const QByteArray &buf, qint64 &needed)
{
    const int size = buf.size();
    char quote = 0;
    int i = 0;

    needed = 0;

    while (i < size)
    {
        char c = buf.at(i);

        // A newline always ends the message, even inside an unterminated
        // string, so a client mistake cannot stall the connection.
        if (c == '\n')
            return i;

        if (quote != 0){
            if (c == quote)
                quote = 0;
            i++;
            continue;
        }

        if (c == '"' || c == '\''){
            quote = c;
            i++;
            continue;
        }

        // A definite-length block, #<digits><length><bytes>, can hold any
        // byte. Anything else after '#' is left to the parser.
        if (c == '#' && i + 1 < size && buf.at(i + 1) >= '1' && buf.at(i + 1) <= '9')
        {
            const int digits = buf.at(i + 1) - '0';
            const int data_pos = i + 2 + digits;
            qint64 len = 0;
            bool header = true;

            for (int k = i + 2; k < data_pos; k++){
                if (k >= size)
                    return -1;
                char d = buf.at(k);
                if (d < '0' || d > '9'){
                    header = false;
                    break;
                }
                len = len * 10 + (d - '0');
            }

            if (!header){
                i++;
                continue;
            }

            qint64 next = data_pos + len;
            if (next > size){
                needed = next;
                return -1;
            }
            i = (int)next;
            continue;
        }

        i++;
    }

    return -1;
}

int split_suffix(const QString &word, QString &keyword)
{
    int digits = word.size();
    while (digits > 0 && word.at(digits - 1).isDigit())
        digits--;

    keyword = word.left(digits);
    if (digits == word.size())
        return -1;

    bool ok = false;
    int value = word.mid(digits).toInt(&ok);
    return ok ? value : -1;
}

//------------------------------------------------------------------ numbers

struct Multiplier
{
    const char *name;
    double      factor;
};

static const Multiplier multipliers[] = {
    {"EX", 1e18}, {"PE", 1e15}, {"T", 1e12}, {"G", 1e9}, {"MA", 1e6},
    {"K", 1e3}, {"M", 1e-3}, {"U", 1e-6}, {"N", 1e-9}, {"P", 1e-12},
    {"F", 1e-15}, {"A", 1e-18},
};

static const char* const units[] = {
    "HZ", "S", "V", "SA", "PTS", "DIV", "PCT", "DB",
};

static bool multiplier_factor(const QString &prefix, double &factor)
{
    if (prefix.isEmpty()){
        factor = 1;
        return true;
    }
    for (const Multiplier &m : multipliers){
        if (prefix == m.name){
            factor = m.factor;
            return true;
        }
    }
    return false;
}

static bool suffix_factor(const QString &suffix, double &factor)
{
    if (suffix.isEmpty()){
        factor = 1;
        return true;
    }

    // The one SCPI exception: M means milli, except in MHZ and MOHM.
    if (suffix == "MHZ" || suffix == "MOHM"){
        factor = 1e6;
        return true;
    }

    if (multiplier_factor(suffix, factor))
        return true;

    for (const char *unit : units){
        QString u(unit);
        if (suffix.endsWith(u) && multiplier_factor(suffix.left(suffix.size() - u.size()), factor))
            return true;
    }

    return false;
}

bool parse_number(const QString &text, double &value)
{
    QString t = text.trimmed();

    if (t.startsWith('#') && t.size() > 2)
    {
        int base = 0;
        QChar b = t.at(1).toUpper();
        if (b == 'H') base = 16;
        else if (b == 'B') base = 2;
        else if (b == 'Q') base = 8;
        if (base == 0)
            return false;

        bool ok = false;
        qulonglong v = t.mid(2).toULongLong(&ok, base);
        if (!ok)
            return false;
        value = (double)v;
        return true;
    }

    static const QRegularExpression re(
        "^([+-]?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][+-]?\\d+)?)\\s*([A-Za-z]*)$");

    QRegularExpressionMatch m = re.match(t);
    if (!m.hasMatch())
        return false;

    bool ok = false;
    double v = m.captured(1).toDouble(&ok);
    if (!ok)
        return false;

    double factor = 1;
    if (!suffix_factor(m.captured(2).toUpper(), factor))
        return false;

    value = v * factor;
    return true;
}

QString format_int(qint64 value)
{
    return QString::number(value);
}

QString format_number(double value)
{
    if (isnan(value))
        return "9.91E+37"; // SCPI NaN
    if (isinf(value))
        return value > 0 ? "9.9E+37" : "-9.9E+37";

    if (value == floor(value) && fabs(value) < 1e15)
        return QString::number((qint64)value);

    return QString::number(value, 'g', 12).toUpper();
}

QString quote_string(const QString &text)
{
    QString s = text;
    s.replace("\"", "\"\"");
    return "\"" + s + "\"";
}

QByteArray make_block(const QByteArray &data)
{
    QByteArray len = QByteArray::number((qlonglong)data.size());
    QByteArray out;
    out.reserve(data.size() + len.size() + 2);
    out.append('#');
    out.append(QByteArray::number((int)len.size()));
    out.append(len);
    out.append(data);
    return out;
}

QString short_form(const QString &spelled)
{
    int i = 0;
    while (i < spelled.size() && !spelled.at(i).isLower())
        i++;

    // A keyword ending in digits keeps them: VALue0 -> VAL0.
    int d = spelled.size();
    while (d > i && spelled.at(d - 1).isDigit())
        d--;

    return spelled.left(i) + spelled.mid(d);
}

bool keyword_matches(const QString &input, const QString &spelled)
{
    return input == spelled.toUpper() || input == short_form(spelled);
}

} // namespace remote
} // namespace pv
