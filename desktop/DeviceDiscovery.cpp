#include "DeviceDiscovery.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QHostInfo>
#include <QNetworkInterface>
#include <QUuid>

namespace {
const quint16 DiscoveryPort = 8887;
const int AnnouncementIntervalMs = 3000;
const int DeviceExpiryMs = 12000;
}

DeviceDiscovery::DeviceDiscovery(QObject *parent)
    : QObject(parent),
      m_deviceId(QUuid::createUuid().toString(QUuid::WithoutBraces)),
      m_deviceName(QHostInfo::localHostName())
{
    connect(&m_socket, &QUdpSocket::readyRead,
            this, &DeviceDiscovery::readPendingDatagrams);
    connect(&m_announceTimer, &QTimer::timeout,
            this, &DeviceDiscovery::sendAnnouncement);
    connect(&m_expiryTimer, &QTimer::timeout,
            this, &DeviceDiscovery::expireDevices);

    m_announceTimer.setInterval(AnnouncementIntervalMs);
    m_expiryTimer.setInterval(1000);
}

void DeviceDiscovery::start()
{
    if (m_running)
        return;

    const bool bound = m_socket.bind(QHostAddress::AnyIPv4, DiscoveryPort,
                                     QUdpSocket::ShareAddress |
                                         QUdpSocket::ReuseAddressHint);
    if (!bound) {
        emit statusMessage(tr("设备发现启动失败：%1").arg(m_socket.errorString()));
        return;
    }

    m_running = true;
    m_announceTimer.start();
    m_expiryTimer.start();
    sendAnnouncement();
    emit statusMessage(tr("设备发现已启动（UDP %1）").arg(DiscoveryPort));
}

void DeviceDiscovery::stop()
{
    m_announceTimer.stop();
    m_expiryTimer.stop();
    m_socket.close();
    m_running = false;
    m_devices.clear();
    m_lastSeen.clear();
    emit devicesChanged();
}

QList<DeviceInfo> DeviceDiscovery::devices() const
{
    return m_devices;
}

QString DeviceDiscovery::deviceId() const
{
    return m_deviceId;
}

void DeviceDiscovery::sendAnnouncement()
{
    if (!m_running)
        return;

    broadcastTo(QHostAddress::Broadcast);

    const QList<QNetworkInterface> interfaces = QNetworkInterface::allInterfaces();
    for (const QNetworkInterface &interface : interfaces) {
        if (!(interface.flags() & QNetworkInterface::IsUp) ||
            !(interface.flags() & QNetworkInterface::IsRunning) ||
            (interface.flags() & QNetworkInterface::IsLoopBack)) {
            continue;
        }

        const QList<QNetworkAddressEntry> entries = interface.addressEntries();
        for (const QNetworkAddressEntry &entry : entries) {
            if (entry.ip().protocol() != QAbstractSocket::IPv4Protocol)
                continue;
            if (!entry.broadcast().isNull() &&
                entry.broadcast() != QHostAddress::Broadcast) {
                broadcastTo(entry.broadcast());
            }
        }
    }

}

void DeviceDiscovery::broadcastTo(const QHostAddress &address)
{
    if (!m_running)
        return;

    QJsonObject announcement;
    announcement.insert(QStringLiteral("type"), QStringLiteral("announce"));
    announcement.insert(QStringLiteral("protocol"), 1);
    announcement.insert(QStringLiteral("deviceId"), m_deviceId);
    announcement.insert(QStringLiteral("name"), m_deviceName);
    announcement.insert(QStringLiteral("platform"), QStringLiteral("windows"));
    announcement.insert(QStringLiteral("tcpPort"), 8888);
    const QByteArray payload = QJsonDocument(announcement).toJson(QJsonDocument::Compact);
    const qint64 written = m_socket.writeDatagram(payload, address, DiscoveryPort);
    if (written < 0)
        emit statusMessage(tr("设备广播失败：%1").arg(m_socket.errorString()));
}

void DeviceDiscovery::readPendingDatagrams()
{
    while (m_socket.hasPendingDatagrams()) {
        QByteArray datagram;
        datagram.resize(static_cast<int>(m_socket.pendingDatagramSize()));
        QHostAddress senderAddress;
        quint16 senderPort = 0;
        if (m_socket.readDatagram(datagram.data(), datagram.size(),
                                  &senderAddress, &senderPort) < 0) {
            emit statusMessage(tr("读取设备公告失败：%1").arg(m_socket.errorString()));
            continue;
        }
        Q_UNUSED(senderPort)

        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(datagram, &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject())
            continue;

        const QJsonObject object = document.object();
        const QString id = object.value(QStringLiteral("deviceId")).toString();
        const QString name = object.value(QStringLiteral("name")).toString();
        const QString type = object.value(QStringLiteral("type")).toString();
        const QString platform = object.value(QStringLiteral("platform")).toString();
        const int protocol = object.value(QStringLiteral("protocol")).toInt(-1);
        const int port = object.value(QStringLiteral("tcpPort")).toInt(-1);
        if (type != QStringLiteral("announce") || protocol != 1 ||
            id.isEmpty() || id == m_deviceId || name.isEmpty() ||
            port <= 0 || port > 65535) {
            continue;
        }

        bool updated = false;
        for (DeviceInfo &device : m_devices) {
            if (device.id == id) {
                updated = device.name != name || device.address != senderAddress ||
                          device.tcpPort != static_cast<quint16>(port) ||
                          device.platform != platform;
                device.name = name;
                device.address = senderAddress;
                device.tcpPort = static_cast<quint16>(port);
                device.platform = platform;
                break;
            }
        }
        if (m_lastSeen.value(id, 0) == 0) {
            DeviceInfo device;
            device.id = id;
            device.name = name;
            device.address = senderAddress;
            device.tcpPort = static_cast<quint16>(port);
            device.platform = platform;
            m_devices.append(device);
            updated = true;
        }
        m_lastSeen.insert(id, QDateTime::currentMSecsSinceEpoch());
        if (updated)
            emit devicesChanged();
    }
}

void DeviceDiscovery::expireDevices()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    bool changed = false;
    for (int i = m_devices.size() - 1; i >= 0; --i) {
        const QString id = m_devices.at(i).id;
        if (now - m_lastSeen.value(id, 0) > DeviceExpiryMs) {
            m_devices.removeAt(i);
            m_lastSeen.remove(id);
            changed = true;
        }
    }
    if (changed)
        emit devicesChanged();
}