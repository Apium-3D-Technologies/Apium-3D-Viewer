#include "window.hpp"
#include <QApplication>
#include <QByteArrayView>
#include <QCommandLineParser>
#include <QCursor>
#include <QFileOpenEvent>
#include <QFontDatabase>
#include <QIcon>
#include <QMessageLogger>
#include <QPainter>
#include <QStyleFactory>
#include <QTimer>
#include <QSvgRenderer>

class Application final : public QApplication {
public:
    using QApplication::QApplication;
    apium::ViewerWindow *window = nullptr;
    QStringList pending;

protected:
    bool event(QEvent *event) override
    {
        if (event->type() == QEvent::FileOpen) {
            const auto file = static_cast<QFileOpenEvent *>(event)->file();
            if (!file.isEmpty()) {
                if (window)
                    window->openSystemFile(file);
                else
                    pending.push_back(file);
            }
            return true;
        }
        return QApplication::event(event);
    }
};

int main(int argc, char **argv)
{
    QElapsedTimer start;
    start.start();
    static const auto defaultMessageHandler = qInstallMessageHandler(nullptr);
    qInstallMessageHandler([](QtMsgType type, const QMessageLogContext &context, const QString &message) {
        if (type == QtInfoMsg && QByteArrayView(context.category) == "qt.text.font.db"
            && message.startsWith(QStringLiteral("OpenType support missing for ")))
            return;
        defaultMessageHandler(type, context, message);
    });
#ifdef Q_OS_LINUX
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORMTHEME"))
        qputenv("QT_QPA_PLATFORMTHEME", "xdgdesktopportal");
#endif
    Application app(argc, argv);
    QApplication::setOverrideCursor(Qt::ArrowCursor);
    const int devanagariFont = QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/NotoSansDevanagariUI-Regular.ttf"));
    for (const auto &family : QFontDatabase::applicationFontFamilies(devanagariFont))
        QFontDatabase::addApplicationFallbackFontFamily(QChar::Script_Devanagari, family);
    app.setOrganizationName(QStringLiteral("Apium"));
    app.setApplicationName(QStringLiteral("Apium 3D Viewer"));
    app.setApplicationVersion(QStringLiteral(A3DV_VERSION));
    app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    QSvgRenderer logo(QStringLiteral(":/icons/logo.svg"));
    QIcon icon;
    for (const int size : {16, 32, 48, 64, 128, 256}) {
        QPixmap pixmap(size, size);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        logo.render(&painter);
        painter.end();
        icon.addPixmap(pixmap);
    }
    app.setWindowIcon(icon);

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Open and inspect 3D models."));
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addPositionalArgument(QStringLiteral("model"), QStringLiteral("One model or two models for comparison."),
                                 QStringLiteral("[model] [model]"));
    const QCommandLineOption benchmark(QStringLiteral("benchmark"), QStringLiteral("Write local frame metrics as JSON."),
                                       QStringLiteral("file"));
    parser.addOption(benchmark);
    parser.process(app);

    apium::ViewerWindow window(start, parser.value(benchmark));
    app.window = &window;
    window.openFiles(parser.positionalArguments() + app.pending);
    window.show();
    if (parser.value(benchmark).isEmpty())
        QTimer::singleShot(0, &window, [&window] { window.offerFileAssociationsOnFirstRun(); });
    const int code = app.exec();
    app.window = nullptr;
    QApplication::restoreOverrideCursor();
    return code;
}
