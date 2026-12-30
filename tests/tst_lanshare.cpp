#include <QtTest>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtEndian>

#include "network/lansharepacket.h"
#include "network/lanshareprotocol.h"
#include "network/lansharesender.h"

namespace {

void writeFile(const QString &path, const QByteArray &data)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return;
    }
    file.write(data);
}

QByteArray referenceTransfer(const QString &name, const QString &folder, const QByteArray &payload)
{
    QJsonObject header;
    header.insert(QStringLiteral("name"), name);
    header.insert(QStringLiteral("folder"), folder);
    header.insert(QStringLiteral("size"), static_cast<double>(payload.size()));
    QByteArray bytes = LanSharePacket::frame(LanSharePacket::Header,
                                              QJsonDocument(header).toJson(QJsonDocument::Compact));
    bytes.append(LanSharePacket::frame(LanSharePacket::Data, payload));
    bytes.append(LanSharePacket::frame(LanSharePacket::Finish));
    return bytes;
}

}

class LanShareTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void packetRoundTripAndFragmentation();
    void packetRejectsInvalidInput();
    void validatesPaths();
    void discoveryExchange();
    void senderEmitsReferenceFrames();
    void receiverAcceptsReferenceFrames();
    void receiverRejectsTraversal();
    void sendReceiveMultipleFiles();
};

void LanShareTest::packetRoundTripAndFragmentation()
{
    const QByteArray framed = LanSharePacket::frame(LanSharePacket::Data, QByteArray("abc"));
    QCOMPARE(framed.size(), 8);
    QCOMPARE(static_cast<quint8>(framed.at(0)), quint8(3));
    QCOMPARE(static_cast<quint8>(framed.at(1)), quint8(0));
    QCOMPARE(static_cast<quint8>(framed.at(2)), quint8(0));
    QCOMPARE(static_cast<quint8>(framed.at(3)), quint8(0));
    QCOMPARE(framed.at(4), static_cast<char>(LanSharePacket::Data));

    QByteArray buffer = framed.left(3);
    LanSharePacket::Packet packet;
    QString error;
    QCOMPARE(LanSharePacket::readPacket(buffer, packet, error), LanSharePacket::Incomplete);
    buffer.append(framed.mid(3));
    QCOMPARE(LanSharePacket::readPacket(buffer, packet, error), LanSharePacket::Ready);
    QCOMPARE(packet.type, LanSharePacket::Data);
    QCOMPARE(packet.data, QByteArray("abc"));
    QVERIFY(buffer.isEmpty());
}

void LanShareTest::packetRejectsInvalidInput()
{
    QByteArray buffer;
    const qint32 invalidSize = qToLittleEndian<qint32>(LanSharePacket::MaxDataSize + 1);
    buffer.append(reinterpret_cast<const char *>(&invalidSize), sizeof(invalidSize));
    buffer.append(static_cast<char>(LanSharePacket::Data));
    LanSharePacket::Packet packet;
    QString error;
    QCOMPARE(LanSharePacket::readPacket(buffer, packet, error), LanSharePacket::Invalid);

    buffer.clear();
    const qint32 zero = qToLittleEndian<qint32>(0);
    buffer.append(reinterpret_cast<const char *>(&zero), sizeof(zero));
    buffer.append(static_cast<char>(0x7f));
    QCOMPARE(LanSharePacket::readPacket(buffer, packet, error), LanSharePacket::Invalid);
    QVERIFY(LanSharePacket::frame(LanSharePacket::Data, QByteArray(LanSharePacket::MaxDataSize + 1, 'x')).isEmpty());
}

void LanShareTest::validatesPaths()
{
    QVERIFY(LanSharePacket::isSafeFileName(QStringLiteral("file.txt")));
    QVERIFY(!LanSharePacket::isSafeFileName(QStringLiteral("../file.txt")));
    QVERIFY(!LanSharePacket::isSafeFileName(QStringLiteral("folder/file.txt")));
    QVERIFY(!LanSharePacket::isSafeFileName(QStringLiteral("C:file.txt")));
    QVERIFY(LanSharePacket::isSafeFolderName(QStringLiteral("root\\subfolder")));
    QVERIFY(LanSharePacket::isSafeFolderName(QString()));
    QVERIFY(!LanSharePacket::isSafeFolderName(QStringLiteral("../root")));
    QVERIFY(!LanSharePacket::isSafeFolderName(QStringLiteral("/root")));
    QCOMPARE(LanSharePacket::normalizedFolderName(QStringLiteral("root\\subfolder")),
             QStringLiteral("root/subfolder"));
}

