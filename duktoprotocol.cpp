/* DUKTO - A simple, fast and multi-platform file transfer tool for LAN users
 * Copyright (C) 2011 Emanuele Colombo
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111-1307, USA.
 */

#include "duktoprotocol.h"

#if defined(Q_OS_WIN)
    #include <windows.h>
#endif

#include <QStringList>
#include <QFileInfo>
#include <QDir>
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QDebug>

#include "network/messenger.h"
#include "network/receiver.h"
#include "network/sender.h"
#include "network/lanshareprotocol.h"
#include "platform.h"
#include "settings.h"

#define DEFAULT_UDP_PORT 4644
#define DEFAULT_TCP_PORT 4644

enum MSG_TYPE {
    MSG_HELLO_BROADCAST = 0x01,
    MSG_HELLO_UNICAST = 0x02,
    MSG_GOODBYE = 0x03,
    MSG_HELLO_PORT_BROADCAST = 0x04,
    MSG_HELLO_PORT_UNICAST = 0x05
};

DuktoProtocol::DuktoProtocol(QObject *parent)
    : QObject(parent), mLocalTcpPort(DEFAULT_TCP_PORT)
{
    mLanShareProtocol = new LanShareProtocol(gSettings->lanShareDeviceId(), Platform::getUsername(),
                                             Platform::getPlatformName(), LanShareProtocol::DefaultBroadcastPort,
                                             LanShareProtocol::DefaultTransferPort, this);
    connect(mLanShareProtocol, &LanShareProtocol::peerListAdded, this, &DuktoProtocol::peerListAdded);
    connect(mLanShareProtocol, &LanShareProtocol::peerListRemoved, this, &DuktoProtocol::peerListRemoved);
    connect(mLanShareProtocol, &LanShareProtocol::sendFileComplete, this, &DuktoProtocol::sendFileComplete);
    connect(mLanShareProtocol, &LanShareProtocol::sendFileError, this, &DuktoProtocol::sendFileError);
    connect(mLanShareProtocol, &LanShareProtocol::sendFileAborted, this, &DuktoProtocol::sendFileAborted);
    connect(mLanShareProtocol, &LanShareProtocol::receiveStarted, this, &DuktoProtocol::receiveStarted);
    connect(mLanShareProtocol, &LanShareProtocol::receiveCompleted, this, &DuktoProtocol::receiveCompleted);
    connect(mLanShareProtocol, &LanShareProtocol::receiveAborted, this, &DuktoProtocol::receiveAborted);
    connect(mLanShareProtocol, &LanShareProtocol::receiveFileCompleted, this, &DuktoProtocol::receiveFileCompleted);
    connect(mLanShareProtocol, &LanShareProtocol::transferStatusUpdate, this, &DuktoProtocol::transferStatusUpdate);
    connect(mLanShareProtocol, &LanShareProtocol::transferItemUpdate, this, &DuktoProtocol::transferItemUpdate);
}

DuktoProtocol::~DuktoProtocol()
{
    closeServers();
    delete mLanShareProtocol;
    delete mSender;
    delete mReceiver;
    delete mMessenger;
    delete mTcpServer;
}

bool DuktoProtocol::setupUdpServer(quint16 port, QString &error)
{
    if (mMessenger == nullptr) {
        mMessenger = new Messenger(DEFAULT_UDP_PORT, this);
        connect(mMessenger, &Messenger::buddyFound, this, &DuktoProtocol::peerListAdded, Qt::QueuedConnection);
        connect(mMessenger, &Messenger::buddyGone, this, &DuktoProtocol::peerListRemoved, Qt::QueuedConnection);
    }
    if (mMessenger->start(port, error) == false) {
        return false;
    }
    QString lanShareError;
    if (mLanShareProtocol->setup(lanShareError) == false) {
        qWarning() << lanShareError;
    }
    return true;
}

bool DuktoProtocol::setupTcpServer(quint16 port, QString &error)
{
    if (mTcpServer == nullptr) {
        mTcpServer = new QTcpServer(this);
        mTcpServer->setProxy(QNetworkProxy::NoProxy);
    }
    if (mTcpServer->isListening()) {
        if (mLocalTcpPort == port) {
            return true;
        }
        mTcpServer->close();
    }
    mLocalTcpPort = port;
    if (mTcpServer->listen(QHostAddress::AnyIPv4, port) == false) {
        switch (mTcpServer->serverError()) {
            case QAbstractSocket::AddressInUseError:
                error = QStringLiteral("The TCP port %1 has been occupied by another application. Please quit that application and try again.").arg(QString::number(port));
                break;
            default:
                error = QStringLiteral("Can not use TCP port %1. %2").arg(QString::number(port), mTcpServer->errorString());
        }
        return false;
    }
    connect(mTcpServer, &QTcpServer::newConnection, this, &DuktoProtocol::newIncomingConnection, Qt::UniqueConnection);
    return true;
}

void DuktoProtocol::closeServers() {
    if (mMessenger != nullptr) {
        mMessenger->stop();
    }
    if (mTcpServer != nullptr) {
        mTcpServer->close();
    }
    if (mLanShareProtocol != nullptr) {
        mLanShareProtocol->close();
    }
}

void DuktoProtocol::greeting() {
    if (mMessenger != nullptr) {
        mMessenger->sayHello();
    }
    if (mLanShareProtocol != nullptr) {
        mLanShareProtocol->greeting();
    }
}

