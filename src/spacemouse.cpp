#include "spacemouse.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QSocketNotifier>
#include <QTimer>
#include <QtEndian>
#include <QWidget>
#include <algorithm>
#include <cmath>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#elif defined(Q_OS_MACOS)
#include <hidapi.h>
#elif defined(Q_OS_LINUX)
#include <spnav.h>
#include <poll.h>
#endif

namespace apium {
namespace {

bool supportedVendor(unsigned vendor) { return vendor == 0x256f || vendor == 0x046d; }

QVector3D normalizedMotion(QVector3D axes)
{
    for (int i = 0; i < 3; ++i) {
        const auto value = axes[i];
        const float pressure = std::clamp((std::abs(value) - 8.0f) / (350.0f - 8.0f), 0.0f, 1.0f);
        axes[i] = std::copysign(pressure * pressure, value);
    }
    return axes;
}

}

struct SpaceMouse::Input {
    QTimer frames, reconnect;
    QElapsedTimer translationAge, rotationAge;
    QVector3D translation, rotation;
    QVector3D lastTranslation, lastRotation;
    unsigned buttons = 0;
#ifdef Q_OS_LINUX
    std::unique_ptr<QSocketNotifier> socket;
#elif defined(Q_OS_MACOS)
    hid_device *device = nullptr;
#elif defined(Q_OS_WIN)
    bool registered = false;
#endif
};

SpaceMouse::SpaceMouse(QObject *parent)
    : QObject(parent), input_(std::make_unique<Input>())
{
    input_->frames.setTimerType(Qt::PreciseTimer);
    input_->frames.setInterval(8);
    input_->reconnect.setInterval(2200);
    connect(&input_->frames, &QTimer::timeout, this, &SpaceMouse::tick);
    connect(&input_->reconnect, &QTimer::timeout, this, &SpaceMouse::connectDevice);
}

SpaceMouse::~SpaceMouse()
{
#ifdef Q_OS_WIN
    if (input_->registered) {
        RAWINPUTDEVICE device{0x01, 0x08, RIDEV_REMOVE, nullptr};
        RegisterRawInputDevices(&device, 1, sizeof(device));
        qApp->removeNativeEventFilter(this);
    }
#elif defined(Q_OS_MACOS)
    if (input_->device)
        hid_close(input_->device);
    hid_exit();
#elif defined(Q_OS_LINUX)
    if (input_->socket) {
        input_->socket.reset();
        spnav_close();
    }
#endif
}

void SpaceMouse::start(WId window)
{
#ifdef Q_OS_WIN
    RAWINPUTDEVICE device{0x01, 0x08, RIDEV_DEVNOTIFY, reinterpret_cast<HWND>(window)};
    input_->registered = RegisterRawInputDevices(&device, 1, sizeof(device));
    if (input_->registered)
        qApp->installNativeEventFilter(this);
#else
    Q_UNUSED(window);
#ifdef Q_OS_MACOS
    if (hid_init() != 0)
        return;
#endif
    connectDevice();
    input_->reconnect.start();
#endif
}

bool SpaceMouse::focused() const
{
    return qApp->applicationState() == Qt::ApplicationActive
        && qApp->activeWindow() == qobject_cast<QWidget *>(parent());
}

void SpaceMouse::readAxes(QVector3D values, bool rotation)
{
    auto &age = rotation ? input_->rotationAge : input_->translationAge;
    auto &target = rotation ? input_->rotation : input_->translation;
    target = focused() ? normalizedMotion(values) : QVector3D{};
    age.start();
    if (!target.isNull() && !input_->frames.isActive())
        input_->frames.start();
}

void SpaceMouse::readButtons(unsigned buttons)
{
    const unsigned pressed = buttons & ~input_->buttons;
    input_->buttons = buttons;
    if (focused() && button) {
        for (unsigned i = 0; i < 32; ++i)
            if (pressed & (1u << i))
                button(int(i));
    }
}

void SpaceMouse::readReport(const unsigned char *data, std::size_t size)
{
    if (!size)
        return;
    const auto axes = [&](std::size_t at) {
        // HID X points right, negative Z points up, and Y points toward the viewer.
        return QVector3D(qFromLittleEndian<qint16>(data + at),
                         -qFromLittleEndian<qint16>(data + at + 4),
                         qFromLittleEndian<qint16>(data + at + 2));
    };
    if (data[0] == 1 && size >= 7) {
        readAxes(axes(1), false);
        if (size >= 13)
            readAxes(axes(7), true);
    } else if (data[0] == 2 && size >= 7) {
        readAxes(axes(1), true);
    } else if (data[0] == 3 && size >= 2) {
        unsigned buttons = 0;
        for (std::size_t i = 1; i < std::min<std::size_t>(size, 5); ++i)
            buttons |= unsigned(data[i]) << (8 * (i - 1));
        readButtons(buttons);
    }
}

bool SpaceMouse::nativeEventFilter(const QByteArray &, void *event, qintptr *)
{
#ifdef Q_OS_WIN
    const auto *message = static_cast<const MSG *>(event);
    if (message->message == WM_INPUT_DEVICE_CHANGE && message->wParam == GIDC_REMOVAL) {
        input_->translation = input_->rotation = {};
        input_->buttons = 0;
    }
    if (message->message != WM_INPUT || !focused())
        return false;
    const auto handle = reinterpret_cast<HRAWINPUT>(message->lParam);
    UINT size = 0;
    constexpr auto rawOffset = offsetof(RAWINPUT, data.hid.bRawData);
    if (GetRawInputData(handle, RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER)) != 0
        || size < rawOffset || size > 65536)
        return false;
    QByteArray bytes(qsizetype(size), Qt::Uninitialized);
    if (GetRawInputData(handle, RID_INPUT, bytes.data(), &size, sizeof(RAWINPUTHEADER)) != size)
        return false;
    const auto &raw = *reinterpret_cast<const RAWINPUT *>(bytes.constData());
    if (raw.header.dwType != RIM_TYPEHID)
        return false;
    RID_DEVICE_INFO info{};
    info.cbSize = sizeof(info);
    UINT length = sizeof(info);
    if (GetRawInputDeviceInfoW(raw.header.hDevice, RIDI_DEVICEINFO, &info, &length) == UINT(-1)
        || !supportedVendor(info.hid.dwVendorId))
        return false;
    const auto &data = raw.data.hid;
    if (data.dwSizeHid && std::size_t(data.dwSizeHid) * data.dwCount <= size - rawOffset) {
        for (DWORD i = 0; i < data.dwCount; ++i)
            readReport(data.bRawData + std::size_t(i) * data.dwSizeHid, data.dwSizeHid);
    }
#else
    Q_UNUSED(event);
#endif
    return false;
}

