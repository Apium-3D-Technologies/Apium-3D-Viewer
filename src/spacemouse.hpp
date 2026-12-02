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
    void setLegacyMode(bool enabled);

    std::function<void(QVector3D, QVector3D)> motion;
    std::function<void(int)> button;
    std::function<void()> motionCancelled;

private:
    struct Input;
    std::unique_ptr<Input> input_;

    bool eventFilter(QObject *, QEvent *) override;
    bool nativeEventFilter(const QByteArray &, void *, qintptr *) override;
    void readReport(const unsigned char *data, std::size_t size);
    void readMotion(QVector3D translation, QVector3D rotation);
    void readButtons(unsigned buttons);
    void connectDevice();
    void pollDevice();
    bool focused() const;
};

}
