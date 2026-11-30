#ifndef DEVICE_DISCOVERY_H
#define DEVICE_DISCOVERY_H

#include <QHostAddress>
#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QUdpSocket>

struct DeviceInfo
{
    QString id;
    QString name;
    QHostAddress address;
    quint16 tcpPort = 0;
    QString platform;
};

class DeviceDiscovery : public QObject
{
    Q_OBJECT

public:
    explicit DeviceDiscovery(QObject *parent = nullptr);

    void start();
    void stop();
    QList<DeviceInfo> devices() const;
    QString deviceId() const;

public slots:
    void sendAnnouncement();

signals:
    void devicesChanged();
    void statusMessage(const QString &message);

private slots:
    void readPendingDatagrams();
    void expireDevices();

private:
    void broadcastTo(const QHostAddress &address);

    QUdpSocket m_socket;
    QTimer m_announceTimer;
    QTimer m_expiryTimer;
    QList<DeviceInfo> m_devices;
    QHash<QString, qint64> m_lastSeen;
    QString m_deviceId;
    QString m_deviceName;
    bool m_running = false;
};

#endif