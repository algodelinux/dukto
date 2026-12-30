#include "lanshareprotocol.h"

#include <QDateTime>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUdpSocket>

#include "lansharereceiver.h"
#include "lansharesender.h"

namespace {
const qint64 PeerTimeoutMs = 15000;
}

LanShareProtocol::LanShareProtocol(const QString &deviceId, const QString &deviceName, const QString &osName,
                                   quint16 broadcastPort, quint16 transferPort, QObject *parent)
    : QObject(parent), mUdpSocket(new QUdpSocket(this)), mTcpServer(new QTcpServer(this)),
      mDeviceId(deviceId), mDeviceName(deviceName), mOsName(osName),
      mRequestedBroadcastPort(broadcastPort), mRequestedTransferPort(transferPort)
{
    mUdpSocket->setProxy(QNetworkProxy::NoProxy);
    mTcpServer->setProxy(QNetworkProxy::NoProxy);
    connect(mUdpSocket, &QUdpSocket::readyRead, this, &LanShareProtocol::processDatagrams);
    connect(mTcpServer, &QTcpServer::newConnection, this, &LanShareProtocol::processPendingConnections);
    connect(&mExpiryTimer, &QTimer::timeout, this, &LanShareProtocol::expirePeers);
}

LanShareProtocol::~LanShareProtocol()
{
    close();
    delete mSender;
    delete mReceiver;
}

bool LanShareProtocol::setup(QString &error, const QHostAddress &address)
{
    if (mUdpSocket->state() == QAbstractSocket::BoundState && mTcpServer->isListening()) {
        return true;
    }
    if (mUdpSocket->state() != QAbstractSocket::BoundState) {
        if (!mUdpSocket->bind(address, mRequestedBroadcastPort,
                              QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) {
            error = QStringLiteral("Can not use LAN Share UDP port %1. %2")
                    .arg(mRequestedBroadcastPort).arg(mUdpSocket->errorString());
            return false;
        }
        mLocalBroadcastPort = mUdpSocket->localPort();
    }
    if (!mTcpServer->isListening()) {
        if (!mTcpServer->listen(address, mRequestedTransferPort)) {
            error = QStringLiteral("Can not use LAN Share TCP port %1. %2")
                    .arg(mRequestedTransferPort).arg(mTcpServer->errorString());
            mLocalTransferPort = 0;
            return false;
        }
        mLocalTransferPort = mTcpServer->serverPort();
    }
    mExpiryTimer.start(5000);
    return true;
}

void LanShareProtocol::close()
{
    mExpiryTimer.stop();
    if (mSender != nullptr) {
        mSender->abort();
        mSender->deleteLater();
        mSender = nullptr;
    }
    if (mReceiver != nullptr) {
        mReceiver->abort();
        mReceiver->deleteLater();
        mReceiver = nullptr;
    }
    while (mTcpServer->hasPendingConnections()) {
        QTcpSocket *socket = mTcpServer->nextPendingConnection();
        if (socket != nullptr) {
            socket->abort();
            socket->deleteLater();
        }
    }
    mTcpServer->close();
    mUdpSocket->close();
    mLocalBroadcastPort = 0;
    mLocalTransferPort = 0;
    mPeers.clear();
    mLastSeen.clear();
}

void LanShareProtocol::greeting()
{
    const QList<QNetworkInterface> interfaces = QNetworkInterface::allInterfaces();
    for (const QNetworkInterface &interface : interfaces) {
        if (!interface.flags().testFlag(QNetworkInterface::IsUp)
                || !interface.flags().testFlag(QNetworkInterface::CanBroadcast)) {
            continue;
        }
        const QList<QNetworkAddressEntry> entries = interface.addressEntries();
        for (const QNetworkAddressEntry &entry : entries) {
            if (entry.ip().protocol() == QAbstractSocket::IPv4Protocol && !entry.ip().isLoopback()
                    && !entry.broadcast().isNull()) {
                sendAnnouncement(entry.broadcast(), mLocalBroadcastPort);
            }
        }
    }
}

bool LanShareProtocol::sendAnnouncement(const QHostAddress &target, quint16 port)
{
    if (mUdpSocket->state() != QAbstractSocket::BoundState || port == 0) {
        return false;
    }
    QJsonObject object;
    object.insert(QStringLiteral("id"), mDeviceId);
    object.insert(QStringLiteral("name"), mDeviceName);
    object.insert(QStringLiteral("os"), mOsName);
    object.insert(QStringLiteral("port"), port);
    const QByteArray data = QJsonDocument(object).toJson(QJsonDocument::Compact);
    return mUdpSocket->writeDatagram(data, target, port) == data.size();
}

void LanShareProtocol::setDeviceName(const QString &name)
{
    mDeviceName = name;
}

void LanShareProtocol::processDatagrams()
{
    while (mUdpSocket->hasPendingDatagrams()) {
        const qint64 size = mUdpSocket->pendingDatagramSize();
        QByteArray data;
        data.resize(static_cast<int>(size));
        QHostAddress sender;
        quint16 senderPort = 0;
        mUdpSocket->readDatagram(data.data(), data.size(), &sender, &senderPort);
        if (mBlocked || size <= 0) {
            continue;
        }

        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(data, &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
            continue;
        }
        const QJsonObject object = document.object();
        const QJsonValue idValue = object.value(QStringLiteral("id"));
        const QJsonValue nameValue = object.value(QStringLiteral("name"));
        const QJsonValue osValue = object.value(QStringLiteral("os"));
        const QJsonValue portValue = object.value(QStringLiteral("port"));
        if (object.size() != 4 || !idValue.isString() || !nameValue.isString() || !osValue.isString()
                || !portValue.isDouble() || portValue.toDouble() != mLocalBroadcastPort) {
            continue;
        }
        const QString id = idValue.toString();
        const QString name = nameValue.toString();
        const QString os = osValue.toString();
        if (id.isEmpty() || name.isEmpty() || os.isEmpty() || id == mDeviceId || sender.isNull()) {
            continue;
        }

        const Peer peer(sender, QStringLiteral("%1 at LAN Share (%2)").arg(name, os),
                        mLocalTransferPort, Peer::LanShare);
        const bool isNew = !mPeers.contains(id);
        const Peer previous = mPeers.value(id);
        mPeers.insert(id, peer);
        mLastSeen.insert(id, QDateTime::currentMSecsSinceEpoch());
        if (isNew || previous.name != peer.name || previous.address != peer.address
                || previous.port != peer.port) {
            emit peerListAdded(peer);
        }
    }
}

void LanShareProtocol::expirePeers()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QStringList expired;
    for (auto it = mLastSeen.constBegin(); it != mLastSeen.constEnd(); ++it) {
        if (now - it.value() > PeerTimeoutMs) {
            expired.append(it.key());
        }
    }
    for (const QString &id : expired) {
        const Peer peer = mPeers.value(id);
        mPeers.remove(id);
        mLastSeen.remove(id);
        emit peerListRemoved(peer);
    }
}

