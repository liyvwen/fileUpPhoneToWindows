#include "TransferClient.h"

#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>

namespace {
const qint64 MaximumFileSize = 2LL * 1024 * 1024 * 1024;
const qint64 MaximumQueuedBytes = 1024 * 1024;
const qint64 ChunkSize = 256 * 1024;
}

TransferClient::TransferClient(QObject *parent)
    : QObject(parent),
      m_file(this),
      m_timeout(new QTimer(this))
{
    m_timeout->setSingleShot(true);
    m_timeout->setInterval(30000);
    connect(m_timeout, &QTimer::timeout, this, [this]() {
        if (m_state != Idle)
            fail(tr("连接或传输超时"));
    });
    connect(&m_socket, &QTcpSocket::connected, this, &TransferClient::connected);
    connect(&m_socket, &QTcpSocket::readyRead, this, &TransferClient::readPendingData);
    connect(&m_socket, &QTcpSocket::bytesWritten, this, [this](qint64) {
        if (m_state == Sending) {
            m_timeout->start(60000);
            pumpFile();
        }
    });
    connect(&m_socket, &QTcpSocket::disconnected, this, &TransferClient::handleDisconnected);
    connect(&m_socket, &QAbstractSocket::errorOccurred,
            this, [this](QAbstractSocket::SocketError) {
        if (m_state != Idle)
            fail(m_socket.errorString());
    });
}

bool TransferClient::isBusy() const
{
    return m_state != Idle;
}

bool TransferClient::sendFile(const QString &address, quint16 port,
                              const QString &filePath)
{
    if (isBusy()) {
        emit failed(tr("当前已有传输任务"));
        return false;
    }

    QHostAddress hostAddress;
    if (!hostAddress.setAddress(address)) {
        emit failed(tr("IP 地址无效"));
        return false;
    }

    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile()) {
        emit failed(tr("无法打开待发送文件"));
        return false;
    }
    m_file.setFileName(info.absoluteFilePath());
    if (!m_file.open(QIODevice::ReadOnly)) {
        emit failed(tr("无法打开待发送文件：%1").arg(m_file.errorString()));
        return false;
    }

    m_totalSize = m_file.size();
    if (m_totalSize < 0 || m_totalSize > MaximumFileSize) {
        m_file.close();
        emit failed(tr("文件超过 2 GiB 限制"));
        return false;
    }

    m_filePath = info.absoluteFilePath();
    m_responseBuffer.clear();
    m_pendingWrite.clear();
    m_queuedBytes = 0;
    m_state = Connecting;
    m_socket.connectToHost(hostAddress, port);
    m_timeout->start();
    emit statusMessage(tr("正在连接 %1:%2").arg(address).arg(port));
    return true;
}

void TransferClient::cancel()
{
    if (m_state == Idle)
        return;
    fail(tr("传输已取消"));
}

void TransferClient::connected()
{
    if (m_state != Connecting)
        return;

    m_state = AwaitingAccept;
    m_timeout->start();
    QJsonObject offer;
    offer.insert(QStringLiteral("type"), QStringLiteral("offer"));
    offer.insert(QStringLiteral("name"), QFileInfo(m_filePath).fileName());
    offer.insert(QStringLiteral("size"), static_cast<double>(m_totalSize));
    if (m_socket.write(QJsonDocument(offer).toJson(QJsonDocument::Compact) + '\n') < 0) {
        fail(m_socket.errorString());
        return;
    }
    emit statusMessage(tr("等待接收方确认：%1").arg(QFileInfo(m_filePath).fileName()));
}

void TransferClient::readPendingData()
{
    m_responseBuffer.append(m_socket.readAll());
    if (m_responseBuffer.size() > 4096) {
        fail(tr("接收方响应超过 4096 字节"));
        return;
    }

    int newline = -1;
    while ((newline = m_responseBuffer.indexOf('\n')) >= 0) {
        QByteArray line = m_responseBuffer.left(newline);
        m_responseBuffer.remove(0, newline + 1);
        if (line.endsWith('\r'))
            line.chop(1);
        parseResponseLine(line);
        if (m_state == Idle)
            return;
    }
}

void TransferClient::parseResponseLine(const QByteArray &line)
{
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(line, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        fail(tr("接收方响应格式无效"));
        return;
    }

    const QJsonObject object = document.object();
    const QString type = object.value(QStringLiteral("type")).toString();
    if (m_state == AwaitingAccept) {
        if (type == QStringLiteral("reject")) {
            fail(tr("接收方拒绝：%1").arg(object.value(QStringLiteral("reason")).toString()));
            return;
        }
        if (type != QStringLiteral("accept")) {
            fail(tr("接收方响应不是 accept"));
            return;
        }
        m_timeout->stop();
        m_state = Sending;
        m_timeout->start(60000);
        emit statusMessage(tr("接收方已确认，开始发送"));
        sendNextChunk();
        return;
    }

    if (m_state == AwaitingDone) {
        if (type != QStringLiteral("done")) {
            fail(tr("接收方未确认文件保存完成"));
            return;
        }
        const QString completedPath = m_filePath;
        reset();
        emit progress(1, 1);
        emit finished(completedPath);
        emit statusMessage(tr("发送完成：%1").arg(completedPath));
    }
}

void TransferClient::pumpFile()
{
    if (m_state == Sending)
        sendNextChunk();
}

void TransferClient::sendNextChunk()
{
    if (m_state != Sending)
        return;

    while (m_socket.bytesToWrite() < MaximumQueuedBytes) {
        if (!m_pendingWrite.isEmpty()) {
            const qint64 written = m_socket.write(m_pendingWrite);
            if (written < 0) {
                fail(m_socket.errorString());
                return;
            }
            if (written == 0)
                return;
            m_pendingWrite.remove(0, static_cast<int>(written));
            continue;
        }

        if (m_queuedBytes >= m_totalSize) {
            if (m_socket.bytesToWrite() == 0) {
                m_state = AwaitingDone;
                m_timeout->start();
            }
            return;
        }

        const QByteArray chunk = m_file.read(qMin<qint64>(ChunkSize,
                                                          m_totalSize - m_queuedBytes));
        if (chunk.isEmpty()) {
            fail(tr("读取待发送文件失败"));
            return;
        }
        m_queuedBytes += chunk.size();
        emit progress(m_queuedBytes, m_totalSize);
        m_pendingWrite = chunk;
    }
}

void TransferClient::handleDisconnected()
{
    if (m_state != Idle)
        fail(tr("连接在传输完成前断开"));
}

void TransferClient::fail(const QString &message)
{
    if (m_state == Idle)
        return;
    reset();
    emit failed(message);
    emit statusMessage(message);
}

void TransferClient::reset()
{
    m_timeout->stop();
    m_state = Idle;
    m_file.close();
    m_socket.abort();
    m_responseBuffer.clear();
    m_pendingWrite.clear();
    m_totalSize = 0;
    m_queuedBytes = 0;
    m_filePath.clear();
}