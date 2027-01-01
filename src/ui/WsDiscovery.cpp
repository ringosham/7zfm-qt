// WsDiscovery.cpp -- see WsDiscovery.h.

#include "WsDiscovery.h"

#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUdpSocket>
#include <QUrl>
#include <QUuid>
#include <QXmlStreamReader>

// devices wait a random time before they answer: 0.5 s at most, but Windows
// often 2 s
static const int kListenMs = 2500;
static const int kMaxMs = 4000;
static const int kNumDevicesMax = 500;
static const qint64 kAnswerSizeMax = 1 << 16;

static const char * const kDiscovery = "http://schemas.xmlsoap.org/ws/2005/04/discovery";

static QByteArray Envelope(const QString &to, const QString &action, const QString &body)
{
  return QStringLiteral("<?xml version=\"1.0\" encoding=\"utf-8\"?>"
      "<soap:Envelope xmlns:soap=\"http://www.w3.org/2003/05/soap-envelope\""
      " xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\""
      " xmlns:wsd=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\""
      " xmlns:wsdp=\"http://schemas.xmlsoap.org/ws/2006/02/devprof\">"
      "<soap:Header><wsa:To>%1</wsa:To><wsa:Action>%2</wsa:Action><wsa:MessageID>urn:uuid:%3</wsa:MessageID>"
      "<wsa:ReplyTo><wsa:Address>http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous</wsa:Address></wsa:ReplyTo>"
      "</soap:Header><soap:Body>%4</soap:Body></soap:Envelope>")
      .arg(to.toHtmlEscaped(), action, QUuid::createUuid().toString(QUuid::WithoutBraces), body).toUtf8();
}

static QByteArray DiscoveryMessage(const char *action, const QString &body)
{
  return Envelope(QStringLiteral("urn:schemas-xmlsoap-org:ws:2005:04:discovery"),
      QLatin1String(kDiscovery) + QLatin1Char('/') + QLatin1String(action), body);
}

// "NAME/Workgroup:GROUP" or "NAME\Domain:DOMAIN", in the details' <Computer>
static QString ComputerName(const QByteArray &xml)
{
  QXmlStreamReader r(xml);
  while (!r.atEnd())
    if (r.readNext() == QXmlStreamReader::StartElement && r.name() == QLatin1String("Computer"))
    {
      QString s = r.readElementText(QXmlStreamReader::SkipChildElements);
      for (qsizetype i = 0; i < s.size(); i++)
        if (s[i] == QLatin1Char('/') || s[i] == QLatin1Char('\\'))
          s.truncate(i);
      s = s.simplified();
      return s.size() <= 255 ? s : QString();
    }
  return QString();
}

WsDiscovery::WsDiscovery(QObject *parent): QObject(parent),
    _target(QStringLiteral("239.255.255.250")), _port(3702)
{
  // the tests' own "network": ADDRESS:PORT
  const QString test = qEnvironmentVariable("Z7QT_TEST_WSD");
  QList<QHostAddress> from;
  if (!test.isEmpty())
  {
    _target = QHostAddress(test.section(QLatin1Char(':'), 0, 0));
    _port = test.section(QLatin1Char(':'), 1).toUShort();
    from << QHostAddress(QHostAddress::LocalHost);
  }
  else
    for (const QNetworkInterface &i : QNetworkInterface::allInterfaces())
    {
      const QNetworkInterface::InterfaceFlags f = i.flags();
      if (!(f & QNetworkInterface::IsRunning) || !(f & QNetworkInterface::CanMulticast)
          || (f & QNetworkInterface::IsLoopBack))
        continue;
      for (const QNetworkAddressEntry &a : i.addressEntries())
        if (a.ip().protocol() == QAbstractSocket::IPv4Protocol)
        {
          // (the system sends from this address through its interface)
          from << a.ip();
          break;
        }
    }

  _http.setProxy(QNetworkProxy::NoProxy);
  for (const QHostAddress &a : from)
  {
    auto *s = new QUdpSocket(this);
    s->setProxy(QNetworkProxy::NoProxy);
    if (!s->bind(a, 0))
    {
      delete s;
      continue;
    }
    if (test.isEmpty())
      for (const QNetworkInterface &i : QNetworkInterface::allInterfaces())
        for (const QNetworkAddressEntry &e : i.addressEntries())
          if (e.ip() == a)
            s->setMulticastInterface(i);
    connect(s, &QUdpSocket::readyRead, this, [this, s]() { Read(s); });
    _sockets << s;
  }
  Probe();
  // once more, as a packet can get lost
  QTimer::singleShot(250, this, &WsDiscovery::Probe);
  QTimer::singleShot(_sockets.isEmpty() ? 0 : kListenMs, this, [this]() { _isListening = false; CheckFinished(); });
  QTimer::singleShot(kMaxMs, this, &WsDiscovery::Finish);
}

