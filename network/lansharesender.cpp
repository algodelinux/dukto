#include "lansharesender.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxy>
#include <QTcpSocket>

#include "lansharepacket.h"

namespace {
const qint64 MaxJsonInteger = 9007199254740991LL;
const qint64 IoChunkSize = 96 * 1024;
}

LanShareSender::LanShareSender(const QString &dest, quint16 port, const QStringList &paths,
                               const QString &overrideName, QObject *parent)
    : QObject(parent), mDest(dest), mPort(port), mPaths(paths), mOverrideName(overrideName)
{
}

LanShareSender::~LanShareSender()
{
    abort();
}

void LanShareSender::start()
{
    if (mStarted || mAborted || mFinished) {
        return;
    }
    mStarted = true;
    if (mPaths.isEmpty()) {
        reportError(QStringLiteral("No files selected"));
        return;
    }

    QString error;
    qint64 generatedSize = 0;
    QList<FileData> elements = FileData::generateList(mPaths, generatedSize, error);
    if (!error.isEmpty()) {
        reportError(error);
        return;
    }
    if (elements.size() == 1 && !mOverrideName.isEmpty() && !elements.first().isDir()) {
        elements[0].setName(mOverrideName);
    }

    mTotalBytes = 0;
    for (const FileData &element : elements) {
        if (element.isDir()) {
            continue;
        }
        const qint64 size = element.getSize();
        if (size < 0 || size > MaxJsonInteger || mTotalBytes > MaxJsonInteger - size) {
            reportError(QStringLiteral("File is too large for the LAN Share protocol: %1").arg(element.getName()));
            return;
        }
        mFiles.append(element);
        mTotalBytes += size;
    }
    if (mFiles.isEmpty()) {
        reportError(QStringLiteral("No files to send"));
        return;
    }

    emit started(mTotalBytes);
    mCurrentIndex = 0;
    connectCurrentFile();
}

void LanShareSender::connectCurrentFile()
{
    if (mAborted || mFinished || mCurrentIndex < 0 || mCurrentIndex >= mFiles.size()) {
        return;
    }
    mCurrentFile = &mFiles[mCurrentIndex];
    mCurrentBytesSent = 0;
    mPausedByReceiver = false;
    if (!mCurrentFile->open()) {
        reportError(QStringLiteral("Can not read %1").arg(mCurrentFile->getPath()));
        return;
    }
    emit itemProgress(mFiles.size(), mCurrentIndex + 1, mCurrentFile->getName());

    mSocket = new QTcpSocket(this);
    mSocket->setProxy(QNetworkProxy::NoProxy);
    connect(mSocket, &QTcpSocket::connected, this, &LanShareSender::onConnected);
    connect(mSocket, &QTcpSocket::disconnected, this, &LanShareSender::onDisconnected);
    connect(mSocket, &QTcpSocket::bytesWritten, this, &LanShareSender::sendData);
    connect(mSocket, &QTcpSocket::readyRead, this, &LanShareSender::processIncoming);
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
    connect(mSocket, &QTcpSocket::errorOccurred, this, &LanShareSender::onSocketError);
#else
    connect(mSocket, static_cast<void (QTcpSocket::*)(QAbstractSocket::SocketError)>(&QTcpSocket::error),
            this, &LanShareSender::onSocketError);
#endif
    mState = Connecting;
    mSocket->connectToHost(mDest, mPort, QIODevice::ReadWrite);
}

bool LanShareSender::sendHeader()
{
    const QString relativePath = mCurrentFile->getName();
    const int separator = relativePath.lastIndexOf(QChar('/'));
    const QString folder = separator < 0 ? QString() : relativePath.left(separator);
    const QString name = separator < 0 ? relativePath : relativePath.mid(separator + 1);
    if (!LanSharePacket::isSafeFileName(name) || !LanSharePacket::isSafeFolderName(folder)) {
        reportError(QStringLiteral("The file path is not supported by LAN Share: %1").arg(relativePath));
        return false;
    }

    QJsonObject object;
    object.insert(QStringLiteral("name"), name);
    object.insert(QStringLiteral("folder"), LanSharePacket::normalizedFolderName(folder));
    object.insert(QStringLiteral("size"), static_cast<double>(mCurrentFile->getSize()));
    const QByteArray data = QJsonDocument(object).toJson(QJsonDocument::Compact);
    if (!LanSharePacket::writePacket(mSocket, LanSharePacket::Header, data)) {
        reportError(QStringLiteral("Failed to send the LAN Share header"));
        return false;
    }
    mState = Sending;
    return true;
}

