/**
 * @file
 *
 * Tests for gcu_socket_source_addresses(): which source address the system
 * would use for a destination, and what it says about it.
 *
 * Three kinds.  The real system is asked about destinations every host has
 * (loopback, its own addresses) and ones none can reach.  The reading of the
 * kernel's messages is given messages built here, for the states a test host
 * cannot be put in without privilege.  And where the test may change a
 * network namespace (`GCU_TEST_NET_ADMIN=1`, in a disposable container), it
 * makes such addresses for real.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#endif

#include <gtest/gtest.h>
#include <ghoti.io/cutil/error.h>
#include <ghoti.io/cutil/socket.h>

#ifndef _WIN32
#include <arpa/inet.h>
#include <cerrno>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#ifdef __linux__
#include "../src/socket_source_internal.h"
#include <linux/if_link.h>
#include <linux/if_tunnel.h>
#endif

#include "hang-guard.h"

#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace std;

namespace {

class SocketSourceTest : public ghoti_test::HangGuarded<60> {};

GCU_Socket_Address address(const char * text, uint16_t port = 80) {
  GCU_Socket_Address out;
  EXPECT_EQ(GCU_SOCKET_OK, gcu_socket_address_parse(&out, text, port)) << text;
  return out;
}

string bare(const GCU_Socket_Address & a) {
  char buffer[GCU_SOCKET_ADDRESS_STRING_MAX];
  EXPECT_EQ(GCU_SOCKET_OK,
    gcu_socket_address_format(&a, buffer, sizeof(buffer)));
  string text = buffer;
  text = text.substr(0, text.rfind(':'));
  if (!text.empty() && text[0] == '[') {
    text = text.substr(1, text.size() - 2);
  }
  return text;
}

GCU_Socket_Source source(const GCU_Socket_Address & destination) {
  GCU_Socket_Source out;
  memset(&out, 0xA5, sizeof(out));
  EXPECT_EQ(GCU_SOCKET_OK,
    gcu_socket_source_addresses(&destination, 1, &out));
  return out;
}

bool loopback6() {
  GCU_Socket_Source s = source(address("::1"));
  return s.available;
}

TEST_F(SocketSourceTest, TheIpv4LoopbackIsItsOwnSourceWithItsPrefix) {
  GCU_Socket_Source s = source(address("127.0.0.1"));
  ASSERT_TRUE(s.available) << s.os_error;
  EXPECT_EQ(sizeof(GCU_Socket_Source), s.size);
  EXPECT_EQ(0, s.os_error);
  EXPECT_EQ(GCU_SOCKET_IPV4, s.address.family);
  EXPECT_EQ("127.0.0.1", bare(s.address));
  EXPECT_EQ(0u, s.address.port);
  EXPECT_EQ(0u, s.flags);
  EXPECT_EQ(8u, s.prefix_length);
#ifdef __linux__
  EXPECT_EQ(if_nametoindex("lo"), s.interface_index);
#endif
}

TEST_F(SocketSourceTest, TheIpv6LoopbackIsItsOwnSourceWithItsPrefix) {
  if (!loopback6()) {
    GTEST_SKIP() << "::1 is not available on this host";
  }
  GCU_Socket_Source s = source(address("::1", 0));
  ASSERT_TRUE(s.available) << s.os_error;
  EXPECT_EQ(GCU_SOCKET_IPV6, s.address.family);
  EXPECT_EQ("::1", bare(s.address));
  EXPECT_EQ(0u, s.flags);
  EXPECT_EQ(128u, s.prefix_length);
}

TEST_F(SocketSourceTest, ADestinationTheSystemCannotReachHasNoSource) {
#ifdef _WIN32
  GTEST_SKIP() << "Windows connects a datagram socket to the broadcast address";
#else
  // Refused without SO_BROADCAST, whatever the routes are.
  GCU_Socket_Source s = source(address("255.255.255.255"));
  EXPECT_FALSE(s.available);
  EXPECT_NE(0, s.os_error);
  EXPECT_EQ(0u, s.flags);
  EXPECT_EQ(0u, s.prefix_length);
  EXPECT_EQ(0u, s.interface_index);
#endif
}

TEST_F(SocketSourceTest, AHostsOwnAddressHasItsNetmaskAsThePrefix) {
#ifdef _WIN32
  GTEST_SKIP() << "no getifaddrs() here";
#else
  struct ifaddrs * all = nullptr;
  ASSERT_EQ(0, getifaddrs(&all));
  size_t checked = 0;
  for (struct ifaddrs * a = all; a; a = a->ifa_next) {
    if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !a->ifa_netmask
        || !(a->ifa_flags & IFF_UP) || (a->ifa_flags & IFF_LOOPBACK)) {
      continue;
    }
    const struct sockaddr_in * in = (const struct sockaddr_in *)a->ifa_addr;
    const struct sockaddr_in * mask =
      (const struct sockaddr_in *)a->ifa_netmask;
    GCU_Socket_Address own;
    gcu_socket_address_ipv4(
      &own, (const uint8_t *)&in->sin_addr.s_addr, 80);
    GCU_Socket_Source s = source(own);
    ASSERT_TRUE(s.available) << bare(own);
    EXPECT_EQ(bare(own), bare(s.address));
    unsigned bits = 0;
    for (uint32_t m = ntohl(mask->sin_addr.s_addr); m; m <<= 1) {
      bits++;
    }
    EXPECT_EQ(bits, s.prefix_length) << bare(own);
    checked++;
  }
  freeifaddrs(all);
  if (!checked) {
    GTEST_SKIP() << "no IPv4 address beyond loopback here";
  }
#endif
}

TEST_F(SocketSourceTest, NothingIsSentToTheDestination) {
#ifdef _WIN32
  GTEST_SKIP() << "POSIX socket calls";
#else
  int receiver = socket(AF_INET, SOCK_DGRAM, 0);
  ASSERT_GE(receiver, 0);
  struct sockaddr_in bound = {};
  bound.sin_family = AF_INET;
  bound.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t length = sizeof(bound);
  ASSERT_EQ(0, bind(receiver, (struct sockaddr *)&bound, sizeof(bound)));
  ASSERT_EQ(0, getsockname(receiver, (struct sockaddr *)&bound, &length));
  GCU_Socket_Address to = address("127.0.0.1", ntohs(bound.sin_port));
  EXPECT_TRUE(source(to).available);
  char byte;
  EXPECT_EQ(-1, recv(receiver, &byte, 1, MSG_DONTWAIT));
  EXPECT_TRUE(errno == EAGAIN || errno == EWOULDBLOCK);
  close(receiver);
#endif
}

TEST_F(SocketSourceTest, EveryDestinationOfALongListIsAnsweredInOrder) {
  // More than one pass over the system's tables.
  vector<GCU_Socket_Address> list;
  for (int i = 0; i < 75; i++) {
    list.push_back(address(i % 3 ? "127.0.0.1" : "255.255.255.255"));
  }
  vector<GCU_Socket_Source> out(list.size());
  ASSERT_EQ(GCU_SOCKET_OK,
    gcu_socket_source_addresses(list.data(), list.size(), out.data()));
  for (size_t i = 0; i < out.size(); i++) {
#ifndef _WIN32
    ASSERT_EQ(i % 3 != 0, out[i].available) << i;
#endif
    if (i % 3) {
      ASSERT_EQ(8u, out[i].prefix_length) << i;
    }
  }
}

TEST_F(SocketSourceTest, BadArgumentsWriteNothing) {
  GCU_Socket_Address list[2] = {address("127.0.0.1"), address("127.0.0.1")};
  GCU_Socket_Source out[2];
  memset(out, 0xA5, sizeof(out));
  GCU_Socket_Source clean[2];
  memcpy(clean, out, sizeof(out));
  EXPECT_EQ(GCU_SOCKET_ERR_INVALID,
    gcu_socket_source_addresses(nullptr, 1, out));
  EXPECT_EQ(GCU_SOCKET_ERR_INVALID,
    gcu_socket_source_addresses(list, 1, nullptr));
  list[1].family = (GCU_Socket_Family)7;
  EXPECT_EQ(GCU_SOCKET_ERR_INVALID,
    gcu_socket_source_addresses(list, 2, out));
  list[1] = list[0];
  list[1].size = 4;
  EXPECT_EQ(GCU_SOCKET_ERR_INVALID,
    gcu_socket_source_addresses(list, 2, out));
  EXPECT_EQ(0, memcmp(out, clean, sizeof(out)));
  EXPECT_EQ(GCU_SOCKET_OK, gcu_socket_source_addresses(nullptr, 0, nullptr));
}

//
// The kernel's messages, built here.
//

#ifdef __linux__

/** An `RTM_NEWADDR` message. */
struct AddressMessage {
  alignas(4) unsigned char bytes[256] = {};
  size_t length = 0;

