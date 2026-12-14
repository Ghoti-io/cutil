/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io CUtil.
 *
 * Ghoti.io CUtil is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io CUtil is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// SOCK_CLOEXEC is not in strict ISO C.
#ifndef _WIN32
#define _GNU_SOURCE
#endif

/**
 * @file
 *
 * The source address the system would use for a destination, and what it
 * says about that address.  See socket.h for the contract.
 *
 * The source is found the same way everywhere: connect a datagram socket,
 * which sends nothing, and read its local address.  What is said *about* the
 * address is read per system: netlink on Linux, the IP Helper API on
 * Windows, getifaddrs() elsewhere (which
 * `GCU_SOCKET_SOURCE_PORTABLE` selects on Linux too, so that the code is
 * built and run by a test).
 *
 * `GCU_SOCKET_SOURCE_PLANT_NO_STATE`, `..._NO_CONNECT` and `..._KEEP_ERROR`
 * compile one deliberate defect in each, for `make check-network-defects`.
 */

#include <string.h>

#include <ghoti.io/cutil/macros.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#endif

#include <ghoti.io/cutil/socket.h>

#include "socket_internal.h"

#ifndef _WIN32
#include <errno.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

// _WIN32 first: the Windows parse check defines it on a Linux host.
#if defined(__linux__) && !defined(_WIN32) \
  && !defined(GCU_SOCKET_SOURCE_PORTABLE)
#define GCU_SOURCE_NETLINK 1
#include "socket_source_internal.h"
#elif !defined(_WIN32)
#include <ifaddrs.h>
#include <net/if.h>
#ifdef __APPLE__
#include <net/if_dl.h>
#include <net/if_types.h>
#include <netinet6/in6_var.h>
#include <sys/ioctl.h>
#endif
#endif

// The discard service's port, for a destination given without one: some
// systems refuse to connect a datagram socket to port 0.
#define GCU_SOURCE_ANY_PORT 9

/** Entries read with one pass over the system's tables. */
#define GCU_SOURCE_BATCH 32

//
// The source address itself.
//

/**
 * Fill one entry's address by connecting a datagram socket to the
 * destination.  False when no socket could be made at all.
 */
