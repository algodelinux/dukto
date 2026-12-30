#include <QtTest>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>

#include "network/buddymessage.h"
#include "network/filedata.h"
#include "network/receiver.h"

namespace {
template<typename T>
void appendNative(QByteArray &bytes, const T &value)
{
    bytes.append(reinterpret_cast<const char *>(&value), sizeof(value));
}

QByteArray makeSession(const QString &name, const QByteArray &payload, qint64 declaredSize = -1)
{
    QByteArray bytes;
    const qint64 elements = 1;
    const qint64 totalSize = payload.size();
    const qint64 elementSize = declaredSize < 0 ? payload.size() : declaredSize;
    appendNative(bytes, elements);
    appendNative(bytes, totalSize);
    bytes.append(name.toUtf8());
    bytes.append('\0');
    appendNative(bytes, elementSize);
    bytes.append(payload);
    return bytes;
}
}

class NetworkTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void buddyMessageCopyPreservesPort();
    void buddyMessageRejectsTruncatedPort();
    void buddyMessageUsesLittleEndianPort();
    void fileDataCopiesHaveIndependentReaders();
    void fileDataSkipsDirectorySymlinks();
    void receiverAcceptsValidFile();
    void receiverRejectsTraversal();
    void receiverRemovesPartialFileOnDisconnect();

private:
    Receiver *connectReceiver(const QString &destDir, QTcpServer &server, QTcpSocket &client);
};

Receiver *NetworkTest::connectReceiver(const QString &destDir, QTcpServer &server, QTcpSocket &client)
{
    if (!server.listen(QHostAddress::LocalHost, 0)) {
        return nullptr;
    }
    client.connectToHost(QHostAddress::LocalHost, server.serverPort());
    if (!client.waitForConnected(1000) || !server.waitForNewConnection(1000)) {
        return nullptr;
    }
    QTcpSocket *socket = server.nextPendingConnection();
    return socket == nullptr ? nullptr : new Receiver(socket, destDir);
}

void NetworkTest::buddyMessageCopyPreservesPort()
{
    const BuddyMessage original(BuddyMessage::MSG_HELLO_PORT_UNICAST, 56780, QStringLiteral("peer"));
    const BuddyMessage copy(original);
    QCOMPARE(copy.getType(), original.getType());
    QCOMPARE(copy.getPort(), quint16(56780));
    QCOMPARE(copy.getSignature(), QStringLiteral("peer"));
}

void NetworkTest::buddyMessageRejectsTruncatedPort()
{
    QByteArray data;
    data.append(static_cast<char>(BuddyMessage::MSG_HELLO_PORT_BROADCAST));
    data.append(static_cast<char>(0x01));
    QVERIFY(!BuddyMessage::parse(data).isValid());
}

void NetworkTest::buddyMessageUsesLittleEndianPort()
{
    const quint16 port = 56780;
    const BuddyMessage message(BuddyMessage::MSG_HELLO_PORT_UNICAST, port, QStringLiteral("peer"));
    const QByteArray data = message.serialize();
    QCOMPARE(static_cast<quint8>(data.at(1)), static_cast<quint8>(port & 0xff));
    QCOMPARE(static_cast<quint8>(data.at(2)), static_cast<quint8>((port >> 8) & 0xff));
    QCOMPARE(BuddyMessage::parse(data).getPort(), port);
}

void NetworkTest::fileDataCopiesHaveIndependentReaders()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath(QStringLiteral("data.txt"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("abcdef"), qint64(6));
    file.close();

    qint64 totalSize = 0;
    QString error;
    const QList<FileData> list = FileData::generateList(QStringList(path), totalSize, error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(list.size(), 1);

    FileData original = list.first();
    QVERIFY(original.open());
    QCOMPARE(original.read(2), QByteArray("ab"));
    FileData copy(original);
    QVERIFY(copy.open());
    original.close();
    QCOMPARE(copy.read(6), QByteArray("abcdef"));
    copy.close();

    FileData assigned = list.first();
    QVERIFY(assigned.open());
    assigned = copy;
    QVERIFY(assigned.open());
    QCOMPARE(assigned.read(6), QByteArray("abcdef"));
}

void NetworkTest::fileDataSkipsDirectorySymlinks()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QFile file(temp.filePath(QStringLiteral("data.txt")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("data");
    file.close();
    const QString linkPath = temp.filePath(QStringLiteral("loop"));
    if (!QFile::link(temp.path(), linkPath) || !QFileInfo(linkPath).isSymLink()) {
        QSKIP("Symbolic links are not available");
    }

    qint64 totalSize = 0;
    QString error;
    const QList<FileData> list = FileData::generateList(QStringList(temp.path()), totalSize, error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    for (const FileData &item : list) {
        QVERIFY(!item.getName().contains(QStringLiteral("loop")));
    }
}

void NetworkTest::receiverAcceptsValidFile()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QTcpServer server;
    QTcpSocket client;
    Receiver *receiver = connectReceiver(temp.path(), server, client);
    QVERIFY(receiver != nullptr);
    QSignalSpy completedSpy(receiver, &Receiver::completed);
    QSignalSpy abortedSpy(receiver, &Receiver::aborted);
    QSignalSpy fileSpy(receiver, &Receiver::fileReceived);

    client.write(makeSession(QStringLiteral("hello.txt"), QByteArray("abc")));
    client.flush();
    QTRY_VERIFY(completedSpy.count() == 1);
    QCOMPARE(abortedSpy.count(), 0);
    QCOMPARE(fileSpy.count(), 1);
    QFile received(temp.filePath(QStringLiteral("hello.txt")));
    QVERIFY(received.open(QIODevice::ReadOnly));
    QCOMPARE(received.readAll(), QByteArray("abc"));
    delete receiver;
}

void NetworkTest::receiverRejectsTraversal()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString destDir = temp.filePath(QStringLiteral("received"));
    QVERIFY(QDir().mkpath(destDir));
    QTcpServer server;
    QTcpSocket client;
    Receiver *receiver = connectReceiver(destDir, server, client);
    QVERIFY(receiver != nullptr);
    QSignalSpy completedSpy(receiver, &Receiver::completed);
    QSignalSpy abortedSpy(receiver, &Receiver::aborted);

    client.write(makeSession(QStringLiteral("../escape.txt"), QByteArray("x")));
    client.flush();
    QTRY_VERIFY(abortedSpy.count() == 1);
    QCOMPARE(completedSpy.count(), 0);
    QVERIFY(!QFile::exists(temp.filePath(QStringLiteral("escape.txt"))));
    delete receiver;
}

void NetworkTest::receiverRemovesPartialFileOnDisconnect()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QTcpServer server;
    QTcpSocket client;
    Receiver *receiver = connectReceiver(temp.path(), server, client);
    QVERIFY(receiver != nullptr);
    QSignalSpy completedSpy(receiver, &Receiver::completed);
    QSignalSpy abortedSpy(receiver, &Receiver::aborted);

    client.write(makeSession(QStringLiteral("partial.txt"), QByteArray("x"), 3));
    client.flush();
    client.waitForBytesWritten(1000);
    client.disconnectFromHost();
    QTRY_VERIFY(abortedSpy.count() == 1);
    QCOMPARE(completedSpy.count(), 0);
    QVERIFY(!QFile::exists(temp.filePath(QStringLiteral("partial.txt"))));
    delete receiver;
}

QTEST_GUILESS_MAIN(NetworkTest)

#include "tst_network.moc"
