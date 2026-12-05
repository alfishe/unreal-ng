// unreal-ttd-studio: the visual editor of a time-travel recording (docs/inprogress/2026-12-02-ttd-studio).
//   --url ws://host:port/api/v1/ws   the emulator's WebSocket (default ws://127.0.0.1:8090/api/v1/ws)
//   --instance <id>                  the instance to attach to (id or symbolic id; default: the first)
//   --screenshot <png>               render the window (no screen needed: -platform offscreen) once it has attached
//                                    and shows a picture, or after --screenshot-wait ms, save it and quit
//   --size <w>x<h>                   the window size (for --screenshot)
//   --setting <key=value>            a setting for the --screenshot run (repeatable); such a run keeps its settings
//                                    in a folder of its own, never the person's
//   --theme system|light|dark        the look (default: the last choice in the window, system the first time)
//   --keys                           open with the keyboard and mouse card up (? / F1 in the window)

#include "mainwindow.h"
#include "model/activity.h"
#include "model/thumbnails.h"
#include "model/session.h"
#include "widgets/hudoverlay.h"
#include "widgets/accessibility.h"
#include "widgets/studiostyle.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QSettings>
#include <QTemporaryDir>
#include <QIcon>
#include <QTimer>

#include <cstdio>
#include <functional>
#include <memory>

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    // One look on every platform (only the window frame is the system's): Fusion for the few stock parts (splitters,
    // tooltips, dialogs), the menus in the studio's own style; everything else is painted by the studio in its
    // bundled fonts
    QApplication::setStyle(new studio::StudioStyle);
    studio::InstallAccessibility();
    QCoreApplication::setApplicationName(QStringLiteral("unreal-ttd-studio"));
    QCoreApplication::setOrganizationName(QStringLiteral("Unreal-NG"));
    QIcon icon;
    for (int px : {16, 32, 48, 64, 128, 256, 512, 1024})
        icon.addFile(QStringLiteral(":/icons/app/appicon_%1.png").arg(px), QSize(px, px));
    app.setWindowIcon(icon);

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("TTD Studio: the visual editor of a time-travel recording"));
    parser.addHelpOption();
    QCommandLineOption url(QStringLiteral("url"), QStringLiteral("The emulator's WebSocket."), QStringLiteral("url"),
                           QStringLiteral("ws://127.0.0.1:8090/api/v1/ws"));
    QCommandLineOption instance(QStringLiteral("instance"), QStringLiteral("The instance to attach to."),
                                QStringLiteral("id"));
    QCommandLineOption screenshot(QStringLiteral("screenshot"), QStringLiteral("Save the window to a PNG and quit."),
                                  QStringLiteral("png"));
    QCommandLineOption wait(QStringLiteral("screenshot-wait"), QStringLiteral("Longest wait for --screenshot, ms."),
                            QStringLiteral("ms"), QStringLiteral("5000"));
    QCommandLineOption size(QStringLiteral("size"), QStringLiteral("Window size WxH."), QStringLiteral("size"));
    QCommandLineOption themeOption(QStringLiteral("theme"), QStringLiteral("system, light or dark."),
                                   QStringLiteral("mode"));
    QCommandLineOption setting(QStringLiteral("setting"),
                               QStringLiteral("With --screenshot: a setting key=value for this run (repeatable)."),
                               QStringLiteral("key=value"));
    QCommandLineOption keys(QStringLiteral("keys"), QStringLiteral("Open with the keyboard and mouse card up."));
    parser.addOptions({url, instance, screenshot, wait, size, themeOption, setting, keys});
    parser.process(app);

    // A screenshot run keeps its settings apart, in a folder of its own that goes with it: it never reads or writes
    // the person's (panel widths, ruler labels), and --setting gives it the ones it shows
    QTemporaryDir screenshotSettings;
    if (parser.isSet(screenshot))
    {
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, screenshotSettings.path());
        QSettings settings;
        for (const QString& pair : parser.values(setting))
        {
            const qsizetype eq = pair.indexOf(QLatin1Char('='));
            if (eq > 0)
                settings.setValue(pair.left(eq), pair.mid(eq + 1));
        }
    }

    studio::StudioOptions options;
    options.url = parser.value(url);
    options.instance = parser.value(instance);
    options.theme = parser.value(themeOption);
    options.guiControl = !parser.isSet(screenshot);
    studio::MainWindow window(options);
    if (parser.isSet(size))
    {
        const QStringList wh = parser.value(size).split(QLatin1Char('x'));
        if (wh.size() == 2)
            window.resize(wh[0].toInt(), wh[1].toInt());
    }
    window.show();
    if (parser.isSet(keys))
        window.Hud().Toggle();

    if (parser.isSet(screenshot))
    {
        const QString path = parser.value(screenshot);
        auto saved = std::make_shared<bool>(false);
        auto save = [&window, path, saved] {
            if (*saved)
                return;
            *saved = true;
            const bool ok = window.grab().save(path);
            std::fprintf(stderr, "%s %s\n", ok ? "saved" : "could not save", qPrintable(path));
            QCoreApplication::exit(ok ? 0 : 1);
        };
        // Once a picture and the branches are in (a short settle for the rest, the filmstrip's thumbnails and the
        // blocks' phases and counters read), or at the deadline
        studio::Session& session = window.GetSession();
        studio::Activity& activity = window.GetActivity();
        studio::Thumbnails& thumbnails = window.GetThumbnails();
        auto armed = std::make_shared<bool>(false);
        auto idle = std::make_shared<std::function<void()>>();
        *idle = [save, &activity, &thumbnails, idle] {
            if (activity.Busy() || thumbnails.Busy())
                QTimer::singleShot(100, *idle);
            else
                save();
        };
        QObject::connect(&session, &studio::Session::changed, &window, [idle, &session, armed](unsigned changes) {
            if (*armed || !(changes & studio::Session::kPictureChange) || !session.GetPosition().valid)
                return;
            *armed = true;
            QTimer::singleShot(400, *idle);
        });
        QTimer::singleShot(parser.value(wait).toInt(), save);
    }
    return QApplication::exec();
}
