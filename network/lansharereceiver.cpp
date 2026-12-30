#include "lansharereceiver.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <cmath>

#include "lansharepacket.h"

#ifdef Q_OS_ANDROID
#include "androidutils.h"
#else
#include <QFile>
#endif

namespace {

bool isWithinDirectory(const QString &directory, const QString &path)
{
    const QString cleanDirectory = QDir::fromNativeSeparators(QDir::cleanPath(directory));
    const QString cleanPath = QDir::fromNativeSeparators(QDir::cleanPath(path));
    const QString prefix = cleanDirectory.endsWith(QChar('/'))
            ? cleanDirectory : cleanDirectory + QChar('/');
#ifdef Q_OS_WIN
    const Qt::CaseSensitivity caseSensitivity = Qt::CaseInsensitive;
#else
    const Qt::CaseSensitivity caseSensitivity = Qt::CaseSensitive;
#endif
    return cleanPath.compare(cleanDirectory, caseSensitivity) == 0
            || cleanPath.startsWith(prefix, caseSensitivity);
}

bool hasSafePathComponents(const QString &rootPath, const QString &relativePath)
{
    QString normalized = relativePath;
    normalized.replace(QChar('\\'), QChar('/'));
    if (normalized.isEmpty() || normalized.startsWith(QChar('/')) || QDir::isAbsolutePath(normalized)) {
        return false;
    }
    QStringList components;
    const QStringList splitComponents = normalized.split(QChar('/'));
    for (const QString &component : splitComponents) {
        if (!component.isEmpty()) {
            components.append(component);
        }
    }
    QString currentPath = rootPath;
    for (int i = 0; i < components.size(); ++i) {
        const QString &component = components.at(i);
        if (component == QStringLiteral(".") || component == QStringLiteral("..")
                || component.contains(QChar(':'))) {
            return false;
        }
        currentPath = QDir(currentPath).filePath(component);
        const QFileInfo info(currentPath);
        if (info.isSymLink()) {
            return false;
        }
        if (info.exists() && i + 1 < components.size() && !info.isDir()) {
            return false;
        }
    }
    return true;
}

QString uniqueFilePath(const QString &folderPath, const QString &fileName)
{
    const QFileInfo info(fileName);
    const QString baseName = info.baseName();
    const QString suffix = info.completeSuffix();
    QString candidate = QDir(folderPath).filePath(fileName);
    int index = 1;
    while (QFileInfo::exists(candidate) || QFileInfo(candidate).isSymLink()) {
        QString uniqueName = baseName + QStringLiteral(" (") + QString::number(index++) + QStringLiteral(")");
        if (!suffix.isEmpty()) {
            uniqueName += QChar('.') + suffix;
        }
        candidate = QDir(folderPath).filePath(uniqueName);
    }
    return candidate;
}

}

LanShareReceiver::LanShareReceiver(QTcpSocket *socket, const QString &destDir, QObject *parent)
    : QObject(parent), mSocket(socket), mDestDir(destDir)
{
    mSocket->setParent(this);
    connect(mSocket, &QTcpSocket::readyRead, this, &LanShareReceiver::processData);
    connect(mSocket, &QTcpSocket::disconnected, this, &LanShareReceiver::onDisconnected);
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
    connect(mSocket, &QTcpSocket::errorOccurred, this, &LanShareReceiver::onSocketError);
#else
    connect(mSocket, static_cast<void (QTcpSocket::*)(QAbstractSocket::SocketError)>(&QTcpSocket::error),
            this, &LanShareReceiver::onSocketError);
#endif
}

LanShareReceiver::~LanShareReceiver()
{
    abort();
}

void LanShareReceiver::start()
{
    if (mSocket != nullptr && mSocket->bytesAvailable()) {
        processData();
    }
}

void LanShareReceiver::processData()
{
    if (mSocket == nullptr || mState == Finished || mState == Failed || mState == Cancelled) {
        return;
    }
    mReadBuffer.append(mSocket->readAll());
    while (mSocket != nullptr && mState != Finished && mState != Failed && mState != Cancelled) {
        LanSharePacket::Packet packet;
        QString error;
        const LanSharePacket::ReadResult result = LanSharePacket::readPacket(mReadBuffer, packet, error);
        if (result == LanSharePacket::Incomplete) {
            return;
        }
        if (result == LanSharePacket::Invalid) {
            fail(error);
            return;
        }
        processPacket(packet);
    }
}

