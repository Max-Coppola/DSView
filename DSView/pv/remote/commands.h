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
#include <QStringList>

#include "commandregistry.h"
#include "apphandles.h"

// Shared declarations of the command files (commands_*.cpp). Each file
// registers the SCPI commands of one area.

namespace pv {

namespace view {
class Trace;
class Signal;
class LogicSignal;
class DsoSignal;
class AnalogSignal;
}

namespace remote {

class RemoteController;

void register_common_commands(CommandRegistry &r, RemoteController *ctl);
void register_system_commands(CommandRegistry &r, RemoteController *ctl);
void register_acquire_commands(CommandRegistry &r, RemoteController *ctl);
void register_data_commands(CommandRegistry &r, RemoteController *ctl);
void register_device_commands(CommandRegistry &r, RemoteController *ctl);
void register_channel_commands(CommandRegistry &r, RemoteController *ctl);
void register_trigger_commands(CommandRegistry &r, RemoteController *ctl);
void register_decoder_commands(CommandRegistry &r, RemoteController *ctl);
void register_measure_commands(CommandRegistry &r, RemoteController *ctl);
void register_analysis_commands(CommandRegistry &r, RemoteController *ctl);
void register_display_commands(CommandRegistry &r, RemoteController *ctl);

// "LOGIC", "DSO" or "ANALOG".
QString mode_name(int mode);

// The signal of channel index of the current mode's type; -224 if there is
// no such channel.
view::Signal* find_signal(AppHandles &app, int index);
view::LogicSignal* find_logic_signal(AppHandles &app, int index);
view::DsoSignal* find_dso_signal(AppHandles &app, int index);
view::AnalogSignal* find_analog_signal(AppHandles &app, int index);

// The logic channels and decoders in the order the view shows them (LOGIC
// mode; dragging in the header reorders both together).
std::vector<view::Trace*> ordered_traces(AppHandles &app);
int trace_position(AppHandles &app, view::Trace *trace);
void move_trace(AppHandles &app, view::Trace *trace, int position);

// Throws -221 while a capture runs, -200 while data is being saved.
void require_idle(AppHandles &app);

// Resolves a path given to an :MMEMory command against the connection's
// current directory (:MMEMory:CDIRectory).
QString resolve_path(CommandContext &ctx, const QString &path);

} // namespace remote
} // namespace pv

#endif // DSVIEW_PV_REMOTE_COMMANDS_H
