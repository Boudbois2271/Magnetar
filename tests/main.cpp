// SPDX-License-Identifier: GPL-3.0-or-later
// One test binary for every suite; the exit code is non-zero if any of them failed.
// MAGNETAR_SUITES (comma-separated: core, cli, app, rongyuan, rongyuan-board) runs only those,
// so test function names given as arguments reach the suite that has them.
#include <QGuiApplication>
#include <QStringList>

int runCoreTests(int argc, char **argv);
int runCliTests(int argc, char **argv);
int runAppTests(int argc, char **argv);
int runRongyuanTests(int argc, char **argv);
int runRongyuanBoardTests(int argc, char **argv);

int main(int argc, char **argv)
{
    // The app suite loads the real window: draw it offscreen, never on the desktop. Always, even
    // when the desktop sets QT_QPA_PLATFORM (Omarchy sets "wayland;xcb").
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    const QStringList known{"core", "cli", "app", "rongyuan", "rongyuan-board"};
    const QStringList suites = qEnvironmentVariable("MAGNETAR_SUITES").split(',', Qt::SkipEmptyParts);
    for (const auto &s : suites)
        if (!known.contains(s)) {
            qCritical("MAGNETAR_SUITES: no suite '%s' (%s)", qPrintable(s), qPrintable(known.join(", ")));
            return 1;
        }
    auto run = [&](const char *name) { return suites.isEmpty() || suites.contains(QLatin1String(name)); };
    int failed = 0;
    if (run("core"))
        failed += runCoreTests(argc, argv) != 0;
    if (run("cli"))
        failed += runCliTests(argc, argv) != 0;
    if (run("app"))
        failed += runAppTests(argc, argv) != 0;
    if (run("rongyuan"))
        failed += runRongyuanTests(argc, argv) != 0;
    if (run("rongyuan-board"))
        failed += runRongyuanBoardTests(argc, argv) != 0;
    return failed;
}
