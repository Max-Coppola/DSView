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

#ifndef DSVIEW_PV_REMOTE_APPHANDLES_H
#define DSVIEW_PV_REMOTE_APPHANDLES_H

class DeviceAgent;

namespace pv {

class MainWindow;
class SigSession;

namespace toolbars {
class SamplingBar;
class TrigBar;
class FileBar;
}

namespace dock {
class ProtocolDock;
class TriggerDock;
class DsoTriggerDock;
class MeasureDock;
class SearchDock;
}

namespace view {
class View;
}

namespace remote {

// The parts of the running application that remote commands act on. The
// remote interface changes settings through these objects - the same code
// the GUI controls use - so the GUI always shows the current state.
struct AppHandles
{
    MainWindow              *main;
    SigSession              *session;
    DeviceAgent             *device;
    toolbars::SamplingBar   *sampling_bar;
    toolbars::TrigBar       *trig_bar;
    toolbars::FileBar       *file_bar;
    view::View              *view;
    dock::TriggerDock       *trigger_dock;
    dock::DsoTriggerDock    *dso_trigger_dock;
    dock::ProtocolDock      *protocol_dock;
    dock::MeasureDock       *measure_dock;
    dock::SearchDock        *search_dock;
};

} // namespace remote
} // namespace pv

#endif // DSVIEW_PV_REMOTE_APPHANDLES_H