void LanShareReceiver::processPacket(const LanSharePacket::Packet &packet)
{
    switch (packet.type) {
    case LanSharePacket::Header:
        processHeader(packet.data);
        break;
    case LanSharePacket::Data:
        processDataPacket(packet.data);
        break;
    case LanSharePacket::Finish:
        processFinish();
        break;
    case LanSharePacket::Cancel:
        fail(QStringLiteral("Transfer cancelled by sender"));
        break;
    case LanSharePacket::Pause:
    case LanSharePacket::Resume:
        break;
    }
}

void LanShareReceiver::processHeader(const QByteArray &data)
{
    if (mState != WaitingForHeader) {
        fail(QStringLiteral("Unexpected LAN Share file header"));
        return;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        fail(QStringLiteral("Invalid LAN Share file header"));
        return;
    }
    const QJsonObject object = document.object();
    const QJsonValue sizeValue = object.value(QStringLiteral("size"));
    const QJsonValue nameValue = object.value(QStringLiteral("name"));
    const QJsonValue folderValue = object.value(QStringLiteral("folder"));
    const double size = sizeValue.toDouble();
    if (!sizeValue.isDouble() || !nameValue.isString() || !folderValue.isString()
            || !std::isfinite(size) || size < 0 || size > 9007199254740991.0
            || std::floor(size) != size) {
        fail(QStringLiteral("Invalid LAN Share file metadata"));
        return;
    }

    const QString name = nameValue.toString();
    const QString folder = LanSharePacket::normalizedFolderName(folderValue.toString());
    if (!LanSharePacket::isSafeFileName(name) || !LanSharePacket::isSafeFolderName(folderValue.toString())) {
        fail(QStringLiteral("Invalid LAN Share file path"));
        return;
    }

    mFileSize = static_cast<qint64>(size);
    mBytesRead = 0;
    if (!prepareFile(folder, name)) {
        return;
    }
    mState = Receiving;
    const QString relativePath = folder.isEmpty() ? name : folder + QChar('/') + name;
    emit itemProgress(1, 1, relativePath);
    emit progress(mFileSize, 0);
}

bool LanShareReceiver::prepareFile(const QString &folder, const QString &name)
{
#ifdef Q_OS_ANDROID
    const QJniObject destDirUri = AndroidStorage::parseUri(mDestDir);
    if (!AndroidStorage::isDir(destDirUri)) {
        fail(QStringLiteral("The directory for received files does not exist"));
        return false;
    }
    if (!AndroidStorage::hasUriPermission(mDestDir)) {
        fail(QStringLiteral("The directory for received files is inaccessible"));
        return false;
    }
    QStringList components = folder.isEmpty() ? QStringList() : folder.split(QChar('/'));
    QJniObject parentUri = destDirUri;
    if (!components.isEmpty()) {
        parentUri = AndroidStorage::createPath(destDirUri, components);
        if (!parentUri.isValid()) {
            fail(QStringLiteral("Failed to create the destination folder"));
            return false;
        }
    }

    const QFileInfo info(name);
    const QString baseName = info.baseName();
    const QString suffix = info.completeSuffix();
    QString uniqueName = name;
    int index = 1;
    while (AndroidStorage::exists(parentUri, uniqueName)) {
        uniqueName = baseName + QStringLiteral(" (") + QString::number(index++) + QStringLiteral(")");
        if (!suffix.isEmpty()) {
            uniqueName += QChar('.') + suffix;
        }
    }
    const QJniObject fileUri = AndroidStorage::createFile(parentUri, uniqueName);
    if (!fileUri.isValid()) {
        fail(QStringLiteral("Failed to create the destination file"));
        return false;
    }
    mCurrentFileName = uniqueName;
    mCurrentFilePath = fileUri.toString();
    mCurrentFile = new AndroidContentWriter(fileUri);
    if (!mCurrentFile->open()) {
        fail(QStringLiteral("Can not write to %1").arg(mCurrentFilePath));
        return false;
    }
#else
    const QString rootPath = QDir(mDestDir).canonicalPath();
    const QString relativePath = folder.isEmpty() ? name : folder + QChar('/') + name;
    if (rootPath.isEmpty() || !hasSafePathComponents(rootPath, relativePath)) {
        fail(QStringLiteral("Invalid LAN Share file path"));
        return false;
    }

    const QString folderPath = folder.isEmpty() ? rootPath : QDir(rootPath).filePath(folder);
    if (!QDir().mkpath(folderPath)) {
        fail(QStringLiteral("Failed to create the destination folder"));
        return false;
    }
    const QString canonicalFolder = QDir(folderPath).canonicalPath();
    if (canonicalFolder.isEmpty() || !isWithinDirectory(rootPath, canonicalFolder)
            || !hasSafePathComponents(rootPath, relativePath)) {
        fail(QStringLiteral("Invalid LAN Share file path"));
        return false;
    }

    const QString destination = uniqueFilePath(canonicalFolder, name);
    const QString canonicalParent = QFileInfo(destination).dir().canonicalPath();
    if (QFileInfo(destination).isSymLink() || canonicalParent.isEmpty()
            || !isWithinDirectory(rootPath, canonicalParent)
            || !hasSafePathComponents(rootPath, QDir(rootPath).relativeFilePath(destination))) {
        fail(QStringLiteral("Invalid LAN Share file path"));
        return false;
    }

    mCurrentFileName = QFileInfo(destination).fileName();
    mCurrentFilePath = destination;
    mCurrentFile = new QFile(destination);
    if (!mCurrentFile->open(QIODevice::WriteOnly)) {
        fail(QStringLiteral("Can not write to %1").arg(destination));
        return false;
    }
#endif
    return true;
}

