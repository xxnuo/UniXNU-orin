/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef LX_LINUX_IP_H
#define LX_LINUX_IP_H

#include <linux/types.h>

typedef __u16 __sum16;

struct iphdr {
#if defined(__LITTLE_ENDIAN_BITFIELD) || (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
	__u8 ihl:4, version:4;
#else
	__u8 version:4, ihl:4;
#endif
	__u8 tos;
	__be16 tot_len;
	__be16 id;
	__be16 frag_off;
	__u8 ttl;
	__u8 protocol;
	__sum16 check;
	__be32 saddr;
	__be32 daddr;
};

#define IPPROTO_ICMP 1
#define IPPROTO_TCP  6
#define IPPROTO_UDP  17

static inline struct iphdr *ip_hdr(const struct sk_buff *skb) {
	return (struct iphdr *)skb_network_header(skb);
}

#endif /* LX_LINUX_IP_H */
