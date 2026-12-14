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

/**
 * @file
 *
 * What socket_source.c reads out of the system's answers, as functions of
 * those answers alone, so that the tests can give them ones no test host can
 * be made to give.  Never installed.
 *
 * ## Planted defects
 *
 * `GCU_SOCKET_SOURCE_PLANT_NOT_DEPRECATED`, `..._NOT_HOME`,
 * `..._WRONG_INTERFACE`, `..._IPV4_ENCAPSULATION`, `..._NO_ENCAPSULATION`
 * and `..._NO_SCOPE` each compile one
 * deliberate defect in, for `make check-network-defects`.  No ordinary build
 * defines them.
 */

#ifndef GHOTI_IO_GCU_SRC_SOCKET_SOURCE_INTERNAL_H
#define GHOTI_IO_GCU_SRC_SOCKET_SOURCE_INTERNAL_H

#include <ghoti.io/cutil/macros.h>
#include <ghoti.io/cutil/socket.h>

/** Entries read with one pass over the system's tables. */
#define GCU_SOURCE_BATCH 32

// _WIN32 first: the Windows parse check defines it on a Linux host.  A build
// of the portable code has the system's own headers, which these collide with.
#if defined(__linux__) && !defined(_WIN32) \
  && !defined(GCU_SOCKET_SOURCE_PORTABLE)

#include <linux/if_addr.h>
#include <linux/if_arp.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <string.h>
#include <sys/socket.h>

/** The netlink alignment, without the macros' signed comparisons. */
static inline size_t gcu_source_align_(size_t length) {
  return (length + 3u) & ~(size_t)3u;
}

/**
 * Whether a link of this ARPHRD type carries @p family inside another IP
 * version.
 */
static inline bool gcu_source_link_encapsulates_(
  GCU_Socket_Family family, unsigned type) {
#ifdef GCU_SOCKET_SOURCE_PLANT_IPV4_ENCAPSULATION
  family = GCU_SOCKET_IPV6;
#endif
  if (family == GCU_SOCKET_IPV6) {
    return type == ARPHRD_SIT || type == ARPHRD_IPGRE;
  }
  return type == ARPHRD_TUNNEL6 || type == ARPHRD_IP6GRE;
}

/**
 * Apply one `RTM_NEWADDR` message to the entry it describes, if it does.
 *
 * @param message The whole message, `nlmsg_len` bytes of it readable.
 * @param entry An available entry; its `interface_index` is the outgoing
 *   interface, or 0 when not known.
 * @param rank 0 before the first message; which kind of match the entry's
 *   state came from: 1 an address on another interface, 2 on the outgoing
 *   one.
 */
static inline void gcu_source_apply_address_(
  const struct nlmsghdr * message, GCU_Socket_Source * entry,
  unsigned char * rank) {
  size_t header = gcu_source_align_(sizeof(struct nlmsghdr));
  size_t fixed = header + gcu_source_align_(sizeof(struct ifaddrmsg));
  if (message->nlmsg_type != RTM_NEWADDR || message->nlmsg_len < fixed) {
    return;
  }
  struct ifaddrmsg info;
  memcpy(&info, (const char *)message + header, sizeof(info));
  int family = entry->address.family == GCU_SOCKET_IPV4 ? 2 : 10;
  if (info.ifa_family != family) {
    return;
  }
  size_t width = entry->address.family == GCU_SOCKET_IPV4 ? 4 : 16;

  const unsigned char * address = NULL;
  const unsigned char * local = NULL;
  uint32_t flags = info.ifa_flags;
  size_t at = fixed;
  while (at + sizeof(struct rtattr) <= message->nlmsg_len) {
    struct rtattr attribute;
    memcpy(&attribute, (const char *)message + at, sizeof(attribute));
    if (attribute.rta_len < sizeof(attribute)
        || attribute.rta_len > message->nlmsg_len - at) {
      break;
    }
    const unsigned char * data = (const unsigned char *)message + at
      + gcu_source_align_(sizeof(attribute));
    size_t length = attribute.rta_len - gcu_source_align_(sizeof(attribute));
    if (attribute.rta_type == IFA_ADDRESS && length == width) {
      address = data;
    }
    else if (attribute.rta_type == IFA_LOCAL && length == width) {
      local = data;
    }
    else if (attribute.rta_type == IFA_FLAGS && length == sizeof(uint32_t)) {
      memcpy(&flags, data, sizeof(flags));
    }
    at += gcu_source_align_(attribute.rta_len);
  }
  // On a point-to-point link IFA_ADDRESS is the peer and IFA_LOCAL is ours.
  const unsigned char * ours = local ? local : address;
  if (!ours || memcmp(ours, entry->address.bytes, width)) {
    return;
  }

  unsigned char match = entry->interface_index == info.ifa_index ? 2 : 1;
#ifdef GCU_SOCKET_SOURCE_PLANT_WRONG_INTERFACE
  match = 1;
#endif
  if (match <= *rank) {
    return;
  }
  *rank = match;
  entry->prefix_length = info.ifa_prefixlen;
  entry->flags &= ~(GCU_SOCKET_SOURCE_DEPRECATED | GCU_SOCKET_SOURCE_HOME);
#ifndef GCU_SOCKET_SOURCE_PLANT_NOT_DEPRECATED
  // RFC 6724, 3.2: IPv4 addresses are always "preferred".
  if ((flags & IFA_F_DEPRECATED)
      && entry->address.family == GCU_SOCKET_IPV6) {
    entry->flags |= GCU_SOCKET_SOURCE_DEPRECATED;
  }
#endif
#ifndef GCU_SOCKET_SOURCE_PLANT_NOT_HOME
  if ((flags & IFA_F_HOMEADDRESS)
      && entry->address.family == GCU_SOCKET_IPV6) {
    entry->flags |= GCU_SOCKET_SOURCE_HOME;
  }
#endif
}

