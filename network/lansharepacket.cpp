#include "lansharepacket.h"

#include <QDir>
#include <QTcpSocket>
#include <QtEndian>

namespace {

bool isValidType(char value)
{
    switch (static_cast<LanSharePacket::Type>(value)) {
    case LanSharePacket::Header:
    case LanSharePacket::Data:
    case LanSharePacket::Finish:
    case LanSharePacket::Cancel:
    case LanSharePacket::Pause:
    case LanSharePacket::Resume:
        return true;
    }
    return false;
}

QStringList folderComponents(const QString &folderName)
{
    QString normalized = folderName;
    normalized.replace(QChar('\\'), QChar('/'));
    QStringList result;
    const QStringList components = normalized.split(QChar('/'));
    for (const QString &component : components) {
        if (!component.isEmpty()) {
            result.append(component);
        }
    }
    return result;
}

}

namespace LanSharePacket {

QByteArray frame(Type type, const QByteArray &data)
{
    if (data.size() < 0 || data.size() > MaxDataSize) {
        return QByteArray();
    }
    QByteArray result;
    const qint32 size = qToLittleEndian(static_cast<qint32>(data.size()));
    result.append(reinterpret_cast<const char *>(&size), sizeof(size));
    result.append(static_cast<char>(type));
    result.append(data);
    return result;
}

bool writePacket(QTcpSocket *socket, Type type, const QByteArray &data)
{
    if (socket == nullptr) {
        return false;
    }
    const QByteArray bytes = frame(type, data);
    return !bytes.isEmpty() && socket->write(bytes) == bytes.size();
}

ReadResult readPacket(QByteArray &buffer, Packet &packet, QString &error)
{
    if (buffer.size() < HeaderSize) {
        return Incomplete;
    }
    const qint32 size = qFromLittleEndian<qint32>(
                reinterpret_cast<const uchar *>(buffer.constData()));
    if (size < 0 || size > MaxDataSize) {
        error = QStringLiteral("Invalid LAN Share packet size");
        return Invalid;
    }
    if (!isValidType(buffer.at(sizeof(qint32)))) {
        error = QStringLiteral("Invalid LAN Share packet type");
        return Invalid;
    }
    const int totalSize = HeaderSize + size;
    if (buffer.size() < totalSize) {
        return Incomplete;
    }
    packet.type = static_cast<Type>(buffer.at(sizeof(qint32)));
    packet.data = buffer.mid(HeaderSize, size);
    buffer.remove(0, totalSize);
    return Ready;
}

bool isSafeFileName(const QString &fileName)
{
    return !fileName.isEmpty() && fileName != QStringLiteral(".")
            && fileName != QStringLiteral("..") && !fileName.contains(QChar('/'))
            && !fileName.contains(QChar('\\')) && !fileName.contains(QChar(':'))
            && !fileName.contains(QChar(0)) && !QDir::isAbsolutePath(fileName);
}

QString normalizedFolderName(const QString &folderName)
{
    return folderComponents(folderName).join(QChar('/'));
}

bool isSafeFolderName(const QString &folderName)
{
    if (folderName.isEmpty()) {
        return true;
    }
    if (folderName.startsWith(QChar('/')) || folderName.startsWith(QChar('\\'))
            || folderName.contains(QChar(0)) || QDir::isAbsolutePath(folderName)) {
        return false;
    }
    const QStringList components = folderComponents(folderName);
    if (components.isEmpty()) {
        return false;
    }
    for (const QString &component : components) {
        if (component == QStringLiteral(".") || component == QStringLiteral("..")
                || component.contains(QChar(':'))) {
            return false;
        }
    }
    return true;
}

}
