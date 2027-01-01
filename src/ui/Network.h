// Network.h -- network addresses (smb://, sftp:// ...) as local paths, and
// the servers in the network, for the "Network" folder (fm/NetworkFolder.h).
//
// The servers themselves are left to the desktop: KDE's kio-fuse, or GVfs on
// the GTK desktops, shows them as folders below /run/user. Both are asked at
// run time, so neither is needed for anything else.

#ifndef Z7QT_NETWORK_H
#define Z7QT_NETWORK_H

#include <QString>
#include <QStringList>

// an address of a server, in one of the schemes below
bool IsNetworkUrl(const QString &text);

// The local path for it, which ends with '/' for a folder. Waits for the
// server, with the window blocked, as KioFuseLocalPath(). Empty: (error) says
// why not, or (isServer) the address is a server that has only its shares as
// folders, see FindNetworkShares().
QString MountNetworkUrl(const QString &text, QString &error, bool &isServer);

struct CFoundPlace
{
  QString Name;
  QString Url;
};

// What answers WS-Discovery (WsDiscovery.h) or announces itself by DNS-SD
// (Avahi). false: nothing was found, and (error) says why Avahi couldn't help
bool FindNetworkServers(QList<CFoundPlace> &places, QString &error);
// a server's shares, by GVfs
bool FindNetworkShares(const QString &url, QList<CFoundPlace> &places, QString &error);

#endif
