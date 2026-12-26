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

#include "annotationtable.h"

#include <algorithm>
#include <libsigrok.h>

#include "annotation.h"
#include "row.h"
#include "../decoderstack.h"

namespace pv {
namespace data {
namespace decode {

static bool compare_ann_index(const Annotation *a, const Annotation *b)
{
    return a->start_sample() < b->start_sample();
}

// Quotes a field if it contains the separator, a quote or a line break, so
// that annotation text can't break the column layout.
static QString escape_field(const QString &field, const QString &separator)
{
    if (field.contains(separator) || field.contains('"')
        || field.contains('\n') || field.contains('\r'))
    {
        QString quoted = field;
        quoted.replace("\"", "\"\"");
        return "\"" + quoted + "\"";
    }
    return field;
}

void write_annotation_table(DecoderStack *stack, const std::vector<AnnotationTableRow> &rows,
                            const QString &separator, uint64_t start, uint64_t end,
                            QTextStream &out, std::function<void(int)> progress,
                            volatile bool *cancel)
{
    const size_t row_num = rows.size();
    std::vector<std::vector<Annotation*>> annotations(row_num);
    std::vector<size_t> read_index(row_num, 0);
    uint64_t total_ann_count = 0;
    end = std::min(end, stack->sample_count() - 1);

    for (size_t i = 0; i < row_num; i++)
    {
        stack->get_annotation_subset(annotations[i], *rows[i].row, start, end);
        total_ann_count += (uint64_t)annotations[i].size();
        std::sort(annotations[i].begin(), annotations[i].end(), compare_ann_index);
    }

    QString title_str;
    for (size_t i = 0; i < row_num; i++) {
        if (i > 0)
            title_str.append(separator);
        title_str.append(escape_field(rows[i].title, separator));
    }

    out << "Id" << separator << "Time[ns]" << separator << title_str << "\n";

    uint64_t write_row_dex = 0;
    uint64_t write_ann_num = 0;
    double ns_per_sample = SR_SEC(1) * 1.0 / stack->samplerate();
    uint64_t sample_index = 0;

    while (write_ann_num < total_ann_count && !(cancel != NULL && *cancel))
    {
        bool first = true;

        for (size_t i = 0; i < row_num; i++)
        {
            if (read_index[i] >= annotations[i].size())
                continue;

            uint64_t start = annotations[i].at(read_index[i])->start_sample();
            if (first || start < sample_index){
                sample_index = start;
                first = false;
            }
        }

        QString ann_row_str;

        for (size_t i = 0; i < row_num; i++)
        {
            if (i > 0)
                ann_row_str.append(separator);

            if (read_index[i] >= annotations[i].size())
                continue;

            Annotation *ann = annotations[i].at(read_index[i]);
            if (ann->start_sample() == sample_index){
                ann_row_str.append(escape_field(ann->annotations().at(0), separator));
                read_index[i]++;
                write_ann_num++;
            }
        }

        write_row_dex++;

        out << QString::number(write_row_dex) << separator
            << QString::number(sample_index * ns_per_sample, 'f', 2) << separator
            << ann_row_str << "\n";

        if (progress)
            progress((int)(write_ann_num * 100 / total_ann_count));
    }
}

} // namespace decode
} // namespace data
} // namespace pv