void LanShareProtocol::sendFiles(const QString &ipDest, quint16 port, const QStringList &files)
{
    startSender(ipDest, port, files, QString());
}

void LanShareProtocol::sendFile(const QString &ipDest, quint16 port, const QString &path, const QString &name)
{
    startSender(ipDest, port, QStringList(path), name);
}

void LanShareProtocol::startSender(const QString &ipDest, quint16 port, const QStringList &files,
                                   const QString &overrideName)
{
    if (isTransferActive()) {
        emit sendFileError(QStringLiteral("Another transfer is already in progress"));
        return;
    }
    LanShareSender *sender = new LanShareSender(ipDest, port, files, overrideName, this);
    mSender = sender;
    connect(sender, &LanShareSender::progress, this, &LanShareProtocol::transferStatusUpdate);
    connect(sender, &LanShareSender::itemProgress, this, &LanShareProtocol::transferItemUpdate);
    connect(sender, &LanShareSender::completed, this, [this, sender]() {
        sender->deleteLater();
        if (mSender == sender) {
            mSender = nullptr;
            emit sendFileComplete();
            QTimer::singleShot(0, this, SLOT(processPendingConnections()));
        }
    });
    connect(sender, &LanShareSender::aborted, this, [this, sender](const QString &error) {
        sender->deleteLater();
        if (mSender == sender) {
            mSender = nullptr;
            emit sendFileError(error);
            QTimer::singleShot(0, this, SLOT(processPendingConnections()));
        }
    });
    sender->start();
}

void LanShareProtocol::processPendingConnections()
{
    if (mBlocked) {
        while (mTcpServer->hasPendingConnections()) {
            QTcpSocket *socket = mTcpServer->nextPendingConnection();
            if (socket != nullptr) {
                socket->abort();
                socket->deleteLater();
            }
        }
        return;
    }
    if (isTransferActive() || !mTcpServer->hasPendingConnections()) {
        return;
    }

    QTcpSocket *socket = mTcpServer->nextPendingConnection();
    if (socket == nullptr) {
        return;
    }
    LanShareReceiver *receiver = new LanShareReceiver(socket, mDestDir, this);
    mReceiver = receiver;
    connect(receiver, &LanShareReceiver::progress, this, &LanShareProtocol::transferStatusUpdate);
    connect(receiver, &LanShareReceiver::itemProgress, this, &LanShareProtocol::transferItemUpdate);
    connect(receiver, &LanShareReceiver::fileReceived, this, &LanShareProtocol::receiveFileCompleted);
    connect(receiver, &LanShareReceiver::aborted, this, [this, receiver](const QString &error) {
        receiver->deleteLater();
        if (mReceiver == receiver) {
            mReceiver = nullptr;
            emit receiveAborted(error);
            QTimer::singleShot(0, this, SLOT(processPendingConnections()));
        }
    });
    connect(receiver, &LanShareReceiver::completed, this, [this, receiver]() {
        receiver->deleteLater();
        if (mReceiver == receiver) {
            mReceiver = nullptr;
            emit receiveCompleted();
            QTimer::singleShot(0, this, SLOT(processPendingConnections()));
        }
    });
    emit receiveStarted(socket->peerAddress().toString());
    receiver->start();
}

void LanShareProtocol::abortCurrentTransfer()
{
    if (mSender != nullptr) {
        LanShareSender *sender = mSender;
        mSender = nullptr;
        sender->abort();
        sender->deleteLater();
        emit sendFileAborted();
    } else if (mReceiver != nullptr) {
        LanShareReceiver *receiver = mReceiver;
        mReceiver = nullptr;
        receiver->abort();
        receiver->deleteLater();
        emit receiveAborted(QString());
    }
    QTimer::singleShot(0, this, SLOT(processPendingConnections()));
}

void LanShareProtocol::setDestDir(const QString &dir)
{
#ifdef Q_OS_ANDROID
    mDestDir = dir;
#else
    mDestDir = QDir::cleanPath(dir);
#endif
}

void LanShareProtocol::blockInbound(bool block)
{
    mBlocked = block;
    if (mBlocked) {
        processPendingConnections();
    }
}