/** A request and room for one datagram of a reply. */
typedef union GCU_Source_Buffer {
  struct nlmsghdr header;
  unsigned char bytes[8192];
} GCU_Source_Buffer;

/**
 * One conversation with the kernel.  `send` passes it the request built in
 * the buffer (false when refused) and `receive` puts one datagram of the
 * reply there (its length, or 0): socket_source.c gives the socket's, the
 * tests give a kernel of their own.
 */
typedef struct GCU_Source_Netlink {
  bool (*send)(struct GCU_Source_Netlink * link);
  size_t (*receive)(struct GCU_Source_Netlink * link);
  int fd;              ///< For `send` and `receive`.
  void * context;      ///< For `send` and `receive`.
  uint32_t sequence;
  GCU_Source_Buffer buffer;
} GCU_Source_Netlink;

/** The message at @p at, when the datagram holds all of it. */
static inline const struct nlmsghdr * gcu_source_message_(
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
static inline uint32_t gcu_source_route_(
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
  bool scoped = destination->scope_id && destination->family == GCU_SOCKET_IPV6;
#ifdef GCU_SOCKET_SOURCE_PLANT_NO_SCOPE
  scoped = false;
#endif
  if (scoped) {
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
  if (!link->send(link)) {
    return 0;
  }

  size_t length = link->receive(link);
  const struct nlmsghdr * reply = gcu_source_message_(link, length, 0);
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
static inline unsigned gcu_source_link_type_(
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
  if (!link->send(link)) {
    return 0;
  }
  // Only the fixed part is read, so a longer reply cut short does not matter.
  size_t length = link->receive(link);
  if (length < header + sizeof(info)
      || link->buffer.header.nlmsg_type != RTM_NEWLINK) {
    return 0;
  }
  memcpy(&info, link->buffer.bytes + header, sizeof(info));
  return info.ifi_type;
}

/**
 * Fill in what the kernel says about each available entry's source address:
 * its interface, prefix and flags, and whether the interface encapsulates.
 * @p count is at most ::GCU_SOURCE_BATCH.
 */
static inline void gcu_source_describe_(GCU_Source_Netlink * link,
  const GCU_Socket_Address * destinations, GCU_Socket_Source * entries,
  size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (entries[i].available) {
      entries[i].interface_index = gcu_source_route_(link, &destinations[i]);
    }
  }

  // One dump of every address, matched against every entry.
  unsigned char rank[GCU_SOURCE_BATCH] = {0};
  memset(&link->buffer, 0, 64);
  size_t header = gcu_source_align_(sizeof(struct nlmsghdr));
  link->buffer.header.nlmsg_len = (uint32_t)(header + sizeof(struct ifaddrmsg));
  link->buffer.header.nlmsg_type = RTM_GETADDR;
  link->buffer.header.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
  bool more = link->send(link);
  while (more) {
    size_t length = link->receive(link);
    size_t at = 0;
    const struct nlmsghdr * message;
    more = length > 0;
    while ((message = gcu_source_message_(link, length, at)) != NULL) {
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

#ifndef GCU_SOCKET_SOURCE_PLANT_NO_ENCAPSULATION
  for (size_t i = 0; i < count; i++) {
    if (entries[i].available && entries[i].interface_index
        && gcu_source_link_encapsulates_(destinations[i].family,
          gcu_source_link_type_(link, entries[i].interface_index))) {
      entries[i].flags |= GCU_SOCKET_SOURCE_ENCAPSULATED;
    }
  }
#endif
}

#endif // Linux, netlink

#endif // GHOTI_IO_GCU_SRC_SOCKET_SOURCE_INTERNAL_H
