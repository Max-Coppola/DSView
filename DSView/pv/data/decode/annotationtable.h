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

#ifndef DSVIEW_PV_DATA_DECODE_ANNOTATIONTABLE_H
#define DSVIEW_PV_DATA_DECODE_ANNOTATIONTABLE_H

#include <functional>
#include <vector>
#include <QString>
#include <QTextStream>

namespace pv {
namespace data {

class DecoderStack;

namespace decode {

class Row;

struct AnnotationTableRow
{
    QString     title;
    const Row   *row;
};

// Writes decoded annotations as the protocol list export does: a header
// "Id,Time[ns],<row titles>", then one line per start sample with the
// first annotation text of each row that starts there. progress gets
// 0..100 and may be empty; a set cancel flag stops the table early.
void write_annotation_table(DecoderStack *stack, const std::vector<AnnotationTableRow> &rows,
                            QTextStream &out, std::function<void(int)> progress,
                            volatile bool *cancel);

} // namespace decode
} // namespace data
} // namespace pv

#endif // DSVIEW_PV_DATA_DECODE_ANNOTATIONTABLE_H
