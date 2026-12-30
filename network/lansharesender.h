#ifndef LANSHARE_SENDER_H
#define LANSHARE_SENDER_H

#include <QObject>
#include <QAbstractSocket>
#include <QList>
#include <QStringList>

#include "filedata.h"

class QTcpSocket;

class LanShareSender : public QObject
{
    Q_OBJECT

public:
    LanShareSender(const QString &dest, quint16 port, const QStringList &paths,
                   const QString &overrideName = QString(), QObject *parent = nullptr);
    ~LanShareSender();

    void start();
    void abort();

Q_SIGNALS:
    void started(qint64 totalSize);
    void progress(qint64 total, qint64 sent);
    void itemProgress(qint64 total, qint64 current, QString name);
    void completed();
    void aborted(QString error);

private Q_SLOTS:
    void onConnected();
    void onDisconnected();
    void onSocketError(QAbstractSocket::SocketError error);
    void sendData();
    void processIncoming();

private:
    void connectCurrentFile();
    bool sendHeader();
    void finishFile();
    void reportError(const QString &error);
    void clearSocket();

    QTcpSocket *mSocket = nullptr;
    QString mDest;
    quint16 mPort;
    QStringList mPaths;
    QString mOverrideName;
    QList<FileData> mFiles;
    int mCurrentIndex = -1;
    FileData *mCurrentFile = nullptr;
    qint64 mTotalBytes = 0;
    qint64 mTotalBytesSent = 0;
    qint64 mCurrentBytesSent = 0;
    QByteArray mReadBuffer;
    bool mStarted = false;
    bool mAborted = false;
    bool mFinished = false;
    bool mPausedByReceiver = false;

    enum State {
        Connecting,
        Sending,
        Finalizing
    } mState = Connecting;
};

#endif