void LanShareReceiver::processDataPacket(const QByteArray &data)
{
    if (mState != Receiving || mCurrentFile == nullptr) {
        fail(QStringLiteral("Unexpected LAN Share data packet"));
        return;
    }
    if (mBytesRead < 0 || mBytesRead > mFileSize || data.size() > mFileSize - mBytesRead) {
        fail(QStringLiteral("Invalid LAN Share data packet size"));
        return;
    }

#ifdef Q_OS_ANDROID
    if (data.size() > 0 && !mCurrentFile->write(data.constData(), data.size())) {
        fail(QStringLiteral("Failed to write the received file"));
        return;
    }
#else
    qint64 totalWritten = 0;
    while (totalWritten < data.size()) {
        const qint64 written = mCurrentFile->write(data.constData() + totalWritten, data.size() - totalWritten);
        if (written <= 0) {
            fail(QStringLiteral("Failed to write the received file"));
            return;
        }
        totalWritten += written;
    }
#endif
    mBytesRead += data.size();
    emit progress(mFileSize, mBytesRead);
}

void LanShareReceiver::processFinish()
{
    if (mState != Receiving || mCurrentFile == nullptr || mBytesRead != mFileSize) {
        fail(QStringLiteral("Incomplete LAN Share transfer"));
        return;
    }
#ifndef Q_OS_ANDROID
    if (!mCurrentFile->flush()) {
        fail(QStringLiteral("Failed to flush the received file"));
        return;
    }
#endif
    mCurrentFile->close();
#ifndef Q_OS_ANDROID
    if (mCurrentFile->error() != QFile::NoError) {
        fail(QStringLiteral("Failed to close the received file"));
        return;
    }
#endif
    delete mCurrentFile;
    mCurrentFile = nullptr;
    mState = Finished;
    if (mSocket != nullptr) {
        mSocket->disconnectFromHost();
    }
    emit fileReceived(mCurrentFileName, mCurrentFilePath, mFileSize);
    emit completed();
}

void LanShareReceiver::onDisconnected()
{
    if (mState != Finished && mState != Failed && mState != Cancelled) {
        fail(QStringLiteral("Sender disconnected before completing the transfer"));
    }
}

void LanShareReceiver::onSocketError(QAbstractSocket::SocketError error)
{
    if (error == QAbstractSocket::RemoteHostClosedError) {
        return;
    }
    if (mSocket != nullptr && mState != Finished && mState != Failed && mState != Cancelled) {
        fail(mSocket->errorString());
    }
}

void LanShareReceiver::fail(const QString &error)
{
    if (mState == Finished || mState == Failed || mState == Cancelled) {
        return;
    }
    mState = Failed;
    mReadBuffer.clear();
    discardCurrentFile();
    clearSocket();
    emit aborted(error);
}

void LanShareReceiver::discardCurrentFile()
{
    if (mCurrentFile == nullptr) {
        return;
    }
#ifdef Q_OS_ANDROID
    const QJniObject fileUri = AndroidStorage::parseUri(mCurrentFile->getUri());
    mCurrentFile->close();
    AndroidStorage::removeFile(fileUri);
#else
    mCurrentFile->close();
    mCurrentFile->remove();
#endif
    delete mCurrentFile;
    mCurrentFile = nullptr;
}

void LanShareReceiver::clearSocket()
{
    if (mSocket != nullptr) {
        mSocket->disconnect(this);
        mSocket->abort();
        mSocket->deleteLater();
        mSocket = nullptr;
    }
}

void LanShareReceiver::abort()
{
    if (mState == Finished || mState == Failed || mState == Cancelled) {
        return;
    }
    mState = Cancelled;
    mReadBuffer.clear();
    discardCurrentFile();
    clearSocket();
}
