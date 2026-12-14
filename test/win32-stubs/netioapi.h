/*
 * Minimal stand-ins for the IP Helper declarations socket_source.c uses; see
 * windows.h in this directory for what the parse check is and is not.
 */
#ifndef GHOTI_IO_GCU_WIN32_STUBS_NETIOAPI_H
#define GHOTI_IO_GCU_WIN32_STUBS_NETIOAPI_H

#include "windows.h"

typedef unsigned char UINT8;
typedef unsigned short ADDRESS_FAMILY;
typedef ULONG NET_IFINDEX;

typedef union _SOCKADDR_INET {
  SOCKADDR_IN Ipv4;
  SOCKADDR_IN6 Ipv6;
  ADDRESS_FAMILY si_family;
} SOCKADDR_INET;

typedef enum { IpDadStateDeprecated = 3, IpDadStatePreferred = 4 } NL_DAD_STATE;

typedef struct _MIB_UNICASTIPADDRESS_ROW {
  SOCKADDR_INET Address;
  NET_IFINDEX InterfaceIndex;
  UINT8 OnLinkPrefixLength;
  NL_DAD_STATE DadState;
} MIB_UNICASTIPADDRESS_ROW;

typedef struct _MIB_UNICASTIPADDRESS_TABLE {
  ULONG NumEntries;
  MIB_UNICASTIPADDRESS_ROW Table[1];
} MIB_UNICASTIPADDRESS_TABLE;

typedef enum {
  TUNNEL_TYPE_NONE = 0,
  TUNNEL_TYPE_DIRECT = 2,
  TUNNEL_TYPE_6TO4 = 11,
  TUNNEL_TYPE_ISATAP = 13,
  TUNNEL_TYPE_TEREDO = 14,
  TUNNEL_TYPE_IPHTTPS = 15,
} TUNNEL_TYPE;

typedef struct _MIB_IF_ROW2 {
  NET_IFINDEX InterfaceIndex;
  TUNNEL_TYPE TunnelType;
} MIB_IF_ROW2;

DWORD GetUnicastIpAddressTable(
  ADDRESS_FAMILY Family, MIB_UNICASTIPADDRESS_TABLE ** Table);
void FreeMibTable(void * Memory);
DWORD GetIfEntry2(MIB_IF_ROW2 * Row);

#endif // GHOTI_IO_GCU_WIN32_STUBS_NETIOAPI_H
