#include "MainWindow.h"

#include "DeviceDiscovery.h"
#include "TransferClient.h"
#include "TransferServer.h"
#include "ui_MainWindow.h"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHostAddress>
#include <QListWidgetItem>
#include <QMessageBox>
#include <QNetworkInterface>
#include <QStandardPaths>

namespace {
QString formatSize(qint64 bytes)
{
    const QStringList units = {QStringLiteral("B"), QStringLiteral("KB"),
                               QStringLiteral("MB"), QStringLiteral("GB")};
    double size = static_cast<double>(bytes);
    int unit = 0;
    while (size >= 1024.0 && unit < units.size() - 1) {
        size /= 1024.0;
        ++unit;
    }
    return QStringLiteral("%1 %2").arg(QString::number(size, 'f', unit == 0 ? 0 : 1),
                                       units.at(unit));
}
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent),
      ui(new Ui::MainWindow),
      m_discovery(new DeviceDiscovery(this)),
      m_server(new TransferServer(this)),
      m_client(new TransferClient(this))
{
    ui->setupUi(this);

    QString initialDirectory = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (initialDirectory.isEmpty() || !QDir(initialDirectory).exists())
        initialDirectory = QDir::homePath();
    m_server->setSaveDirectory(initialDirectory);
    ui->saveDirectoryLabel->setText(tr("接收目录：%1").arg(m_server->saveDirectory()));

    connect(ui->refreshButton, &QPushButton::clicked,
            m_discovery, &DeviceDiscovery::sendAnnouncement);
    connect(ui->directoryButton, &QPushButton::clicked,
            this, &MainWindow::chooseSaveDirectory);
    connect(ui->sendButton, &QPushButton::clicked,
            this, &MainWindow::chooseAndSendFile);
    connect(ui->cancelButton, &QPushButton::clicked,
            this, &MainWindow::cancelSending);
    connect(m_discovery, &DeviceDiscovery::devicesChanged,
            this, &MainWindow::refreshDevices);
    connect(m_discovery, &DeviceDiscovery::statusMessage,
            this, &MainWindow::appendStatus);
    connect(m_server, &TransferServer::statusMessage,
            this, &MainWindow::appendStatus);
    connect(m_server, &TransferServer::transferError,
            this, &MainWindow::appendStatus);
    connect(m_server, &TransferServer::incomingOffer,
            this, &MainWindow::handleIncomingOffer);
    connect(m_server, &TransferServer::progress,
            this, [this](quint64, qint64 current, qint64 total) {
        updateProgress(current, total);
    });
    connect(m_server, &TransferServer::transferFinished,
            this, [this](const QString &filePath) {
        ui->progressBar->setValue(1000);
        appendStatus(tr("已保存：%1").arg(filePath));
    });
    connect(m_client, &TransferClient::statusMessage,
            this, &MainWindow::appendStatus);
    connect(m_client, &TransferClient::progress,
            this, &MainWindow::updateProgress);
    connect(m_client, &TransferClient::finished,
            this, [this](const QString &) {
        setTransferBusy(false);
        ui->progressBar->setValue(1000);
    });
    connect(m_client, &TransferClient::failed,
            this, [this](const QString &) {
        setTransferBusy(false);
        ui->progressBar->setValue(0);
    });

    updateLocalAddress();
    if (m_server->start())
        m_discovery->start();
}

MainWindow::~MainWindow()
{
    m_discovery->stop();
    m_server->stop();
    delete ui;
}

void MainWindow::updateLocalAddress()
{
    QStringList localAddresses;
    const QList<QNetworkInterface> interfaces = QNetworkInterface::allInterfaces();
    for (const QNetworkInterface &interface : interfaces) {
        if (!(interface.flags() & QNetworkInterface::IsUp) ||
            !(interface.flags() & QNetworkInterface::IsRunning) ||
            (interface.flags() & QNetworkInterface::IsLoopBack)) {
            continue;
        }
        for (const QNetworkAddressEntry &entry : interface.addressEntries()) {
            if (entry.ip().protocol() == QAbstractSocket::IPv4Protocol)
                localAddresses.append(entry.ip().toString());
        }
    }
    ui->localAddressLabel->setText(
        tr("本机 IPv4：%1").arg(localAddresses.isEmpty()
                                    ? tr("未检测到，请连接 Wi-Fi")
                                    : localAddresses.join(QStringLiteral("、"))));
}

