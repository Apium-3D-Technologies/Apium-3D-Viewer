#include "spacemouse.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QHash>
#include <QSocketNotifier>
#include <QTimer>
#include <QtEndian>
#include <QWidget>
#include <algorithm>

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

}

struct SpaceMouse::Input {
    QTimer reconnect;
    unsigned buttons = 0;
#ifdef Q_OS_LINUX
    std::unique_ptr<QSocketNotifier> socket;
#elif defined(Q_OS_MACOS)
    hid_device *device = nullptr;
    QTimer poll;
#elif defined(Q_OS_WIN)
    bool registered = false;
    QHash<HANDLE, bool> supportedDevices;
    QElapsedTimer lastMotion;
    bool legacy = false;
#endif
};

SpaceMouse::SpaceMouse(QObject *parent)
    : QObject(parent), input_(std::make_unique<Input>())
{
#ifdef Q_OS_MACOS
    input_->poll.setTimerType(Qt::PreciseTimer);
    input_->poll.setInterval(8);
    connect(&input_->poll, &QTimer::timeout, this, &SpaceMouse::pollDevice);
#endif
    input_->reconnect.setInterval(2200);
    connect(&input_->reconnect, &QTimer::timeout, this, &SpaceMouse::connectDevice);
    parent->installEventFilter(this);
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

bool SpaceMouse::eventFilter(QObject *, QEvent *event)
{
    if (event->type() == QEvent::WindowDeactivate) {
#ifdef Q_OS_WIN
        input_->lastMotion.invalidate();
#endif
        if (motionCancelled)
            motionCancelled();
    }
    return false;
}

void SpaceMouse::setLegacyMode(bool enabled)
{
#ifdef Q_OS_WIN
    input_->legacy = enabled;
    input_->lastMotion.invalidate();
#else
    Q_UNUSED(enabled);
#endif
}

void SpaceMouse::readMotion(QVector3D translation, QVector3D rotation)
{
    if (motion && (!translation.isNull() || !rotation.isNull()) && focused()) {
#ifdef Q_OS_WIN
        if (translation.lengthSquared() + rotation.lengthSquared() >= 144)
            input_->lastMotion.start();
#endif
        motion(translation / 350.0f, rotation / 350.0f);
    }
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
        return QVector3D(qFromLittleEndian<qint16>(data + at),
                         qFromLittleEndian<qint16>(data + at + 2),
                         qFromLittleEndian<qint16>(data + at + 4));
    };
    const auto rotation = [](QVector3D raw) { return QVector3D(raw.x(), -raw.z(), raw.y()); };
    if (data[0] == 1 && size >= 7) {
        const auto raw = axes(1);
        readMotion({-raw.x(), raw.z(), raw.y()}, size >= 13 ? rotation(axes(7)) : QVector3D{});
    } else if (data[0] == 2 && size >= 7) {
        readMotion({}, rotation(axes(1)));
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
    if (message->message == WM_INPUT_DEVICE_CHANGE && message->wParam == GIDC_REMOVAL
        && input_->supportedDevices.take(reinterpret_cast<HANDLE>(message->lParam))) {
        input_->buttons = 0;
        input_->lastMotion.invalidate();
        if (motionCancelled)
            motionCancelled();
    }
    // Older drivers can emit a wheel message that Windows identifies as hardware input.
    if (message->message == WM_MOUSEWHEEL && input_->lastMotion.isValid()
        && input_->lastMotion.elapsed() < (input_->legacy ? 90 : 50) && focused()) {
        INPUT_MESSAGE_SOURCE source{};
        if (input_->legacy || (GetCurrentInputMessageSource(&source)
            && (source.originId == IMO_INJECTED || source.originId == IMO_SYSTEM)))
            return true;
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
    auto device = input_->supportedDevices.constFind(raw.header.hDevice);
    if (device == input_->supportedDevices.cend()) {
        RID_DEVICE_INFO info{};
        info.cbSize = sizeof(info);
        UINT length = sizeof(info);
        if (GetRawInputDeviceInfoW(raw.header.hDevice, RIDI_DEVICEINFO, &info, &length) == UINT(-1))
            return false;
        device = input_->supportedDevices.insert(raw.header.hDevice, supportedVendor(info.hid.dwVendorId));
    }
    if (!*device)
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
            input_->buttons = 0;
            if (motionCancelled)
                motionCancelled();
            return;
        }
        spnav_event event;
        while (spnav_poll_event(&event) > 0) {
            if (event.type == SPNAV_EVENT_MOTION) {
                const auto &m = event.motion;
                // libspnav already maps HID input to screen axes.
                readMotion({float(-m.x), float(-m.y), float(-m.z)}, {float(-m.rx), float(-m.ry), float(m.rz)});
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
        input_->poll.start();
#endif
}

void SpaceMouse::pollDevice()
{
#ifdef Q_OS_MACOS
    if (input_->device) {
        unsigned char data[64];
        for (int i = 0; i < 32; ++i) {
            const int size = hid_read_timeout(input_->device, data, sizeof(data), 0);
            if (size < 0) {
                hid_close(input_->device);
                input_->device = nullptr;
                input_->poll.stop();
                input_->buttons = 0;
                if (motionCancelled)
                    motionCancelled();
                break;
            }
            if (size == 0)
                break;
            readReport(data, std::size_t(size));
        }
    }
#endif
}

}
