#ifndef LANSHARE_PROTOCOL_H
#define LANSHARE_PROTOCOL_H

#include <QObject>
#include <QHash>
#include <QTimer>

#include "peer.h"

class QUdpSocket;
class QTcpServer;
class LanShareSender;
class LanShareReceiver;

class LanShareProtocol : public QObject
{
    Q_OBJECT

public:
    enum {
        DefaultBroadcastPort = 56780,
        DefaultTransferPort = 17116
    };

    LanShareProtocol(const QString &deviceId, const QString &deviceName, const QString &osName,
                     quint16 broadcastPort, quint16 transferPort, QObject *parent = nullptr);
    ~LanShareProtocol();

    bool setup(QString &error, const QHostAddress &address = QHostAddress(QHostAddress::AnyIPv4));
    void close();
    void greeting();
    bool sendAnnouncement(const QHostAddress &target, quint16 port);
    void setDeviceName(const QString &name);
    void setDestDir(const QString &dir);
    void blockInbound(bool block);
    void sendFiles(const QString &ipDest, quint16 port, const QStringList &files);
    void sendFile(const QString &ipDest, quint16 port, const QString &path, const QString &name);
    void abortCurrentTransfer();

    quint16 broadcastPort() const { return mLocalBroadcastPort; }
    quint16 transferPort() const { return mLocalTransferPort; }
    bool isTransferActive() const { return mSender != nullptr || mReceiver != nullptr; }

Q_SIGNALS:
    void peerListAdded(Peer peer);
    void peerListRemoved(Peer peer);
    void sendFileComplete();
    void sendFileError(QString error);
    void sendFileAborted();
    void receiveStarted(QString senderIp);
    void receiveCompleted();
    void receiveAborted(QString error);
    void receiveFileCompleted(QString name, QString path, qint64 size);
    void transferStatusUpdate(qint64 total, qint64 partial);
    void transferItemUpdate(qint64 total, qint64 current, QString name);

private Q_SLOTS:
    void processDatagrams();
    void processPendingConnections();
    void expirePeers();

private:
    void startSender(const QString &ipDest, quint16 port, const QStringList &files, const QString &overrideName);

    QUdpSocket *mUdpSocket;
    QTcpServer *mTcpServer;
    QTimer mExpiryTimer;
    QString mDeviceId;
    QString mDeviceName;
    QString mOsName;
    QString mDestDir;
    quint16 mRequestedBroadcastPort;
    quint16 mRequestedTransferPort;
    quint16 mLocalBroadcastPort = 0;
    quint16 mLocalTransferPort = 0;
    QHash<QString, Peer> mPeers;
    QHash<QString, qint64> mLastSeen;
    LanShareSender *mSender = nullptr;
    LanShareReceiver *mReceiver = nullptr;
    bool mBlocked = false;
};

#endif
