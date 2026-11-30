#include "TransferServer.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStorageInfo>
#include <QTimer>

const qint64 TransferServer::MaximumFileSize = 2LL * 1024 * 1024 * 1024;

TransferServer::TransferServer(QObject *parent)
    : QObject(parent),
      m_saveDirectory(QDir::homePath())
{
    connect(&m_server, &QTcpServer::newConnection, this, [this]() {
        while (m_server.hasPendingConnections()) {
            QTcpSocket *socket = m_server.nextPendingConnection();
            if (!socket)
                continue;

            socket->setReadBufferSize(512 * 1024);
            Session *session = new Session;
            session->id = m_nextTransferId++;
            session->timeout = new QTimer(socket);
            session->timeout->setSingleShot(true);
            session->timeout->setInterval(30000);
            m_sessions.insert(socket, session);
            m_transferSockets.insert(session->id, socket);

            connect(socket, &QTcpSocket::readyRead, this,
                    [this, socket]() { handleReadyRead(socket); });
            connect(socket, &QTcpSocket::disconnected, this, [this, socket]() {
                closeSession(socket);
                socket->deleteLater();
            });
            connect(socket, &QAbstractSocket::errorOccurred,
                    this, [this, socket](QAbstractSocket::SocketError) {
                if (m_sessions.contains(socket))
                    closeSession(socket, socket->errorString());
            });
            connect(session->timeout, &QTimer::timeout, this, [this, socket]() {
                if (m_sessions.contains(socket))
                    closeSession(socket, tr("连接超时"));
            });
            session->timeout->start();
        }
    });
}

TransferServer::~TransferServer()
{
    stop();
}

bool TransferServer::start()
{
    if (m_server.isListening())
        return true;

    if (!m_server.listen(QHostAddress::AnyIPv4, 8888)) {
        emit statusMessage(tr("接收服务启动失败：%1").arg(m_server.errorString()));
        return false;
    }

    emit listeningChanged(true);
    emit statusMessage(tr("电脑接收服务已启动（TCP 8888）"));
    return true;
}

void TransferServer::stop()
{
    m_server.close();
    const QList<QTcpSocket *> sockets = m_sessions.keys();
    for (QTcpSocket *socket : sockets)
        closeSession(socket);
    emit listeningChanged(false);
}

bool TransferServer::isListening() const
{
    return m_server.isListening();
}

quint16 TransferServer::port() const
{
    return 8888;
}

void TransferServer::setSaveDirectory(const QString &directory)
{
    if (QDir(directory).exists())
        m_saveDirectory = QDir(directory).absolutePath();
}

QString TransferServer::saveDirectory() const
{
    return m_saveDirectory;
}

void TransferServer::decide(quint64 transferId, bool accept, const QString &targetPath)
{
    QTcpSocket *socket = m_transferSockets.value(transferId, nullptr);
    Session *session = m_sessions.value(socket, nullptr);
    if (!socket || !session || session->state != AwaitingDecision)
        return;

    if (!accept) {
        QJsonObject response;
        response.insert(QStringLiteral("type"), QStringLiteral("reject"));
        response.insert(QStringLiteral("reason"), QStringLiteral("用户拒绝"));
        socket->write(QJsonDocument(response).toJson(QJsonDocument::Compact) + '\n');
        socket->disconnectFromHost();
        return;
    }

    const QString destination = targetPath.isEmpty()
                                    ? QDir(m_saveDirectory).filePath(session->fileName)
                                    : targetPath;
    const QStorageInfo storage(QFileInfo(destination).absolutePath());
    if (storage.isValid() && storage.isReady() &&
        storage.bytesAvailable() < session->fileSize) {
        QJsonObject response;
        response.insert(QStringLiteral("type"), QStringLiteral("reject"));
        response.insert(QStringLiteral("reason"), QStringLiteral("磁盘空间不足"));
        socket->write(QJsonDocument(response).toJson(QJsonDocument::Compact) + '\n');
        emit transferError(tr("磁盘空间不足，无法接收：%1").arg(session->fileName));
        socket->disconnectFromHost();
        return;
    }

    session->file = new QSaveFile(destination, socket);
    if (!session->file->open(QIODevice::WriteOnly)) {
        const QString reason = session->file->errorString();
        delete session->file;
        session->file = nullptr;
        QJsonObject response;
        response.insert(QStringLiteral("type"), QStringLiteral("reject"));
        response.insert(QStringLiteral("reason"), reason);
        socket->write(QJsonDocument(response).toJson(QJsonDocument::Compact) + '\n');
        emit transferError(tr("无法创建接收文件：%1").arg(reason));
        socket->disconnectFromHost();
        return;
    }

    session->state = Receiving;
    session->timeout->setInterval(60000);
    session->timeout->start();
    QJsonObject response;
    response.insert(QStringLiteral("type"), QStringLiteral("accept"));
    socket->write(QJsonDocument(response).toJson(QJsonDocument::Compact) + '\n');
    emit statusMessage(tr("开始接收：%1").arg(session->fileName));

    if (session->fileSize == 0)
        completeTransfer(socket, *session);
}

