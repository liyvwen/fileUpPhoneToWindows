#ifndef MAIN_WINDOW_H
#define MAIN_WINDOW_H

#include <QMainWindow>

namespace Ui {
class MainWindow;
}

class DeviceDiscovery;
class TransferClient;
class TransferServer;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

private slots:
    void refreshDevices();
    void chooseSaveDirectory();
    void chooseAndSendFile();
    void handleIncomingOffer(quint64 transferId, const QString &address,
                             const QString &fileName, qint64 fileSize);
    void updateProgress(qint64 current, qint64 total);
    void appendStatus(const QString &message);
    void cancelSending();

private:
    QString selectedAddress(quint16 *port) const;
    void setTransferBusy(bool busy);
    void updateLocalAddress();

    Ui::MainWindow *ui = nullptr;
    DeviceDiscovery *m_discovery = nullptr;
    TransferServer *m_server = nullptr;
    TransferClient *m_client = nullptr;
};

#endif