  AddressMessage(int family, unsigned prefix, unsigned flags, unsigned index) {
    struct ifaddrmsg info = {};
    info.ifa_family = (unsigned char)family;
    info.ifa_prefixlen = (unsigned char)prefix;
    info.ifa_flags = (unsigned char)flags;
    info.ifa_index = index;
    length = sizeof(struct nlmsghdr);
    memcpy(bytes + length, &info, sizeof(info));
    length += sizeof(info);
    seal();
  }

  void attribute(unsigned type, const void * data, size_t size) {
    struct rtattr a = {};
    a.rta_type = (unsigned short)type;
    a.rta_len = (unsigned short)(sizeof(a) + size);
    memcpy(bytes + length, &a, sizeof(a));
    memcpy(bytes + length + sizeof(a), data, size);
    length += (a.rta_len + 3u) & ~3u;
    seal();
  }

  void seal() {
    struct nlmsghdr header = {};
    header.nlmsg_len = (uint32_t)length;
    header.nlmsg_type = RTM_NEWADDR;
    memcpy(bytes, &header, sizeof(header));
  }

  const struct nlmsghdr * message() const {
    return (const struct nlmsghdr *)(const void *)bytes;
  }
};

GCU_Socket_Source entryFor(const char * text, uint32_t interface) {
  GCU_Socket_Source entry = {};
  entry.available = true;
  entry.address = address(text, 0);
  entry.interface_index = interface;
  return entry;
}