void TransferServer::handleReadyRead(QTcpSocket *socket)
{
    Session *session = m_sessions.value(socket, nullptr);
    if (!session)
        return;

    session->timeout->start();
    if (session->state == AwaitingHeader) {
        session->headerBuffer.append(socket->readAll());
        const int newline = session->headerBuffer.indexOf('\n');
        if (newline < 0) {
            if (session->headerBuffer.size() > 4096)
                closeSession(socket, tr("传输头超过 4096 字节"));
            return;
        }
        if (newline > 4096 || newline + 1 != session->headerBuffer.size()) {
            closeSession(socket, tr("传输头格式错误或在确认前收到文件内容"));
            return;
        }
        QByteArray line = session->headerBuffer.left(newline);
        if (line.endsWith('\r'))
            line.chop(1);
        session->headerBuffer = line;
        handleHeader(socket, *session);
        if (!m_sessions.contains(socket))
            return;
        return;
    }

    if (session->state == AwaitingDecision) {
        if (socket->bytesAvailable() > 0)
            closeSession(socket, tr("发送方在接收确认前发送了文件内容"));
        return;
    }

    receiveFileData(socket, *session);
}

void TransferServer::handleHeader(QTcpSocket *socket, Session &session)
{
    const QByteArray line = session.headerBuffer;
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(line, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        closeSession(socket, tr("无法解析传输请求"));
        return;
    }

    const QJsonObject object = document.object();
    const QString type = object.value(QStringLiteral("type")).toString();
    const QString fileName = object.value(QStringLiteral("name")).toString();
    const QJsonValue sizeValue = object.value(QStringLiteral("size"));
    const double sizeNumber = sizeValue.toDouble(-1);
    if (type != QStringLiteral("offer") || !isSafeFileName(fileName) ||
        !sizeValue.isDouble() || sizeNumber < 0 ||
        sizeNumber > static_cast<double>(MaximumFileSize) ||
        sizeNumber != static_cast<double>(static_cast<qint64>(sizeNumber))) {
        closeSession(socket, tr("文件信息无效或超过 2 GiB 限制"));
        return;
    }

    session.fileName = fileName;
    session.fileSize = static_cast<qint64>(sizeNumber);
    session.state = AwaitingDecision;
    session.timeout->setInterval(120000);
    session.timeout->start();
    emit incomingOffer(session.id, socket->peerAddress().toString(),
                       session.fileName, session.fileSize);
}

void TransferServer::receiveFileData(QTcpSocket *socket, Session &session)
{
    char buffer[256 * 1024];
    while (socket->bytesAvailable() > 0 && session.received < session.fileSize) {
        const qint64 remaining = session.fileSize - session.received;
        const qint64 amount = qMin<qint64>(sizeof(buffer),
                                           qMin<qint64>(remaining, socket->bytesAvailable()));
        const qint64 read = socket->read(buffer, amount);
        if (read <= 0)
            break;
        const qint64 written = session.file->write(buffer, read);
        if (written != read) {
            closeSession(socket, tr("写入文件失败：%1").arg(session.file->errorString()));
            return;
        }
        session.received += written;
        emit progress(session.id, session.received, session.fileSize);
    }

    if (session.received == session.fileSize)
        completeTransfer(socket, session);
}

void TransferServer::completeTransfer(QTcpSocket *socket, Session &session)
{
    if (socket->bytesAvailable() > 0) {
        closeSession(socket, tr("收到超出声明文件大小的数据"));
        return;
    }

    const QString filePath = session.file->fileName();
    if (!session.file->commit()) {
        closeSession(socket, tr("保存文件失败：%1").arg(session.file->errorString()));
        return;
    }

    session.file = nullptr;
    QJsonObject response;
    response.insert(QStringLiteral("type"), QStringLiteral("done"));
    socket->write(QJsonDocument(response).toJson(QJsonDocument::Compact) + '\n');
    socket->disconnectFromHost();
    emit transferFinished(filePath);
    emit statusMessage(tr("接收完成：%1").arg(filePath));
}

void TransferServer::closeSession(QTcpSocket *socket, const QString &error)
{
    Session *session = m_sessions.take(socket);
    if (!session)
        return;
    m_transferSockets.remove(session->id);
    if (session->file) {
        session->file->cancelWriting();
        session->file = nullptr;
    }
    if (session->timeout)
        session->timeout->stop();
    delete session;
    socket->abort();
    if (!error.isEmpty())
        emit transferError(error);
}

bool TransferServer::isSafeFileName(const QString &fileName) const
{
    if (fileName.isEmpty() || fileName == QStringLiteral(".") ||
        fileName == QStringLiteral("..") || fileName.size() > 255)
        return false;

    if (fileName.contains(QLatin1Char('/')) || fileName.contains(QLatin1Char('\\')) ||
        fileName.endsWith(QLatin1Char('.')) || fileName.endsWith(QLatin1Char(' ')))
        return false;

    for (QChar character : fileName) {
        if (character.unicode() < 32 ||
            QStringLiteral("<>:\"|?*").contains(character))
            return false;
    }
    return true;
}