void LanShareTest::discoveryExchange()
{
    qRegisterMetaType<Peer>();
    LanShareProtocol first(QStringLiteral("first-id"), QStringLiteral("Alice"), QStringLiteral("Linux"), 0, 0);
    LanShareProtocol second(QStringLiteral("second-id"), QStringLiteral("Bob"), QStringLiteral("Windows"), 0, 0);
    QString error;
    QVERIFY2(first.setup(error, QHostAddress::LocalHost), qPrintable(error));
    QVERIFY2(second.setup(error, QHostAddress::LocalHost), qPrintable(error));
    QSignalSpy firstSpy(&first, &LanShareProtocol::peerListAdded);
    QSignalSpy secondSpy(&second, &LanShareProtocol::peerListAdded);

    QVERIFY(first.sendAnnouncement(QHostAddress::LocalHost, second.broadcastPort()));
    QTRY_VERIFY(secondSpy.count() == 1);
    const Peer firstPeer = qvariant_cast<Peer>(secondSpy.first().first());
    QCOMPARE(firstPeer.protocol, Peer::LanShare);
    QCOMPARE(firstPeer.name, QStringLiteral("Alice at LAN Share (Linux)"));

    QVERIFY(second.sendAnnouncement(QHostAddress::LocalHost, first.broadcastPort()));
    QTRY_VERIFY(firstSpy.count() == 1);
    const Peer secondPeer = qvariant_cast<Peer>(firstSpy.first().first());
    QCOMPARE(secondPeer.protocol, Peer::LanShare);
    QCOMPARE(secondPeer.name, QStringLiteral("Bob at LAN Share (Windows)"));
}

void LanShareTest::senderEmitsReferenceFrames()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath(QStringLiteral("hello.txt"));
    writeFile(path, QByteArray("abc"));

    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    LanShareSender sender(QStringLiteral("127.0.0.1"), server.serverPort(), QStringList(path));
    QSignalSpy completedSpy(&sender, &LanShareSender::completed);
    QSignalSpy abortedSpy(&sender, &LanShareSender::aborted);
    QByteArray buffer;
    QByteArray payload;
    QJsonObject header;
    bool finished = false;

    connect(&server, &QTcpServer::newConnection, &sender, [&]() {
        QTcpSocket *socket = server.nextPendingConnection();
        connect(socket, &QTcpSocket::readyRead, &sender, [&, socket]() {
            buffer.append(socket->readAll());
            while (true) {
                LanSharePacket::Packet packet;
                QString error;
                const LanSharePacket::ReadResult result = LanSharePacket::readPacket(buffer, packet, error);
                if (result != LanSharePacket::Ready) {
                    break;
                }
                if (packet.type == LanSharePacket::Header) {
                    header = QJsonDocument::fromJson(packet.data).object();
                } else if (packet.type == LanSharePacket::Data) {
                    payload.append(packet.data);
                } else if (packet.type == LanSharePacket::Finish) {
                    finished = true;
                    socket->disconnectFromHost();
                }
            }
        });
    });

    sender.start();
    QTRY_VERIFY(completedSpy.count() == 1);
    QCOMPARE(abortedSpy.count(), 0);
    QVERIFY(finished);
    QCOMPARE(payload, QByteArray("abc"));
    QCOMPARE(header.value(QStringLiteral("name")).toString(), QStringLiteral("hello.txt"));
    QCOMPARE(header.value(QStringLiteral("folder")).toString(), QString());
    QCOMPARE(header.value(QStringLiteral("size")).toDouble(), 3.0);
}

void LanShareTest::receiverAcceptsReferenceFrames()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    LanShareProtocol receiver(QStringLiteral("receiver"), QStringLiteral("Receiver"), QStringLiteral("Linux"), 0, 0);
    QString error;
    QVERIFY2(receiver.setup(error, QHostAddress::LocalHost), qPrintable(error));
    receiver.setDestDir(temp.path());
    QSignalSpy completedSpy(&receiver, &LanShareProtocol::receiveCompleted);
    QSignalSpy abortedSpy(&receiver, &LanShareProtocol::receiveAborted);
    QSignalSpy fileSpy(&receiver, &LanShareProtocol::receiveFileCompleted);

    QTcpSocket client;
    client.connectToHost(QHostAddress::LocalHost, receiver.transferPort());
    QVERIFY(client.waitForConnected(1000));
    client.write(referenceTransfer(QStringLiteral("reference.txt"), QStringLiteral("folder"), QByteArray("abc")));
    client.flush();
    QTRY_VERIFY(completedSpy.count() == 1);
    QCOMPARE(abortedSpy.count(), 0);
    QCOMPARE(fileSpy.count(), 1);
    QFile file(temp.filePath(QStringLiteral("folder/reference.txt")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("abc"));
}