AddressMessage v6Message(const char * text, unsigned prefix, unsigned flags,
  unsigned index, bool wide_flags = false) {
  AddressMessage m(AF_INET6, prefix, wide_flags ? 0 : flags, index);
  GCU_Socket_Address a = address(text);
  m.attribute(IFA_ADDRESS, a.bytes, 16);
  if (wide_flags) {
    uint32_t wide = flags;
    m.attribute(IFA_FLAGS, &wide, sizeof(wide));
  }
  return m;
}

TEST_F(SocketSourceTest, ADeprecatedAddressIsReported) {
  for (bool wide : {false, true}) {
    GCU_Socket_Source entry = entryFor("2001:db8::1", 3);
    unsigned char rank = 0;
    AddressMessage m =
      v6Message("2001:db8::1", 64, IFA_F_DEPRECATED, 3, wide);
    gcu_source_apply_address_(m.message(), &entry, &rank);
    EXPECT_EQ(GCU_SOCKET_SOURCE_DEPRECATED, entry.flags) << wide;
    EXPECT_EQ(64u, entry.prefix_length);
  }
}

TEST_F(SocketSourceTest, AHomeAddressIsReported) {
  GCU_Socket_Source entry = entryFor("2001:db8::1", 3);
  unsigned char rank = 0;
  AddressMessage m = v6Message("2001:db8::1", 64, IFA_F_HOMEADDRESS, 3);
  gcu_source_apply_address_(m.message(), &entry, &rank);
  EXPECT_EQ(GCU_SOCKET_SOURCE_HOME, entry.flags);
}

TEST_F(SocketSourceTest, AnIpv4AddressIsAlwaysPreferred) {
  GCU_Socket_Source entry = entryFor("192.0.2.1", 3);
  unsigned char rank = 0;
  AddressMessage m(AF_INET, 24, IFA_F_DEPRECATED, 3);
  GCU_Socket_Address a = address("192.0.2.1");
  m.attribute(IFA_LOCAL, a.bytes, 4);
  gcu_source_apply_address_(m.message(), &entry, &rank);
  EXPECT_EQ(0u, entry.flags);
  EXPECT_EQ(24u, entry.prefix_length);
}

TEST_F(SocketSourceTest, TheOutgoingInterfacesAddressWinsOverAnothers) {
  // The same link-local address on two interfaces, seen in either order.
  AddressMessage other =
    v6Message("fe80::1", 64, IFA_F_DEPRECATED, 2);
  AddressMessage outgoing = v6Message("fe80::1", 10, 0, 3);
  for (bool otherFirst : {true, false}) {
    GCU_Socket_Source entry = entryFor("fe80::1", 3);
    unsigned char rank = 0;
    gcu_source_apply_address_(
      (otherFirst ? other : outgoing).message(), &entry, &rank);
    gcu_source_apply_address_(
      (otherFirst ? outgoing : other).message(), &entry, &rank);
    EXPECT_EQ(10u, entry.prefix_length) << otherFirst;
    EXPECT_EQ(0u, entry.flags) << otherFirst;
  }
}

