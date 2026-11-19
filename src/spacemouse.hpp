#pragma once

#include <QAbstractNativeEventFilter>
#include <QObject>
#include <QVector3D>
#include <QtGui/qwindowdefs.h>
#include <functional>
#include <memory>

namespace apium {

class SpaceMouse final : public QObject, private QAbstractNativeEventFilter {
public:
    explicit SpaceMouse(QObject *parent);
    ~SpaceMouse() override;
    void start(WId window);

    std::function<void(QVector3D, QVector3D)> motion;
    std::function<void(int)> button;

private:
    struct Input;
    std::unique_ptr<Input> input_;

    bool nativeEventFilter(const QByteArray &, void *, qintptr *) override;
    void readReport(const unsigned char *data, std::size_t size);
    void readAxes(QVector3D values, bool rotation);
    void readButtons(unsigned buttons);
    void connectDevice();
    void tick();
    bool focused() const;
};

}