void LanShareTest::receiverRejectsTraversal()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString destDir = temp.filePath(QStringLiteral("received"));
    QVERIFY(QDir().mkpath(destDir));
    LanShareProtocol receiver(QStringLiteral("receiver"), QStringLiteral("Receiver"), QStringLiteral("Linux"), 0, 0);
    QString error;
    QVERIFY2(receiver.setup(error, QHostAddress::LocalHost), qPrintable(error));
    receiver.setDestDir(destDir);
    QSignalSpy completedSpy(&receiver, &LanShareProtocol::receiveCompleted);
    QSignalSpy abortedSpy(&receiver, &LanShareProtocol::receiveAborted);

    QTcpSocket client;
    client.connectToHost(QHostAddress::LocalHost, receiver.transferPort());
    QVERIFY(client.waitForConnected(1000));
    client.write(referenceTransfer(QStringLiteral("../escape.txt"), QString(), QByteArray("x")));
    client.flush();
    QTRY_VERIFY(abortedSpy.count() == 1);
    QCOMPARE(completedSpy.count(), 0);
    QVERIFY(!QFile::exists(temp.filePath(QStringLiteral("escape.txt"))));
}

void LanShareTest::sendReceiveMultipleFiles()
{
    QTemporaryDir source;
    QTemporaryDir destination;
    QVERIFY(source.isValid());
    QVERIFY(destination.isValid());
    const QString firstPath = source.filePath(QStringLiteral("a.txt"));
    const QString emptyPath = source.filePath(QStringLiteral("empty.dat"));
    const QString rootPath = source.filePath(QStringLiteral("root"));
    QVERIFY(QDir().mkpath(rootPath + QStringLiteral("/sub")));
    writeFile(firstPath, QByteArray("alpha"));
    writeFile(emptyPath, QByteArray());
    writeFile(rootPath + QStringLiteral("/sub/b.txt"), QByteArray("beta"));

    LanShareProtocol receiver(QStringLiteral("receiver"), QStringLiteral("Receiver"), QStringLiteral("Linux"), 0, 0);
    QString error;
    QVERIFY2(receiver.setup(error, QHostAddress::LocalHost), qPrintable(error));
    receiver.setDestDir(destination.path());
    LanShareProtocol sender(QStringLiteral("sender"), QStringLiteral("Sender"), QStringLiteral("Linux"), 0, 0);
    QSignalSpy sendCompletedSpy(&sender, &LanShareProtocol::sendFileComplete);
    QSignalSpy sendErrorSpy(&sender, &LanShareProtocol::sendFileError);
    QSignalSpy receiveCompletedSpy(&receiver, &LanShareProtocol::receiveCompleted);
    QSignalSpy receiveErrorSpy(&receiver, &LanShareProtocol::receiveAborted);
    QSignalSpy fileSpy(&receiver, &LanShareProtocol::receiveFileCompleted);

    sender.sendFiles(QStringLiteral("127.0.0.1"), receiver.transferPort(),
                     QStringList() << firstPath << emptyPath << rootPath);
    QTRY_VERIFY(sendCompletedSpy.count() == 1);
    QCOMPARE(sendErrorSpy.count(), 0);
    QCOMPARE(receiveErrorSpy.count(), 0);
    QCOMPARE(fileSpy.count(), 3);
    QCOMPARE(receiveCompletedSpy.count(), 3);

    QFile first(destination.filePath(QStringLiteral("a.txt")));
    QVERIFY(first.open(QIODevice::ReadOnly));
    QCOMPARE(first.readAll(), QByteArray("alpha"));
    QVERIFY(QFile::exists(destination.filePath(QStringLiteral("empty.dat"))));
    QCOMPARE(QFileInfo(destination.filePath(QStringLiteral("empty.dat"))).size(), qint64(0));
    QFile nested(destination.filePath(QStringLiteral("root/sub/b.txt")));
    QVERIFY(nested.open(QIODevice::ReadOnly));
    QCOMPARE(nested.readAll(), QByteArray("beta"));
}

QTEST_GUILESS_MAIN(LanShareTest)

#include "tst_lanshare.moc"
