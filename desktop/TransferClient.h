#ifndef TRANSFER_CLIENT_H
#define TRANSFER_CLIENT_H

#include <QFile>
#include <QObject>
#include <QTcpSocket>

class QTimer;

class TransferClient : public QObject
{
    Q_OBJECT

public:
    explicit TransferClient(QObject *parent = nullptr);

    bool isBusy() const;
    bool sendFile(const QString &address, quint16 port, const QString &filePath);
    void cancel();

signals:
    void statusMessage(const QString &message);
    void progress(qint64 sent, qint64 total);
    void finished(const QString &filePath);
    void failed(const QString &message);

private slots:
    void connected();
    void readPendingData();
    void pumpFile();
    void handleDisconnected();

private:
    enum State {
        Idle,
        Connecting,
        AwaitingAccept,
        Sending,
        AwaitingDone
    };

    void fail(const QString &message);
    void reset();
    void sendNextChunk();
    void parseResponseLine(const QByteArray &line);

    QTcpSocket m_socket;
    QFile m_file;
    QTimer *m_timeout = nullptr;
    State m_state = Idle;
    QByteArray m_responseBuffer;
    QByteArray m_pendingWrite;
    qint64 m_totalSize = 0;
    qint64 m_queuedBytes = 0;
    QString m_filePath;
};

#endif