void LanShareSender::onConnected()
{
    if (mAborted || mFinished || mSocket == nullptr) {
        return;
    }
    if (!sendHeader()) {
        return;
    }
    if (mCurrentFile->getSize() == 0) {
        finishFile();
    } else {
        sendData();
    }
}

void LanShareSender::sendData()
{
    if (mAborted || mFinished || mSocket == nullptr || mPausedByReceiver) {
        return;
    }
    if (mState == Finalizing) {
        if (mSocket->bytesToWrite() == 0) {
            mSocket->disconnectFromHost();
        }
        return;
    }
    if (mState != Sending || mSocket->state() != QAbstractSocket::ConnectedState
            || mSocket->bytesToWrite() >= LanSharePacket::MaxDataSize) {
        return;
    }

    const qint64 remaining = mCurrentFile->getSize() - mCurrentBytesSent;
    if (remaining <= 0) {
        finishFile();
        return;
    }
    const QByteArray data = mCurrentFile->read(qMin<qint64>(IoChunkSize, remaining));
    if (data.isEmpty()) {
        reportError(QStringLiteral("Error while reading %1").arg(mCurrentFile->getPath()));
        return;
    }
    if (!LanSharePacket::writePacket(mSocket, LanSharePacket::Data, data)) {
        reportError(QStringLiteral("Failed to send file data"));
        return;
    }
    mCurrentBytesSent += data.size();
    mTotalBytesSent += data.size();
    emit progress(mTotalBytes, mTotalBytesSent);
    if (mCurrentBytesSent == mCurrentFile->getSize()) {
        finishFile();
    }
}

void LanShareSender::finishFile()
{
    if (mState == Finalizing || mAborted || mFinished) {
        return;
    }
    mState = Finalizing;
    mCurrentFile->close();
    if (!LanSharePacket::writePacket(mSocket, LanSharePacket::Finish)) {
        reportError(QStringLiteral("Failed to finish the LAN Share transfer"));
        return;
    }
    if (mSocket->bytesToWrite() == 0) {
        mSocket->disconnectFromHost();
    }
}

void LanShareSender::onDisconnected()
{
    if (mAborted || mFinished) {
        return;
    }
    if (mState != Finalizing || (mSocket != nullptr && mSocket->bytesToWrite() > 0)) {
        reportError(QStringLiteral("Receiver disconnected before completing the transfer"));
        return;
    }
    if (mSocket != nullptr) {
        mSocket->disconnect(this);
        mSocket->deleteLater();
        mSocket = nullptr;
    }
    mCurrentFile = nullptr;
    ++mCurrentIndex;
    if (mCurrentIndex < mFiles.size()) {
        connectCurrentFile();
    } else {
        mFinished = true;
        emit completed();
    }
}

void LanShareSender::onSocketError(QAbstractSocket::SocketError error)
{
    if (error == QAbstractSocket::RemoteHostClosedError && mState == Finalizing) {
        return;
    }
    if (mSocket != nullptr && !mAborted && !mFinished) {
        reportError(mSocket->errorString());
    }
}

void LanShareSender::processIncoming()
{
    if (mSocket == nullptr || mAborted || mFinished) {
        return;
    }
    mReadBuffer.append(mSocket->readAll());
    while (mSocket != nullptr && !mAborted && !mFinished) {
        LanSharePacket::Packet packet;
        QString error;
        const LanSharePacket::ReadResult result = LanSharePacket::readPacket(mReadBuffer, packet, error);
        if (result == LanSharePacket::Incomplete) {
            return;
        }
        if (result == LanSharePacket::Invalid) {
            reportError(error);
            return;
        }
        switch (packet.type) {
        case LanSharePacket::Cancel:
            reportError(QStringLiteral("Transfer cancelled by receiver"));
            return;
        case LanSharePacket::Pause:
            mPausedByReceiver = true;
            break;
        case LanSharePacket::Resume:
            mPausedByReceiver = false;
            sendData();
            break;
        default:
            reportError(QStringLiteral("Unexpected packet from LAN Share receiver"));
            return;
        }
    }
}

void LanShareSender::reportError(const QString &error)
{
    if (mAborted || mFinished) {
        return;
    }
    mAborted = true;
    if (mCurrentFile != nullptr) {
        mCurrentFile->close();
        mCurrentFile = nullptr;
    }
    clearSocket();
    emit aborted(error);
}

void LanShareSender::clearSocket()
{
    if (mSocket != nullptr) {
        mSocket->disconnect(this);
        mSocket->abort();
        mSocket->deleteLater();
        mSocket = nullptr;
    }
}

void LanShareSender::abort()
{
    mAborted = true;
    if (mCurrentFile != nullptr) {
        mCurrentFile->close();
        mCurrentFile = nullptr;
    }
    clearSocket();
    mReadBuffer.clear();
}