void SpaceMouse::connectDevice()
{
#ifdef Q_OS_LINUX
    if (input_->socket || spnav_open() < 0)
        return;
    input_->socket = std::make_unique<QSocketNotifier>(spnav_fd(), QSocketNotifier::Read, this);
    connect(input_->socket.get(), &QSocketNotifier::activated, this, [this] {
        pollfd socket{spnav_fd(), POLLIN, 0};
        if (poll(&socket, 1, 0) > 0 && (socket.revents & (POLLERR | POLLHUP | POLLNVAL))) {
            input_->socket.reset();
            spnav_close();
            input_->translation = input_->rotation = {};
            input_->buttons = 0;
            return;
        }
        spnav_event event;
        while (spnav_poll_event(&event) > 0) {
            if (event.type == SPNAV_EVENT_MOTION) {
                const auto &m = event.motion;
                readAxes({float(m.x), float(m.y), float(-m.z)}, false);
                // Reflecting the depth axis reverses the two perpendicular rotations.
                readAxes({float(-m.rx), float(-m.ry), float(m.rz)}, true);
            } else if (event.type == SPNAV_EVENT_BUTTON && event.button.bnum >= 0 && event.button.bnum < 32) {
                const unsigned mask = 1u << event.button.bnum;
                readButtons(event.button.press ? input_->buttons | mask : input_->buttons & ~mask);
            }
        }
    });
#elif defined(Q_OS_MACOS)
    if (input_->device)
        return;
    auto *devices = hid_enumerate(0, 0);
    for (const auto *info = devices; info; info = info->next) {
        if (supportedVendor(info->vendor_id) && info->usage_page == 0x01 && info->usage == 0x08) {
            input_->device = hid_open_path(info->path);
            if (input_->device)
                break;
        }
    }
    hid_free_enumeration(devices);
    if (input_->device)
        input_->frames.start();
#endif
}

void SpaceMouse::tick()
{
#ifdef Q_OS_MACOS
    if (input_->device) {
        unsigned char data[64];
        for (int i = 0; i < 32; ++i) {
            const int size = hid_read_timeout(input_->device, data, sizeof(data), 0);
            if (size < 0) {
                hid_close(input_->device);
                input_->device = nullptr;
                input_->translation = input_->rotation = {};
                input_->buttons = 0;
                break;
            }
            if (size == 0)
                break;
            readReport(data, std::size_t(size));
        }
    }
#endif
    const bool hasFocus = focused();
    if (!hasFocus || (input_->translationAge.isValid() && input_->translationAge.elapsed() > 110))
        input_->translation = {};
    if (!hasFocus || (input_->rotationAge.isValid() && input_->rotationAge.elapsed() > 110))
        input_->rotation = {};
    if (input_->translation != input_->lastTranslation || input_->rotation != input_->lastRotation) {
        input_->lastTranslation = input_->translation;
        input_->lastRotation = input_->rotation;
        if (motion)
            motion(input_->translation * 0.6f, input_->rotation * 48.0f);
    }
    if (input_->translation.isNull() && input_->rotation.isNull()) {
#ifdef Q_OS_MACOS
        if (!input_->device)
#endif
            input_->frames.stop();
    }
}

}