void WsDiscovery::Probe()
{
  const QByteArray m = DiscoveryMessage("Probe", QStringLiteral("<wsd:Probe><wsd:Types>wsdp:Device</wsd:Types></wsd:Probe>"));
  for (QUdpSocket *s : _sockets)
    s->writeDatagram(m, _target, _port);
}

void WsDiscovery::Read(QUdpSocket *socket)
{
  while (socket->hasPendingDatagrams() && !_isFinished)
  {
    QHostAddress sender;
    QByteArray data(qMax<qint64>(0, socket->pendingDatagramSize()), 0);
    if (socket->readDatagram(data.data(), data.size(), &sender) < 0)
      return;
    QXmlStreamReader r(data);
    QString id, types, addresses;
    bool isMatch = false;
    // the matches of a ProbeMatches or a ResolveMatches
    while (!r.atEnd())
    {
      const QXmlStreamReader::TokenType t = r.readNext();
      const bool isMatchElement = r.name() == QLatin1String("ProbeMatch") || r.name() == QLatin1String("ResolveMatch");
      if (t == QXmlStreamReader::StartElement)
      {
        if (isMatchElement)
        {
          isMatch = true;
          id.clear();
          types.clear();
          addresses.clear();
        }
        else if (isMatch && r.name() == QLatin1String("Address"))
          id = r.readElementText(QXmlStreamReader::SkipChildElements).trimmed();
        else if (isMatch && r.name() == QLatin1String("Types"))
          types = r.readElementText(QXmlStreamReader::SkipChildElements);
        else if (isMatch && r.name() == QLatin1String("XAddrs"))
          addresses = r.readElementText(QXmlStreamReader::SkipChildElements);
      }
      else if (t == QXmlStreamReader::EndElement && isMatchElement)
      {
        isMatch = false;
        if (id.isEmpty() || (!_devices.contains(id) && _devices.size() >= kNumDevicesMax))
          continue;
        CDevice &d = _devices[id];
        // one device answers for itself only
        if (d.Sender.isNull())
          d.Sender = sender;
        else if (d.Sender != sender)
          continue;
        // printers and others answer too; the types are "prefix:Name"
        for (const QString &type : types.simplified().split(QLatin1Char(' ')))
          if (type.section(QLatin1Char(':'), -1) == QLatin1String("Computer"))
            d.IsComputer = true;
        if (!d.IsComputer || d.IsAsked)
          continue;
        if (!addresses.trimmed().isEmpty())
          AskName(id, addresses);
        else if (!d.IsResolving)
        {
          d.IsResolving = true;
          socket->writeDatagram(DiscoveryMessage("Resolve",
              QStringLiteral("<wsd:Resolve><wsa:EndpointReference><wsa:Address>%1</wsa:Address></wsa:EndpointReference></wsd:Resolve>")
                  .arg(id.toHtmlEscaped())), _target, _port);
        }
      }
    }
  }
}

void WsDiscovery::AskName(const QString &id, const QString &addresses)
{
  CDevice &d = _devices[id];
  for (const QString &a : addresses.simplified().split(QLatin1Char(' ')))
  {
    const QUrl url(a);
    if (url.scheme() != QLatin1String("http") || QHostAddress(url.host()) != d.Sender)
      continue;
    d.IsAsked = true;
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/soap+xml"));
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("WSDAPI"));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    QNetworkReply *reply = _http.post(request,
        Envelope(id, QStringLiteral("http://schemas.xmlsoap.org/ws/2004/09/transfer/Get"), QString()));
    _numRequests++;
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 received) {
      if (received > kAnswerSizeMax)
        reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, id]() {
      if (reply->error() == QNetworkReply::NoError)
        _devices[id].Name = ComputerName(reply->readAll());
      reply->deleteLater();
      _numRequests--;
      CheckFinished();
    });
    return;
  }
}

void WsDiscovery::CheckFinished()
{
  if (!_isListening && _numRequests == 0)
    Finish();
}

void WsDiscovery::Finish()
{
  if (_isFinished)
    return;
  _isFinished = true;
  emit Finished();
}

QList<WsDiscovery::CComputer> WsDiscovery::Computers() const
{
  QList<CComputer> res;
  for (const CDevice &d : _devices)
  {
    if (!d.IsComputer)
      continue;
    const QString host = d.Sender.toString();
    res.append({ d.Name.isEmpty() ? host : d.Name, host });
  }
  return res;
}
