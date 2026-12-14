/*
 * Minimal stand-ins for the IP Helper declarations socket_source.c uses; see
 * windows.h in this directory for what the parse check is and is not.
 */
#ifndef GHOTI_IO_GCU_WIN32_STUBS_IPHLPAPI_H
#define GHOTI_IO_GCU_WIN32_STUBS_IPHLPAPI_H

#include "netioapi.h"

DWORD GetBestInterfaceEx(struct sockaddr * pDestAddr, DWORD * pdwBestIfIndex);

#endif // GHOTI_IO_GCU_WIN32_STUBS_IPHLPAPI_H