static bool gcu_source_address(
  const GCU_Socket_Address * destination, GCU_Socket_Source * entry) {
  memset(entry, 0, sizeof(*entry));
  entry->size = sizeof(*entry);
  entry->address.size = sizeof(entry->address);
  entry->address.family = destination->family;

  GCU_Socket_Address target = *destination;
  target.size = sizeof(target);
  if (!target.port) {
    target.port = GCU_SOURCE_ANY_PORT;
  }
  struct sockaddr_storage storage;
  int length = 0;
  gcu_socket_address_to_native_(&target, &storage, &length);
  int family = target.family == GCU_SOCKET_IPV4 ? AF_INET : AF_INET6;

#ifdef _WIN32
  SOCKET fd = WSASocketW(family, SOCK_DGRAM, IPPROTO_UDP, NULL, 0,
    WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
  if (fd == INVALID_SOCKET) {
    int error = WSAGetLastError();
    entry->os_error = error;
    SetLastError((DWORD)error);
    return error == WSAEAFNOSUPPORT || error == WSAEPROTONOSUPPORT;
  }
  int name_length = (int)sizeof(storage);
#else
#ifdef SOCK_CLOEXEC
  int fd = socket(family, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);
#else
  int fd = socket(family, SOCK_DGRAM, IPPROTO_UDP);
#endif
  if (fd < 0) {
    entry->os_error = errno;
    return errno == EAFNOSUPPORT || errno == EPROTONOSUPPORT;
  }
  socklen_t name_length = sizeof(storage);
#endif

  bool connected = connect(fd, (struct sockaddr *)&storage, length) == 0;
#ifdef GCU_SOCKET_SOURCE_PLANT_NO_CONNECT
  connected = true;
#endif
  if (connected
      && getsockname(fd, (struct sockaddr *)&storage, &name_length) == 0
      && gcu_socket_address_from_native_(
        &storage, (int)name_length, &entry->address)) {
    entry->address.port = 0;
    entry->available = true;
  }
  else {
#ifdef _WIN32
    entry->os_error = WSAGetLastError();
#else
    entry->os_error = errno;
#endif
#ifdef GCU_SOCKET_SOURCE_PLANT_KEEP_ERROR
    entry->os_error = 0;
#endif
  }
#ifdef _WIN32
  closesocket(fd);
#else
  close(fd);
#endif
  return true;
}

//
// What the system says about those addresses.
//

#if defined(GCU_SOURCE_NETLINK)

/** A request and room for one datagram of a reply. */
typedef union GCU_Source_Buffer {
  struct nlmsghdr header;
  unsigned char bytes[8192];
} GCU_Source_Buffer;

typedef struct GCU_Source_Netlink {
  int fd;
  uint32_t sequence;
  GCU_Source_Buffer buffer;
} GCU_Source_Netlink;

/**
 * Send the request built in the buffer.  False when the kernel refused.
 */
static bool gcu_source_send(GCU_Source_Netlink * link) {
  struct sockaddr_nl kernel;
  memset(&kernel, 0, sizeof(kernel));
  kernel.nl_family = AF_NETLINK;
  link->buffer.header.nlmsg_seq = ++link->sequence;
  return sendto(link->fd, link->buffer.bytes, link->buffer.header.nlmsg_len, 0,
    (struct sockaddr *)&kernel, sizeof(kernel)) >= 0;
}

/**
 * Receive one datagram of the reply into the buffer: its length, or 0.
 * The kernel answers as the request is read, so nothing is waited for.
 */
static size_t gcu_source_receive(GCU_Source_Netlink * link) {
  for (;;) {
    ssize_t got = recv(
      link->fd, link->buffer.bytes, sizeof(link->buffer.bytes), MSG_DONTWAIT);
    if (got >= 0) {
      return (size_t)got;
    }
    if (errno != EINTR) {
      return 0;
    }
  }
}

/** The message at @p at, when the datagram holds all of it. */
static const struct nlmsghdr * gcu_source_message(
  const GCU_Source_Netlink * link, size_t length, size_t at) {
  if (at + sizeof(struct nlmsghdr) > length) {
    return NULL;
  }
  const struct nlmsghdr * message =
    (const struct nlmsghdr *)(const void *)(link->buffer.bytes + at);
  if (message->nlmsg_len < sizeof(struct nlmsghdr)
      || message->nlmsg_len > length - at) {
    return NULL;
  }
  return message;
}

/** The outgoing interface the routing table picks for a destination. */
static uint32_t gcu_source_route(
  GCU_Source_Netlink * link, const GCU_Socket_Address * destination) {
  size_t width = destination->family == GCU_SOCKET_IPV4 ? 4 : 16;
  memset(&link->buffer, 0, 128);
  size_t at = gcu_source_align_(sizeof(struct nlmsghdr));
  struct rtmsg route;
  memset(&route, 0, sizeof(route));
  route.rtm_family =
    destination->family == GCU_SOCKET_IPV4 ? AF_INET : AF_INET6;
  route.rtm_dst_len = (unsigned char)(width * 8);
  memcpy(link->buffer.bytes + at, &route, sizeof(route));
  at += gcu_source_align_(sizeof(route));

  struct rtattr attribute;
  attribute.rta_type = RTA_DST;
  attribute.rta_len =
    (unsigned short)(gcu_source_align_(sizeof(attribute)) + width);
  memcpy(link->buffer.bytes + at, &attribute, sizeof(attribute));
  memcpy(link->buffer.bytes + at + gcu_source_align_(sizeof(attribute)),
    destination->bytes, width);
  at += gcu_source_align_(attribute.rta_len);
  if (destination->scope_id && destination->family == GCU_SOCKET_IPV6) {
    attribute.rta_type = RTA_OIF;
    attribute.rta_len = (unsigned short)(
      gcu_source_align_(sizeof(attribute)) + sizeof(uint32_t));
    memcpy(link->buffer.bytes + at, &attribute, sizeof(attribute));
    memcpy(link->buffer.bytes + at + gcu_source_align_(sizeof(attribute)),
      &destination->scope_id, sizeof(uint32_t));
    at += gcu_source_align_(attribute.rta_len);
  }
  link->buffer.header.nlmsg_len = (uint32_t)at;
  link->buffer.header.nlmsg_type = RTM_GETROUTE;
  link->buffer.header.nlmsg_flags = NLM_F_REQUEST;
  if (!gcu_source_send(link)) {
    return 0;
  }

  size_t length = gcu_source_receive(link);
  const struct nlmsghdr * reply = gcu_source_message(link, length, 0);
  size_t fixed = gcu_source_align_(sizeof(struct nlmsghdr))
    + gcu_source_align_(sizeof(struct rtmsg));
  if (!reply || reply->nlmsg_type != RTM_NEWROUTE
      || reply->nlmsg_len < fixed) {
    return 0;
  }
  for (at = fixed; at + sizeof(attribute) <= reply->nlmsg_len;) {
    memcpy(&attribute, link->buffer.bytes + at, sizeof(attribute));
    if (attribute.rta_len < sizeof(attribute)
        || attribute.rta_len > reply->nlmsg_len - at) {
      break;
    }
    if (attribute.rta_type == RTA_OIF
        && attribute.rta_len >= sizeof(attribute) + sizeof(uint32_t)) {
      uint32_t index;
      memcpy(&index,
        link->buffer.bytes + at + gcu_source_align_(sizeof(attribute)),
        sizeof(index));
      return index;
    }
    at += gcu_source_align_(attribute.rta_len);
  }
  return 0;
}

/** An interface's link type (an `ARPHRD_` value), or 0. */
static unsigned gcu_source_link_type(
  GCU_Source_Netlink * link, uint32_t index) {
  memset(&link->buffer, 0, 64);
  size_t header = gcu_source_align_(sizeof(struct nlmsghdr));
  struct ifinfomsg info;
  memset(&info, 0, sizeof(info));
  info.ifi_family = AF_UNSPEC;
  info.ifi_index = (int)index;
  memcpy(link->buffer.bytes + header, &info, sizeof(info));
  link->buffer.header.nlmsg_len = (uint32_t)(header + sizeof(info));
  link->buffer.header.nlmsg_type = RTM_GETLINK;
  link->buffer.header.nlmsg_flags = NLM_F_REQUEST;
  if (!gcu_source_send(link)) {
    return 0;
  }
  // Only the fixed part is read, so a longer reply cut short does not matter.
  size_t length = gcu_source_receive(link);
  if (length < header + sizeof(info)
      || link->buffer.header.nlmsg_type != RTM_NEWLINK) {
    return 0;
  }
  memcpy(&info, link->buffer.bytes + header, sizeof(info));
  return info.ifi_type;
}

static void gcu_source_describe(const GCU_Socket_Address * destinations,
  GCU_Socket_Source * entries, size_t count) {
  GCU_Source_Netlink link;
  link.sequence = 0;
  link.fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
  if (link.fd < 0) {
    return;
  }

  for (size_t i = 0; i < count; i++) {
    if (entries[i].available) {
      entries[i].interface_index = gcu_source_route(&link, &destinations[i]);
    }
  }

  // One dump of every address, matched against every entry.
  unsigned char rank[GCU_SOURCE_BATCH] = {0};
  memset(&link.buffer, 0, 64);
  size_t header = gcu_source_align_(sizeof(struct nlmsghdr));
  link.buffer.header.nlmsg_len = (uint32_t)(header + sizeof(struct ifaddrmsg));
  link.buffer.header.nlmsg_type = RTM_GETADDR;
  link.buffer.header.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
  bool more = gcu_source_send(&link);
  while (more) {
    size_t length = gcu_source_receive(&link);
    size_t at = 0;
    const struct nlmsghdr * message;
    more = length > 0;
    while ((message = gcu_source_message(&link, length, at)) != NULL) {
      if (message->nlmsg_type == NLMSG_DONE
          || message->nlmsg_type == NLMSG_ERROR) {
        more = false;
        break;
      }
      for (size_t i = 0; i < count; i++) {
        if (entries[i].available) {
          gcu_source_apply_address_(message, &entries[i], &rank[i]);
        }
      }
      at += gcu_source_align_(message->nlmsg_len);
    }
  }

  for (size_t i = 0; i < count; i++) {
    if (entries[i].available && entries[i].interface_index
        && gcu_source_link_encapsulates_(destinations[i].family,
          gcu_source_link_type(&link, entries[i].interface_index))) {
      entries[i].flags |= GCU_SOCKET_SOURCE_ENCAPSULATED;
    }
  }
  close(link.fd);
}

#elif defined(_WIN32)

/* TODO(windows): never run on Windows. */

static bool gcu_source_same(
  const GCU_Socket_Address * address, const SOCKADDR_INET * row) {
  if (address->family == GCU_SOCKET_IPV4) {
    return row->si_family == AF_INET
      && !memcmp(&row->Ipv4.sin_addr, address->bytes, 4);
  }
  return row->si_family == AF_INET6
    && !memcmp(&row->Ipv6.sin6_addr, address->bytes, 16);
}

static void gcu_source_describe(const GCU_Socket_Address * destinations,
  GCU_Socket_Source * entries, size_t count) {
  MIB_UNICASTIPADDRESS_TABLE * table = NULL;
  if (GetUnicastIpAddressTable(AF_UNSPEC, &table) != NO_ERROR) {
    table = NULL;
  }
  for (size_t i = 0; i < count; i++) {
    GCU_Socket_Source * entry = &entries[i];
    if (!entry->available) {
      continue;
    }
    struct sockaddr_storage storage;
    int length = 0;
    gcu_socket_address_to_native_(&destinations[i], &storage, &length);
    DWORD outgoing = 0;
    if (GetBestInterfaceEx((struct sockaddr *)&storage, &outgoing)
        == NO_ERROR) {
      entry->interface_index = outgoing;
    }
    const MIB_UNICASTIPADDRESS_ROW * found = NULL;
    for (ULONG r = 0; table && r < table->NumEntries; r++) {
      const MIB_UNICASTIPADDRESS_ROW * row = &table->Table[r];
      if (gcu_source_same(&entry->address, &row->Address)
          && (!found || row->InterfaceIndex == outgoing)) {
        found = row;
      }
    }
    if (found) {
      entry->prefix_length = found->OnLinkPrefixLength;
      if (found->DadState == IpDadStateDeprecated
          && entry->address.family == GCU_SOCKET_IPV6) {
        entry->flags |= GCU_SOCKET_SOURCE_DEPRECATED;
      }
    }
    MIB_IF_ROW2 row;
    memset(&row, 0, sizeof(row));
    row.InterfaceIndex = outgoing;
    if (outgoing && entry->address.family == GCU_SOCKET_IPV6
        && GetIfEntry2(&row) == NO_ERROR
        && (row.TunnelType == TUNNEL_TYPE_DIRECT
          || row.TunnelType == TUNNEL_TYPE_6TO4
          || row.TunnelType == TUNNEL_TYPE_ISATAP
          || row.TunnelType == TUNNEL_TYPE_TEREDO
          || row.TunnelType == TUNNEL_TYPE_IPHTTPS)) {
      entry->flags |= GCU_SOCKET_SOURCE_ENCAPSULATED;
    }
  }
  if (table) {
    FreeMibTable(table);
  }
}

#else

/* TODO(macos): the Apple branches below have never been compiled. */

/** The number of leading one bits in a netmask. */
static uint8_t gcu_source_mask_bits(const unsigned char * mask, size_t width) {
  unsigned bits = 0;
  for (size_t i = 0; i < width; i++) {
    for (unsigned char bit = 0x80; bit && (mask[i] & bit); bit >>= 1) {
      bits++;
    }
    if (mask[i] != 0xff) {
      break;
    }
  }
  return (uint8_t)bits;
}

/** The address bytes of an interface's address or netmask. */
static const unsigned char * gcu_source_bytes(
  const struct sockaddr * address, GCU_Socket_Family family) {
  return family == GCU_SOCKET_IPV4
    ? (const unsigned char *)&((const struct sockaddr_in *)(const void *)
      address)->sin_addr
    : (const unsigned char *)&((const struct sockaddr_in6 *)(const void *)
      address)->sin6_addr;
}

#ifdef __APPLE__
/**
 * Whether a gif or stf interface carries @p entry's IP version inside the
 * other one.  stf is 6to4: IPv6 inside IPv4.  A gif tunnel runs over either,
 * and says which by whether it has an IPv6 address for its outer source; a
 * tunnel inside its own version is not a transition mechanism.
 */
static bool gcu_source_apple_crosses(
  int inet6, const char * name, unsigned type, GCU_Socket_Family family) {
  if (type == IFT_STF) {
    return family == GCU_SOCKET_IPV6;
  }
  if (type != IFT_GIF || inet6 < 0) {
    return false;
  }
  struct in6_ifreq outer;
  memset(&outer, 0, sizeof(outer));
  strncpy(outer.ifr_name, name, sizeof(outer.ifr_name) - 1);
  bool outer_is_ipv6 = ioctl(inet6, SIOCGIFPSRCADDR_IN6, &outer) == 0;
  return (family == GCU_SOCKET_IPV6) != outer_is_ipv6;
}

static void gcu_source_apple(const struct ifaddrs * all,
  const struct ifaddrs * holder, GCU_Socket_Source * entry) {
  int fd = socket(AF_INET6, SOCK_DGRAM, 0);
  for (const struct ifaddrs * a = all; a; a = a->ifa_next) {
    if (a->ifa_addr && a->ifa_addr->sa_family == AF_LINK
        && !strcmp(a->ifa_name, holder->ifa_name)) {
      const struct sockaddr_dl * dl =
        (const struct sockaddr_dl *)(const void *)a->ifa_addr;
      if (gcu_source_apple_crosses(
            fd, holder->ifa_name, dl->sdl_type, entry->address.family)) {
        entry->flags |= GCU_SOCKET_SOURCE_ENCAPSULATED;
      }
    }
  }
  if (fd < 0) {
    return;
  }
  // An IPv4 address has no deprecated state (RFC 6724, section 3.2).
  if (entry->address.family == GCU_SOCKET_IPV6) {
    struct in6_ifreq request;
    memset(&request, 0, sizeof(request));
    strncpy(request.ifr_name, holder->ifa_name, sizeof(request.ifr_name) - 1);
    memcpy(&request.ifr_addr, holder->ifa_addr, sizeof(request.ifr_addr));
    if (ioctl(fd, SIOCGIFAFLAG_IN6, &request) == 0
        && (request.ifr_ifru.ifru_flags6 & IN6_IFF_DEPRECATED)) {
      entry->flags |= GCU_SOCKET_SOURCE_DEPRECATED;
    }
  }
  close(fd);
}
#endif

static void gcu_source_describe(const GCU_Socket_Address * destinations,
  GCU_Socket_Source * entries, size_t count) {
  (void)destinations;
  struct ifaddrs * all = NULL;
  if (getifaddrs(&all)) {
    return;
  }
  for (size_t i = 0; i < count; i++) {
    GCU_Socket_Source * entry = &entries[i];
    if (!entry->available) {
      continue;
    }
    size_t width = entry->address.family == GCU_SOCKET_IPV4 ? 4 : 16;
    int family = entry->address.family == GCU_SOCKET_IPV4 ? AF_INET : AF_INET6;
    for (const struct ifaddrs * a = all; a; a = a->ifa_next) {
      if (!a->ifa_addr || a->ifa_addr->sa_family != family || !a->ifa_netmask
          || memcmp(gcu_source_bytes(a->ifa_addr, entry->address.family),
            entry->address.bytes, width)) {
        continue;
      }
      entry->prefix_length = gcu_source_mask_bits(
        gcu_source_bytes(a->ifa_netmask, entry->address.family), width);
      entry->interface_index = if_nametoindex(a->ifa_name);
#ifdef __APPLE__
      gcu_source_apple(all, a, entry);
#endif
      break;
    }
  }
  freeifaddrs(all);
}

#endif

GCU_Socket_Result gcu_socket_source_addresses(
  const GCU_Socket_Address * destinations, size_t count,
  GCU_Socket_Source * out) {
  if (count && (!destinations || !out)) {
    return GCU_SOCKET_ERR_INVALID;
  }
  for (size_t i = 0; i < count; i++) {
    if (destinations[i].size < sizeof(GCU_Socket_Address)
        || (destinations[i].family != GCU_SOCKET_IPV4
          && destinations[i].family != GCU_SOCKET_IPV6)) {
      return GCU_SOCKET_ERR_INVALID;
    }
  }
  gcu_socket_startup_();
  for (size_t first = 0; first < count; first += GCU_SOURCE_BATCH) {
    size_t batch = count - first < GCU_SOURCE_BATCH
      ? count - first : GCU_SOURCE_BATCH;
    for (size_t i = first; i < first + batch; i++) {
      if (!gcu_source_address(&destinations[i], &out[i])) {
        return GCU_SOCKET_ERR_OS;
      }
    }
#ifndef GCU_SOCKET_SOURCE_PLANT_NO_STATE
    gcu_source_describe(&destinations[first], &out[first], batch);
#else
    (void)gcu_source_describe;
#endif
  }
  return GCU_SOCKET_OK;
}