TEST_F(SocketSourceTest, APointToPointLinksOwnEndIsItsLocalAddress) {
  GCU_Socket_Source entry = entryFor("192.0.2.1", 3);
  unsigned char rank = 0;
  AddressMessage peer(AF_INET, 32, 0, 3);
  GCU_Socket_Address mine = address("192.0.2.9");
  GCU_Socket_Address theirs = address("192.0.2.1");
  peer.attribute(IFA_ADDRESS, theirs.bytes, 4);
  peer.attribute(IFA_LOCAL, mine.bytes, 4);
  gcu_source_apply_address_(peer.message(), &entry, &rank);
  EXPECT_EQ(0u, entry.prefix_length) << "the peer's address was taken as ours";
}

TEST_F(SocketSourceTest, AShortOrCutMessageIsIgnored) {
  GCU_Socket_Source entry = entryFor("2001:db8::1", 3);
  unsigned char rank = 0;
  AddressMessage m = v6Message("2001:db8::1", 64, 0, 3);
  struct nlmsghdr header;
  memcpy(&header, m.bytes, sizeof(header));
  // Cut inside the attribute: its length runs past the message.
  header.nlmsg_len -= 4;
  memcpy(m.bytes, &header, sizeof(header));
  gcu_source_apply_address_(m.message(), &entry, &rank);
  EXPECT_EQ(0u, entry.prefix_length);
  header.nlmsg_len = sizeof(header) + 2;
  memcpy(m.bytes, &header, sizeof(header));
  gcu_source_apply_address_(m.message(), &entry, &rank);
  EXPECT_EQ(0u, entry.prefix_length);
}

TEST_F(SocketSourceTest, OnlyALinkCarryingTheOtherVersionIsEncapsulation) {
  EXPECT_TRUE(gcu_source_link_encapsulates_(GCU_SOCKET_IPV6, ARPHRD_SIT));
  EXPECT_TRUE(gcu_source_link_encapsulates_(GCU_SOCKET_IPV6, ARPHRD_IPGRE));
  EXPECT_FALSE(gcu_source_link_encapsulates_(GCU_SOCKET_IPV4, ARPHRD_SIT));
  EXPECT_FALSE(gcu_source_link_encapsulates_(GCU_SOCKET_IPV4, ARPHRD_IPGRE));
  EXPECT_TRUE(gcu_source_link_encapsulates_(GCU_SOCKET_IPV4, ARPHRD_TUNNEL6));
  EXPECT_TRUE(gcu_source_link_encapsulates_(GCU_SOCKET_IPV4, ARPHRD_IP6GRE));
  EXPECT_FALSE(
    gcu_source_link_encapsulates_(GCU_SOCKET_IPV6, ARPHRD_TUNNEL6));
  for (unsigned type : {(unsigned)ARPHRD_ETHER, (unsigned)ARPHRD_LOOPBACK,
         (unsigned)ARPHRD_TUNNEL, (unsigned)ARPHRD_NONE, 0u}) {
    EXPECT_FALSE(gcu_source_link_encapsulates_(GCU_SOCKET_IPV4, type)) << type;
    EXPECT_FALSE(gcu_source_link_encapsulates_(GCU_SOCKET_IPV6, type)) << type;
  }
}

/**
 * A kernel with one interface of a chosen link type: it routes every
 * destination out of the interface the request named, or else out of 7, and
 * has no addresses to list.
 */
struct FakeKernel {
  GCU_Source_Netlink link{};
  unsigned type;
  uint16_t asked = 0;
  uint32_t named = 0;

  explicit FakeKernel(unsigned link_type) : type(link_type) {
    link.context = this;
    link.send = [](GCU_Source_Netlink * l) {
      static_cast<FakeKernel *>(l->context)->take();
      return true;
    };
    link.receive = [](GCU_Source_Netlink * l) {
      return static_cast<FakeKernel *>(l->context)->answer();
    };
  }

  void take() {
    asked = link.buffer.header.nlmsg_type;
    if (asked != RTM_GETROUTE) {
      return;
    }
    named = 0;
    size_t at = gcu_source_align_(sizeof(struct nlmsghdr))
      + gcu_source_align_(sizeof(struct rtmsg));
    while (at + sizeof(struct rtattr) <= link.buffer.header.nlmsg_len) {
      struct rtattr a;
      memcpy(&a, link.buffer.bytes + at, sizeof(a));
      if (a.rta_type == RTA_OIF) {
        memcpy(&named,
          link.buffer.bytes + at + gcu_source_align_(sizeof(a)),
          sizeof(named));
      }
      at += gcu_source_align_(a.rta_len);
    }
  }

