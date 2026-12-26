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

#ifndef DSVIEW_PV_REMOTE_COMMANDS_H
#define DSVIEW_PV_REMOTE_COMMANDS_H

#include <vector>
#include <QString>

#include "commandregistry.h"
#include "apphandles.h"

// Shared declarations of the command files (commands_*.cpp). Each file
// registers the SCPI commands of one area.

struct sr_channel;
class QWidget;
typedef struct _GVariant GVariant;

namespace pv {

namespace data {
class Snapshot;
}

namespace view {
class Trace;
class Signal;
class LogicSignal;
class DsoSignal;
class AnalogSignal;
}

namespace remote {

void register_common_commands(CommandRegistry &r);
void register_system_commands(CommandRegistry &r);
void register_acquire_commands(CommandRegistry &r);
void register_data_commands(CommandRegistry &r);
void register_device_commands(CommandRegistry &r);
void register_channel_commands(CommandRegistry &r);
void register_trigger_commands(CommandRegistry &r);
void register_decoder_commands(CommandRegistry &r);
void register_measure_commands(CommandRegistry &r);
void register_analysis_commands(CommandRegistry &r);
void register_display_commands(CommandRegistry &r);

// "LOGIC", "DSO" or "ANALOG".
QString mode_name(int mode);

// The signal of channel index of the current mode's type; -224 if there is
// no such channel.
view::Signal* find_signal(AppHandles &app, int index);
view::LogicSignal* find_logic_signal(AppHandles &app, int index);
view::DsoSignal* find_dso_signal(AppHandles &app, int index);

// The same for the channel a header suffix names (:CHANnel<n>:...); -114 if
// there is no such channel.
view::Signal* suffix_signal(CommandContext &ctx);
view::LogicSignal* suffix_logic_signal(CommandContext &ctx);
view::DsoSignal* suffix_dso_signal(CommandContext &ctx);
view::AnalogSignal* suffix_analog_signal(CommandContext &ctx);
sr_channel* suffix_probe(CommandContext &ctx);

// The logic channels and decoders in the order the view shows them (LOGIC
// mode; dragging in the header reorders both together).
std::vector<view::Trace*> ordered_traces(AppHandles &app);
int trace_position(AppHandles &app, view::Trace *trace);
void move_trace(AppHandles &app, view::Trace *trace, int position);

// The capture of the current mode, and its length (for LOGIC, the samples
// kept in its ring buffer).
data::Snapshot* mode_snapshot(AppHandles &app);
uint64_t snapshot_samples(int mode, data::Snapshot *snap);

// A device or decoder value as text: a string as is, numbers plainly.
QString gvariant_text(GVariant *v);

// The title of a modal dialog and its message, if it is a message box. Our
// dialogs draw their own title bar, so windowTitle() is empty for them.
QString dialog_title(QWidget *dialog);
QString dialog_text(QWidget *dialog);

// In LOGIC stream mode, the number of channels the channel mode allows;
// -1 otherwise.
int stream_channel_limit(AppHandles &app);

// The device's channels, in the order the driver lists them.
std::vector<sr_channel*> device_probes(AppHandles &app);

// Throws -221 while a capture runs, -200 while data is being saved.
void require_idle(AppHandles &app);

// Resolves a path given to an :MMEMory command against the connection's
// current directory (:MMEMory:CDIRectory).
QString resolve_path(CommandContext &ctx, const QString &path);

// A file to write, with suffix added when it has another one; -256 if its
// directory does not exist.
QString output_path(CommandContext &ctx, const QString &name, const QString &suffix);

// A file to read; -256 if it does not exist.
QString input_path(CommandContext &ctx, const QString &name);

} // namespace remote
} // namespace pv

#endif // DSVIEW_PV_REMOTE_COMMANDS_H