// Richiesta connessione TCP in ingresso
void DuktoProtocol::newIncomingConnection()
{
    while (mTcpServer->hasPendingConnections()) {
        QTcpSocket *s = mTcpServer->nextPendingConnection();
        if (s == nullptr) {
            continue;
        }
        if (mReceiver != nullptr || mSender != nullptr || mBlocked || mLanShareProtocol->isTransferActive()) {
            s->abort();
            s->deleteLater();
            continue;
        }

        Receiver *receiver = new Receiver(s, mDestDir, this);
        mReceiver = receiver;
        connect(receiver, &Receiver::progress, this, &DuktoProtocol::transferStatusUpdate);
        connect(receiver, &Receiver::itemProgress, this, &DuktoProtocol::transferItemUpdate);
        connect(receiver, &Receiver::dirReceived, this, &DuktoProtocol::receiveDirCompleted);
        connect(receiver, &Receiver::fileReceived, this, &DuktoProtocol::receiveFileCompleted);
        connect(receiver, &Receiver::textReceived, this, &DuktoProtocol::receiveTextCompleted);
        connect(receiver, &Receiver::aborted, this, [this, receiver](const QString &error) {
            receiver->deleteLater();
            if (mReceiver == receiver) {
                mReceiver = nullptr;
                emit receiveAborted(error);
            }
        });
        connect(receiver, &Receiver::completed, this, [this, receiver]() {
            receiver->deleteLater();
            if (mReceiver == receiver) {
                mReceiver = nullptr;
                emit receiveCompleted();
            }
        });

        emit receiveStarted(s->peerAddress().toString());
        receiver->start();
    }
}

void DuktoProtocol::createSender(const QString &ipDest, quint16 port) {
    Sender *sender = new Sender(ipDest, port, this);
    mSender = sender;
    connect(sender, &Sender::progress, this, &DuktoProtocol::transferStatusUpdate);
    connect(sender, &Sender::itemProgress, this, &DuktoProtocol::transferItemUpdate);
    connect(sender, &Sender::completed, this, [this, sender]() {
        sender->deleteLater();
        if (mSender == sender) {
            mSender = nullptr;
            emit sendFileComplete();
        }
    });
    connect(sender, &Sender::aborted, this, [this, sender](const QString &error) {
        sender->deleteLater();
        if (mSender == sender) {
            mSender = nullptr;
            emit sendFileError(error);
        }
    });
}

void DuktoProtocol::sendFile(const QString &ipDest, quint16 port, const QStringList &files,
                             Peer::Protocol protocol)
{
    if (port == 0) {
        port = protocol == Peer::LanShare ? LanShareProtocol::DefaultTransferPort : DEFAULT_TCP_PORT;
    }
    if (mReceiver != nullptr || mSender != nullptr || mLanShareProtocol->isTransferActive()) {
        emit sendFileError(QStringLiteral("Another transfer is already in progress"));
        return;
    }
    if (protocol == Peer::LanShare) {
        mLanShareProtocol->sendFiles(ipDest, port, files);
        return;
    }

    createSender(ipDest, port);
    mSender->sendFiles(files);
}

void DuktoProtocol::sendText(const QString &ipDest, quint16 port, const QString &text,
                             Peer::Protocol protocol)
{
    if (protocol == Peer::LanShare) {
        emit sendFileError(QStringLiteral("Text messages are not supported by LAN Share"));
        return;
    }
    if (port == 0) port = DEFAULT_TCP_PORT;

    if (mReceiver != nullptr || mSender != nullptr || mLanShareProtocol->isTransferActive()) {
        emit sendFileError(QStringLiteral("Another transfer is already in progress"));
        return;
    }

    createSender(ipDest, port);
    mSender->sendText(text);
}

void DuktoProtocol::sendScreen(const QString &ipDest, quint16 port, const QString &path,
                               Peer::Protocol protocol)
{
    if (port == 0) {
        port = protocol == Peer::LanShare ? LanShareProtocol::DefaultTransferPort : DEFAULT_TCP_PORT;
    }
    if (mReceiver != nullptr || mSender != nullptr || mLanShareProtocol->isTransferActive()) {
        emit sendFileError(QStringLiteral("Another transfer is already in progress"));
        return;
    }
    if (protocol == Peer::LanShare) {
        mLanShareProtocol->sendFile(ipDest, port, path, QStringLiteral("Screenshot.jpg"));
        return;
    }

    createSender(ipDest, port);
    mSender->sendFile(path, "Screenshot.jpg");
}

// Interrompe un trasferimento in corso (utilizzabile solo lato invio)
void DuktoProtocol::abortCurrentTransfer()
{
    // Abort current connection
    if (mSender != nullptr) {
        Sender *sender = mSender;
        mSender = nullptr;
        sender->abort();
        sender->deleteLater();
        emit sendFileAborted();
    } else if (mReceiver != nullptr) {
        Receiver *receiver = mReceiver;
        mReceiver = nullptr;
        receiver->abort();
        receiver->deleteLater();
        emit receiveAborted(QString());
    } else if (mLanShareProtocol->isTransferActive()) {
        mLanShareProtocol->abortCurrentTransfer();
    }
}

// Aggiorna il buddy name dell'utente locale
void DuktoProtocol::updateBuddy()
{
    if (mMessenger != nullptr) {
        mMessenger->sayGoodbye();
        mMessenger->sayHello();
    }
    mLanShareProtocol->setDeviceName(Platform::getUsername());
    mLanShareProtocol->greeting();
}

void DuktoProtocol::setDestDir(const QString &dir) {
#ifdef Q_OS_ANDROID
    mDestDir = dir;
#else
    mDestDir = QDir::cleanPath(dir);
    if (!mDestDir.endsWith(QChar('/'))) {
        mDestDir.append(QChar('/'));
    }
#endif
    mLanShareProtocol->setDestDir(dir);
}

void DuktoProtocol::blockInbound(bool block) {
    mBlocked = block;
    if (mMessenger != nullptr) {
        mMessenger->blockInbound(block);
    }
    mLanShareProtocol->blockInbound(block);
}
