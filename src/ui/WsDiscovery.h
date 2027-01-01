// WsDiscovery.h -- the computers in the network that Windows lists in its own
// "Network" folder: WS-Discovery, which Windows, many NAS and Samba servers
// with wsdd answer. No service is needed for it, unlike for DNS-SD (Avahi).
//
// A question goes to all devices of each local network (UDP multicast, port
// 3702). A computer's answer can lack its address for the details, which a
// second question to it gets; its name is there, over HTTP.
//
// Anything in the network can answer, so the answers are only looked at, for
// a name, and no address but the sender's own is asked.

#ifndef Z7QT_WS_DISCOVERY_H
#define Z7QT_WS_DISCOVERY_H

#include <QHash>
#include <QHostAddress>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>

class QUdpSocket;

class WsDiscovery : public QObject
{
  Q_OBJECT
public:
  struct CComputer
  {
    QString Name;  // its address if it doesn't tell
    QString Host;  // its address
  };

  // starts asking; needs an event loop until Finished(), 4 s at most
  explicit WsDiscovery(QObject *parent = nullptr);
  bool IsFinished() const { return _isFinished; }
  QList<CComputer> Computers() const;

signals:
  void Finished();

private:
  struct CDevice
  {
    QHostAddress Sender;
    QString Name;
    bool IsComputer = false;
    bool IsResolving = false;
    bool IsAsked = false;  // for its name
  };
  QHash<QString, CDevice> _devices;  // by the id it has for itself
  QList<QUdpSocket *> _sockets;
  QNetworkAccessManager _http;
  QHostAddress _target;
  quint16 _port;
  int _numRequests = 0;
  bool _isListening = true;
  bool _isFinished = false;

  void Probe();
  void Read(QUdpSocket *socket);
  void AskName(const QString &id, const QString &addresses);
  void CheckFinished();
  void Finish();
};

#endif