  size_t answer() {
    memset(link.buffer.bytes, 0, 128);
    size_t at = gcu_source_align_(sizeof(struct nlmsghdr));
    if (asked == RTM_GETROUTE) {
      link.buffer.header.nlmsg_type = RTM_NEWROUTE;
      at += gcu_source_align_(sizeof(struct rtmsg));
      struct rtattr a;
      a.rta_type = RTA_OIF;
      a.rta_len = static_cast<unsigned short>(
        gcu_source_align_(sizeof(a)) + sizeof(uint32_t));
      uint32_t index = named ? named : 7;
      memcpy(link.buffer.bytes + at, &a, sizeof(a));
      memcpy(link.buffer.bytes + at + gcu_source_align_(sizeof(a)), &index,
        sizeof(index));
      at += gcu_source_align_(a.rta_len);
    }
    else if (asked == RTM_GETLINK) {
      link.buffer.header.nlmsg_type = RTM_NEWLINK;
      struct ifinfomsg info;
      memset(&info, 0, sizeof(info));
      info.ifi_type = static_cast<unsigned short>(type);
      memcpy(link.buffer.bytes + at, &info, sizeof(info));
      at += sizeof(info);
    }
    else {
      link.buffer.header.nlmsg_type = NLMSG_DONE;
    }
    link.buffer.header.nlmsg_len = static_cast<uint32_t>(at);
    return at;
  }

  GCU_Socket_Source describe(const GCU_Socket_Address & destination) {
    GCU_Socket_Source entry;
    memset(&entry, 0, sizeof(entry));
    entry.size = sizeof(entry);
    entry.available = true;
    entry.address = destination;
    gcu_source_describe_(&link, &destination, &entry, 1);
    return entry;
  }
};

TEST_F(SocketSourceTest, ADestinationOutOfATunnelIsMarkedEncapsulated) {
  auto kernel = std::make_unique<FakeKernel>(ARPHRD_SIT);
  GCU_Socket_Source six = kernel->describe(address("2001:db8::1"));
  EXPECT_EQ(7u, six.interface_index);
  EXPECT_TRUE(six.flags & GCU_SOCKET_SOURCE_ENCAPSULATED);
  // 6in4 carries no IPv4.
  GCU_Socket_Source four = kernel->describe(address("192.0.2.1"));
  EXPECT_FALSE(four.flags & GCU_SOCKET_SOURCE_ENCAPSULATED);
}

TEST_F(SocketSourceTest, ALinkLocalDestinationIsRoutedOutOfItsOwnInterface) {
  auto kernel = std::make_unique<FakeKernel>(ARPHRD_ETHER);
  GCU_Socket_Address a = address("fe80::1");
  a.scope_id = 9;
  EXPECT_EQ(9u, kernel->describe(a).interface_index);
  EXPECT_EQ(7u, kernel->describe(address("2001:db8::1")).interface_index);
}

//
// Real addresses in a disposable network namespace.
//

/** A netlink request with attributes, sent and acknowledged. */
struct Request {
  alignas(4) unsigned char bytes[512] = {};
  size_t length = sizeof(struct nlmsghdr);

  template <class T> void fixed(const T & body) {
    memcpy(bytes + length, &body, sizeof(body));
    length += (sizeof(body) + 3u) & ~(size_t)3u;
  }

  size_t attribute(unsigned type, const void * data, size_t size) {
    size_t at = length;
    struct rtattr a = {};
    a.rta_type = (unsigned short)type;
    a.rta_len = (unsigned short)(sizeof(a) + size);
    memcpy(bytes + length, &a, sizeof(a));
    if (size) {
      memcpy(bytes + length + sizeof(a), data, size);
    }
    length += (a.rta_len + 3u) & ~3u;
    return at;
  }

  void close_nest(size_t at) {
    unsigned short size = (unsigned short)(length - at);
    memcpy(bytes + at, &size, sizeof(size));
  }

  /** 0 on success, else the kernel's errno. */
  int send(unsigned type, unsigned flags) {
    struct nlmsghdr header = {};
    header.nlmsg_len = (uint32_t)length;
    header.nlmsg_type = (uint16_t)type;
    header.nlmsg_flags = (uint16_t)(NLM_F_REQUEST | NLM_F_ACK | flags);
    header.nlmsg_seq = 1;
    memcpy(bytes, &header, sizeof(header));
    int fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    if (fd < 0) {
      return errno;
    }
    int result = 0;
    unsigned char reply[512] = {};
    if (::send(fd, bytes, length, 0) < 0
        || recv(fd, reply, sizeof(reply), 0) < 0) {
      result = errno;
    }
    else {
      memcpy(&result, reply + sizeof(struct nlmsghdr), sizeof(result));
      result = -result;
    }
    close(fd);
    return result;
  }
};

