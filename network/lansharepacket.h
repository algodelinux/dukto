#ifndef LANSHARE_PACKET_H
#define LANSHARE_PACKET_H

#include <QByteArray>
#include <QString>
#include <QtGlobal>

class QTcpSocket;

namespace LanSharePacket {

enum Type : char {
    Header = 0x01,
    Data = 0x02,
    Finish = 0x03,
    Cancel = 0x04,
    Pause = 0x05,
    Resume = 0x06
};

enum ReadResult {
    Incomplete,
    Ready,
    Invalid
};

struct Packet {
    Type type = Header;
    QByteArray data;
};

const int HeaderSize = sizeof(qint32) + sizeof(char);
const qint32 MaxDataSize = 1024 * 1024;

QByteArray frame(Type type, const QByteArray &data = QByteArray());
bool writePacket(QTcpSocket *socket, Type type, const QByteArray &data = QByteArray());
ReadResult readPacket(QByteArray &buffer, Packet &packet, QString &error);
bool isSafeFileName(const QString &fileName);
bool isSafeFolderName(const QString &folderName);
QString normalizedFolderName(const QString &folderName);

}

#endif
