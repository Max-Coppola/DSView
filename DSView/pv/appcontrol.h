/*
 * This file is part of the DSView project.
 * DSView is based on PulseView.
 * 
 * Copyright (C) 2021 DreamSourceLab <support@dreamsourcelab.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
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

#pragma once

#include <string>
#include <vector>
#include <QRect>

struct sr_context;
class QWidget;

namespace pv{ 
    class SigSession;
}

class AppControl
{
private:
    explicit AppControl();
    ~AppControl();
    AppControl(AppControl &o);

public:
    static AppControl* Instance();

    void Destroy();

    bool Init();

    bool Start();

    void Stop();

    void UnInit(); 

    inline pv::SigSession*  GetSession(){
        return _session;
    } 

    inline void SetTopWindow(QWidget *w){
        _topWindow = w;
    }

    inline QWidget* GetTopWindow(){
        return _topWindow;
    }

    bool TopWindowIsMaximized();

public:
    // Remote control servers requested on the command line. They run for
    // this session only, on top of the saved settings.
    struct RemoteArgs
    {
        bool        tcp = false;
        int         port = 0;       // 0 = the saved port
        bool        local = false;
        std::string local_name;     // empty = the saved / default name
        std::string bind;           // address to listen on, empty = loopback

        // Started to be driven by a script, which may run where nobody can
        // close a dialog.
        bool any() const { return tcp || local; }
    };

    std::string        _open_file_name; 
    QRect              _screenRect;
    RemoteArgs         _remote_args;

private: 
    pv::SigSession      *_session;
    QWidget             *_topWindow; 
};
