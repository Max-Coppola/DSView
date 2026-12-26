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

// IEEE 488.2 common commands and the :SYSTem:ERRor / :SYSTem:HELP queries.

#include "commands.h"
#include "remotecontroller.h"
#include "remoteconnection.h"

#include <QApplication>
#include <QDialog>
#include <QWidget>

#include "DSView/config.h"
#include "../deviceagent.h"

namespace pv {
namespace remote {

void register_common_commands(CommandRegistry &r)
{
    r.add("*IDN", 0, NULL, [](CommandContext &ctx){
        QString model = "NONE";
        if (ctx.app().device->have_instance())
            model = ctx.app().device->name();
        model.replace(',', ' ');
        ctx.reply(QString("DreamSourceLab,%1,0,DSView %2").arg(model, DS_VERSION_STRING));
    });

    r.add("*TST", 0, NULL, [](CommandContext &ctx){
        ctx.reply_int(0);
    });

    r.add("*CLS", CMD_NO_GUARD, [](CommandContext &ctx){
        ctx.require(0, 0);
        ctx.connection()->clear_status();
    }, NULL);

    r.add("*ESE", CMD_NO_GUARD, [](CommandContext &ctx){
        ctx.require(1, 1);
        ctx.connection()->set_ese((int)ctx.integer(0, 0, 255));
    }, [](CommandContext &ctx){
        ctx.reply_int(ctx.connection()->ese());
    }, "<0..255>");

    r.add("*ESR", 0, NULL, [](CommandContext &ctx){
        ctx.reply_int(ctx.connection()->take_esr());
    });

    r.add("*SRE", CMD_NO_GUARD, [](CommandContext &ctx){
        ctx.require(1, 1);
        ctx.connection()->set_sre((int)ctx.integer(0, 0, 255));
    }, [](CommandContext &ctx){
        ctx.reply_int(ctx.connection()->sre());
    }, "<0..255>");

    r.add("*STB", 0, NULL, [](CommandContext &ctx){
        ctx.reply_int(ctx.connection()->stb());
    });

    // Operation complete: the connection's captures, saves and other
    // overlapped commands have all finished.
    r.add("*OPC", CMD_NO_GUARD, [](CommandContext &ctx){
        ctx.require(0, 0);
        ctx.connection()->arm_opc();
    }, [](CommandContext &ctx){
        ctx.require(0, 0);
        ctx.connection()->wait_operations(ctx.defer(), true);
    });

    r.add("*WAI", CMD_NO_GUARD, [](CommandContext &ctx){
        ctx.require(0, 0);
        ctx.connection()->wait_operations(ctx.defer(), false);
    }, NULL);

    r.add(":SYSTem:ERRor[:NEXT]", 0, NULL, [](CommandContext &ctx){
        int code;
        QString msg;
        ctx.connection()->pop_error(code, msg);
        ctx.reply(QString("%1,%2").arg(code).arg(quote_string(msg)));
    });

    r.add(":SYSTem:ERRor:COUNt", 0, NULL, [](CommandContext &ctx){
        ctx.reply_int(ctx.connection()->error_count());
    });

    r.add(":SYSTem:ERRor:ALL", 0, NULL, [](CommandContext &ctx){
        QStringList list;
        int code;
        QString msg;
        while (ctx.connection()->pop_error(code, msg))
            list.append(QString("%1,%2").arg(code).arg(quote_string(msg)));
        if (list.isEmpty())
            list.append(QString("0,%1").arg(quote_string(msg)));
        ctx.reply(list.join(","));
    });

    r.add(":SYSTem:VERSion", 0, NULL, [](CommandContext &ctx){
        ctx.reply("1999.0");
    });

    r.add(":SYSTem:HELP:HEADers", 0, NULL, [](CommandContext &ctx){
        QStringList list = ctx.controller()->registry().headers();
        ctx.reply_block((list.join("\n") + "\n").toUtf8());
    });

    // The dialog that holds back remote changes ("GUI dialog open"), which
    // nobody may be able to see: title and message, both empty if none.
    r.add(":SYSTem:DIALog", 0, NULL, [](CommandContext &ctx){
        QWidget *modal = QApplication::activeModalWidget();
        QString title = modal != NULL ? dialog_title(modal) : QString();
        QString text = modal != NULL ? dialog_text(modal) : QString();
        ctx.reply(quote_string(title) + "," + quote_string(text));
    });

    // Closes it as its Cancel or close button would.
    r.add(":SYSTem:DIALog:CLOSe", CMD_NO_GUARD, [](CommandContext &ctx){
        ctx.require(0, 0);
        QWidget *modal = QApplication::activeModalWidget();
        if (modal == NULL)
            return;
        QDialog *dialog = qobject_cast<QDialog*>(modal);
        if (dialog != NULL)
            dialog->reject();
        else
            modal->close();
    }, NULL);
}

} // namespace remote
} // namespace pv
