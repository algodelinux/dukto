#ifndef LANSHARE_RECEIVER_H
#define LANSHARE_RECEIVER_H

#include <QObject>
#include <QAbstractSocket>
#include <QTcpSocket>

#include "lansharepacket.h"

#ifdef Q_OS_ANDROID
class AndroidContentWriter;
#else
class QFile;
#endif

class LanShareReceiver : public QObject
{
    Q_OBJECT

public:
    LanShareReceiver(QTcpSocket *socket, const QString &destDir, QObject *parent = nullptr);
    ~LanShareReceiver();

    void start();
    void abort();

Q_SIGNALS:
    void progress(qint64 total, qint64 received);
    void itemProgress(qint64 total, qint64 current, QString name);
    void fileReceived(QString name, QString path, qint64 size);
    void completed();
    void aborted(QString error);

private Q_SLOTS:
    void processData();
    void onDisconnected();
    void onSocketError(QAbstractSocket::SocketError error);

private:
    void processPacket(const LanSharePacket::Packet &packet);
    void processHeader(const QByteArray &data);
    void processDataPacket(const QByteArray &data);
    void processFinish();
    bool prepareFile(const QString &folder, const QString &name);
    void fail(const QString &error);
    void discardCurrentFile();
    void clearSocket();

    QTcpSocket *mSocket;
    QString mDestDir;
    QByteArray mReadBuffer;
#ifdef Q_OS_ANDROID
    AndroidContentWriter *mCurrentFile = nullptr;
#else
    QFile *mCurrentFile = nullptr;
#endif
    QString mCurrentFileName;
    QString mCurrentFilePath;
    qint64 mFileSize = 0;
    qint64 mBytesRead = 0;

    enum State {
        WaitingForHeader,
        Receiving,
        Finished,
        Failed,
        Cancelled
    } mState = WaitingForHeader;
};

#endif
