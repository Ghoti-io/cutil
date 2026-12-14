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
 * `..._WRONG_INTERFACE` and `..._IPV4_ENCAPSULATION` each compile one
 * deliberate defect in, for `make check-network-defects`.  No ordinary build
 * defines them.
 */

#ifndef GHOTI_IO_GCU_SRC_SOCKET_SOURCE_INTERNAL_H
#define GHOTI_IO_GCU_SRC_SOCKET_SOURCE_INTERNAL_H

#include <ghoti.io/cutil/macros.h>
#include <ghoti.io/cutil/socket.h>

#ifdef __linux__

#include <linux/if_addr.h>
#include <linux/if_arp.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <string.h>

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

#endif // __linux__

#endif // GHOTI_IO_GCU_SRC_SOCKET_SOURCE_INTERNAL_H