void MainWindow::refreshDevices()
{
    const QString selectedId = ui->deviceList->currentItem()
                                   ? ui->deviceList->currentItem()->data(Qt::UserRole).toString()
                                   : QString();
    ui->deviceList->clear();

    const QList<DeviceInfo> devices = m_discovery->devices();
    for (const DeviceInfo &device : devices) {
        const QString platform = device.platform.isEmpty()
                                     ? QString()
                                     : QStringLiteral(" (%1)").arg(device.platform);
        QListWidgetItem *item = new QListWidgetItem(
            QStringLiteral("%1%2  —  %3:%4")
                .arg(device.name, platform, device.address.toString())
                .arg(device.tcpPort),
            ui->deviceList);
        item->setData(Qt::UserRole, device.id);
        item->setData(Qt::UserRole + 1, device.address.toString());
        item->setData(Qt::UserRole + 2, device.tcpPort);
        if (device.id == selectedId)
            ui->deviceList->setCurrentItem(item);
    }
}

void MainWindow::chooseSaveDirectory()
{
    const QString directory = QFileDialog::getExistingDirectory(
        this, tr("选择接收目录"), m_server->saveDirectory());
    if (directory.isEmpty())
        return;
    m_server->setSaveDirectory(directory);
    ui->saveDirectoryLabel->setText(tr("接收目录：%1").arg(m_server->saveDirectory()));
}

void MainWindow::chooseAndSendFile()
{
    if (m_client->isBusy()) {
        QMessageBox::information(this, tr("正在传输"), tr("请等待当前传输完成。"));
        return;
    }

    quint16 port = 8889;
    const QString address = selectedAddress(&port);
    if (address.isEmpty()) {
        QMessageBox::warning(this, tr("未选择设备"),
                             tr("请先选择在线设备，或输入对方的 IPv4 地址。"));
        return;
    }

    const QString filePath = QFileDialog::getOpenFileName(this, tr("选择要发送的文件"));
    if (filePath.isEmpty())
        return;

    ui->progressBar->setValue(0);
    setTransferBusy(true);
    if (!m_client->sendFile(address, port, filePath))
        setTransferBusy(false);
}

QString MainWindow::selectedAddress(quint16 *port) const
{
    QListWidgetItem *item = ui->deviceList->currentItem();
    if (item) {
        *port = static_cast<quint16>(item->data(Qt::UserRole + 2).toUInt());
        return item->data(Qt::UserRole + 1).toString();
    }

    const QString addressText = ui->manualAddressEdit->text().trimmed();
    QHostAddress address;
    if (address.setAddress(addressText) &&
        address.protocol() == QAbstractSocket::IPv4Protocol) {
        *port = 8889;
        return address.toString();
    }
    return QString();
}

void MainWindow::handleIncomingOffer(quint64 transferId, const QString &address,
                                     const QString &fileName, qint64 fileSize)
{
    QMessageBox messageBox(QMessageBox::Question, tr("收到文件"),
                           tr("来自 %1 的文件：\n%2\n大小：%3\n\n是否接收？")
                               .arg(address, fileName, formatSize(fileSize)),
                           QMessageBox::Yes | QMessageBox::No, this);
    messageBox.setButtonText(QMessageBox::Yes, tr("接收"));
    messageBox.setButtonText(QMessageBox::No, tr("拒绝"));

    if (messageBox.exec() != QMessageBox::Yes) {
        m_server->decide(transferId, false);
        appendStatus(tr("已拒绝来自 %1 的文件：%2").arg(address, fileName));
        return;
    }

    QString targetPath = QDir(m_server->saveDirectory()).filePath(fileName);
    if (QFileInfo::exists(targetPath)) {
        const QMessageBox::StandardButton choice = QMessageBox::question(
            this, tr("文件已存在"),
            tr("“%1”已存在。是否覆盖？选择“否”可另存为。").arg(fileName),
            QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel,
            QMessageBox::No);
        if (choice == QMessageBox::Cancel) {
            m_server->decide(transferId, false);
            return;
        }
        if (choice == QMessageBox::No) {
            targetPath = QFileDialog::getSaveFileName(
                this, tr("另存接收文件"), targetPath);
            if (targetPath.isEmpty()) {
                m_server->decide(transferId, false);
                return;
            }
        }
    }

    ui->progressBar->setValue(0);
    m_server->decide(transferId, true, targetPath);
}

void MainWindow::updateProgress(qint64 current, qint64 total)
{
    if (total <= 0) {
        ui->progressBar->setValue(1000);
        return;
    }
    const double fraction = static_cast<double>(current) / static_cast<double>(total);
    ui->progressBar->setValue(qBound(0, static_cast<int>(fraction * 1000.0), 1000));
}

void MainWindow::appendStatus(const QString &message)
{
    ui->statusLabel->setText(message);
}

void MainWindow::cancelSending()
{
    m_client->cancel();
}

void MainWindow::setTransferBusy(bool busy)
{
    ui->sendButton->setEnabled(!busy);
    ui->cancelButton->setEnabled(busy);
}