int changeAddress(unsigned type, unsigned index, const char * text,
  unsigned flags, uint32_t preferred) {
  Request request;
  struct ifaddrmsg info = {};
  info.ifa_family = AF_INET6;
  info.ifa_prefixlen = 64;
  info.ifa_index = index;
  request.fixed(info);
  GCU_Socket_Address a = address(text);
  request.attribute(IFA_LOCAL, a.bytes, 16);
  uint32_t wide = flags | IFA_F_NODAD;
  request.attribute(IFA_FLAGS, &wide, sizeof(wide));
  struct ifa_cacheinfo life = {};
  life.ifa_prefered = preferred;
  life.ifa_valid = 0xffffffffu;
  request.attribute(IFA_CACHEINFO, &life, sizeof(life));
  return request.send(type, type == RTM_NEWADDR ? NLM_F_CREATE : 0);
}

bool netAdmin() {
  const char * say = getenv("GCU_TEST_NET_ADMIN");
  return say && !strcmp(say, "1");
}

TEST_F(SocketSourceTest, ARealDeprecatedHomeAddressIsReported) {
  if (!netAdmin()) {
    GTEST_SKIP() << "set GCU_TEST_NET_ADMIN=1 in a disposable network namespace";
  }
  unsigned lo = if_nametoindex("lo");
  ASSERT_EQ(0, changeAddress(RTM_NEWADDR, lo, "2001:db8:ffff::1",
    IFA_F_HOMEADDRESS, 0));
  GCU_Socket_Source s = source(address("2001:db8:ffff::2"));
  changeAddress(RTM_DELADDR, lo, "2001:db8:ffff::1", 0, 0);
  ASSERT_TRUE(s.available) << s.os_error;
  EXPECT_EQ("2001:db8:ffff::1", bare(s.address));
  EXPECT_EQ(64u, s.prefix_length);
  EXPECT_EQ(GCU_SOCKET_SOURCE_DEPRECATED | GCU_SOCKET_SOURCE_HOME, s.flags);
}

TEST_F(SocketSourceTest, ARealIpv6InIpv4TunnelIsEncapsulation) {
  if (!netAdmin()) {
    GTEST_SKIP() << "set GCU_TEST_NET_ADMIN=1 in a disposable network namespace";
  }
  const char name[] = "gcusit0";
  Request make;
  struct ifinfomsg info = {};
  info.ifi_family = AF_UNSPEC;
  info.ifi_flags = IFF_UP;
  info.ifi_change = IFF_UP;
  make.fixed(info);
  make.attribute(IFLA_IFNAME, name, sizeof(name));
  size_t link = make.attribute(IFLA_LINKINFO, nullptr, 0);
  make.attribute(IFLA_INFO_KIND, "sit", 4);
  size_t data = make.attribute(IFLA_INFO_DATA, nullptr, 0);
  uint32_t local = htonl(INADDR_LOOPBACK);
  uint32_t remote = htonl(INADDR_LOOPBACK + 1);
  make.attribute(IFLA_IPTUN_LOCAL, &local, sizeof(local));
  make.attribute(IFLA_IPTUN_REMOTE, &remote, sizeof(remote));
  make.close_nest(data);
  make.close_nest(link);
  int made = make.send(RTM_NEWLINK, NLM_F_CREATE | NLM_F_EXCL);
  if (made) {
    GTEST_SKIP() << "this kernel makes no sit tunnel here: " << strerror(made);
  }
  unsigned index = if_nametoindex(name);
  int added = changeAddress(
    RTM_NEWADDR, index, "2001:db8:fffe::1", 0, 0xffffffffu);
  GCU_Socket_Source s = source(address("2001:db8:fffe::2"));
  Request remove;
  struct ifinfomsg gone = {};
  gone.ifi_index = (int)index;
  remove.fixed(gone);
  remove.send(RTM_DELLINK, 0);
  ASSERT_EQ(0, added);
  ASSERT_TRUE(s.available) << s.os_error;
  EXPECT_EQ(index, s.interface_index);
  EXPECT_EQ(GCU_SOCKET_SOURCE_ENCAPSULATED, s.flags);
}

#endif // __linux__

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
