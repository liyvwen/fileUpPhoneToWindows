#ifndef TRANSFER_SERVER_H
#define TRANSFER_SERVER_H

#include <QHash>
#include <QObject>
#include <QTcpServer>
#include <QTcpSocket>

class QSaveFile;
class QTimer;

class TransferServer : public QObject
{
    Q_OBJECT

public:
    explicit TransferServer(QObject *parent = nullptr);
    ~TransferServer() override;

    bool start();
    void stop();
    bool isListening() const;
    quint16 port() const;
    void setSaveDirectory(const QString &directory);
    QString saveDirectory() const;
    void decide(quint64 transferId, bool accept, const QString &targetPath = QString());

signals:
    void listeningChanged(bool listening);
    void statusMessage(const QString &message);
    void incomingOffer(quint64 transferId, const QString &address,
                       const QString &fileName, qint64 fileSize);
    void progress(quint64 transferId, qint64 received, qint64 total);
    void transferFinished(const QString &filePath);
    void transferError(const QString &message);

private:
    enum SessionState {
        AwaitingHeader,
        AwaitingDecision,
        Receiving
    };

    struct Session
    {
        quint64 id = 0;
        SessionState state = AwaitingHeader;
        QByteArray headerBuffer;
        QString fileName;
        qint64 fileSize = 0;
        qint64 received = 0;
        QSaveFile *file = nullptr;
        QTimer *timeout = nullptr;
    };

    void handleReadyRead(QTcpSocket *socket);
    void handleHeader(QTcpSocket *socket, Session &session);
    void receiveFileData(QTcpSocket *socket, Session &session);
    void completeTransfer(QTcpSocket *socket, Session &session);
    void closeSession(QTcpSocket *socket, const QString &error = QString());
    bool isSafeFileName(const QString &fileName) const;

    QTcpServer m_server;
    QHash<QTcpSocket *, Session *> m_sessions;
    QHash<quint64, QTcpSocket *> m_transferSockets;
    QString m_saveDirectory;
    quint64 m_nextTransferId = 1;
    static const qint64 MaximumFileSize;
};

#endif