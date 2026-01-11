#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "fs.h"
#include "sleeplock.h"
#include "file.h"
#include "net.h"

// xv6's ethernet and IP addresses
static uint8 local_mac[ETHADDR_LEN] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
static uint32 local_ip = MAKE_IP_ADDR(10, 0, 2, 15);

// qemu host's ethernet address.
static uint8 host_mac[ETHADDR_LEN] = { 0x52, 0x55, 0x0a, 0x00, 0x02, 0x02 };

static struct spinlock netlock;

//
// Data structure M: a bounded mapping from UDP destination ports to
// per-port receive queues.
//
// Why we need it:
// - Many processes may call recv(); the kernel must decide which process
//   gets which incoming UDP packet.
// - UDP's destination port is the demultiplexing key.
//
// Bound the number of simultaneously bound ports (avoid unbounded memory use).
#define UDP_MAX_BINDINGS 16
// Bound the number of queued packets per bound port (avoid memory exhaustion).
#define UDP_RXQ_LEN 16

// One queued incoming packet.
// Ownership: once enqueued, the queue owns pkt (must eventually kfree()).
struct udp_pkt {
  char *pkt; // points to a full ethernet frame (kalloc()'d page)
  int len;   // length in bytes of valid data in pkt
};

// One binding: (UDP port -> owner process + bounded receive queue).
struct udp_binding {
  int used;            // 0 = free slot; 1 = active binding
  uint16 dport;        // destination UDP port (host byte order)
  struct proc *owner;  // process that called bind(dport)

  // Ring buffer queue of received packets.
  // head: index of next packet to dequeue.
  // tail: index of next slot to enqueue into.
  // count: number of valid packets currently queued.
  uint32 head;
  uint32 tail;
  uint32 count;
  struct udp_pkt q[UDP_RXQ_LEN];
};

static struct udp_binding udp_bindings[UDP_MAX_BINDINGS];

static struct udp_binding*
udp_lookup(uint16 dport)
{
  for(int i = 0; i < UDP_MAX_BINDINGS; i++){
    if(udp_bindings[i].used && udp_bindings[i].dport == dport)
      return &udp_bindings[i];
  }
  return 0;
}

void
netinit(void)
{
  initlock(&netlock, "netlock");
  memset(udp_bindings, 0, sizeof(udp_bindings));
}


//
// bind(int port)
// prepare to receive UDP packets address to the port,
// i.e. allocate any queues &c needed.
//
uint64
sys_bind(void)
{
  struct proc *p = myproc();
  int port;
  argint(0, &port);

  // Port must fit in 16 bits.
  if(port < 0 || port > 0xffff)
    return -1;
  uint16 dport = (uint16)port;

  acquire(&netlock);

  // If already bound, allow idempotent bind by the same process,
  // but reject if another process owns the port.
  struct udp_binding *existing = udp_lookup(dport);
  if(existing){
    if(existing->owner == p){
      release(&netlock);
      return 0;
    }
    release(&netlock);
    return -1;
  }

  // Find a free slot in the bounded binding table.
  struct udp_binding *slot = 0;
  for(int i = 0; i < UDP_MAX_BINDINGS; i++){
    if(udp_bindings[i].used == 0){
      slot = &udp_bindings[i];
      break;
    }
  }
  if(slot == 0){
    release(&netlock);
    return -1;
  }

  // Insert mapping: port -> empty queue.
  memset(slot, 0, sizeof(*slot));
  slot->used = 1;
  slot->dport = dport;
  slot->owner = p;
  // head/tail/count already zero, meaning the queue is empty.

  release(&netlock);
  return 0;
}

//
// unbind(int port)
// release any resources previously created by bind(port);
// from now on UDP packets addressed to port should be dropped.
//
uint64
sys_unbind(void)
{
  //
  // Optional: Your code here.
  //

  return 0;
}

//
// recv(int dport, int *src, short *sport, char *buf, int maxlen)
// if there's a received UDP packet already queued that was
// addressed to dport, then return it.
// otherwise wait for such a packet.
//
// sets *src to the IP source address.
// sets *sport to the UDP source port.
// copies up to maxlen bytes of UDP payload to buf.
// returns the number of bytes copied,
// and -1 if there was an error.
//
// dport, *src, and *sport are host byte order.
// bind(dport) must previously have been called.
//
uint64
sys_recv(void)
{
  struct proc *p = myproc();
  int dport;
  uint64 srcva;
  uint64 sportva;
  uint64 bufva;
  int maxlen;

  argint(0, &dport);
  argaddr(1, &srcva);
  argaddr(2, &sportva);
  argaddr(3, &bufva);
  argint(4, &maxlen);

  if(dport < 0 || dport > 0xffff)
    return -1;
  if(maxlen < 0)
    return -1;

  acquire(&netlock);
  struct udp_binding *b = udp_lookup((uint16)dport);
  if(b == 0 || b->owner != p){
    release(&netlock);
    return -1;
  }

  // Wait for a packet to arrive.
  while(b->count == 0){
    sleep(b, &netlock);
    // after wakeup(), netlock is held again.
    if(b->used == 0 || b->owner != p){
      release(&netlock);
      return -1;
    }
  }

  // Dequeue one packet.
  struct udp_pkt up = b->q[b->head];
  b->q[b->head].pkt = 0;
  b->q[b->head].len = 0;
  b->head = (b->head + 1) % UDP_RXQ_LEN;
  b->count--;
  release(&netlock);

  // Parse enough headers to find src IP, src port, and payload.
  if(up.pkt == 0 || up.len < (int)(sizeof(struct eth) + sizeof(struct ip) + sizeof(struct udp))){
    if(up.pkt)
      kfree(up.pkt);
    return -1;
  }

  struct eth *eth = (struct eth *)up.pkt;
  struct ip *ip = (struct ip *)(eth + 1);
  int ip_v = ip->ip_vhl >> 4;
  int ip_hlen = (ip->ip_vhl & 0x0f) * 4;
  if(ip_v != 4 || ip_hlen < (int)sizeof(struct ip)){
    kfree(up.pkt);
    return -1;
  }
  if(up.len < (int)(sizeof(struct eth) + ip_hlen + sizeof(struct udp))){
    kfree(up.pkt);
    return -1;
  }

  struct udp *udp = (struct udp *)((char *)ip + ip_hlen);
  int ulen = ntohs(udp->ulen);
  if(ulen < (int)sizeof(struct udp)){
    kfree(up.pkt);
    return -1;
  }
  int payload_len = ulen - (int)sizeof(struct udp);
  char *payload = (char *)(udp + 1);

  // Clamp to what we actually have in the received buffer.
  int cap = up.len - (int)(payload - up.pkt);
  if(payload_len > cap)
    payload_len = cap;
  if(payload_len < 0)
    payload_len = 0;

  int ncopy = payload_len;
  if(ncopy > maxlen)
    ncopy = maxlen;

  int src = ntohl(ip->ip_src);
  uint16 sport = ntohs(udp->sport);

  if(copyout(p->pagetable, srcva, (char *)&src, sizeof(src)) < 0 ||
     copyout(p->pagetable, sportva, (char *)&sport, sizeof(sport)) < 0 ||
     copyout(p->pagetable, bufva, payload, ncopy) < 0){
    kfree(up.pkt);
    return -1;
  }

  kfree(up.pkt);
  return ncopy;
}

// This code is lifted from FreeBSD's ping.c, and is copyright by the Regents
// of the University of California.
static unsigned short
in_cksum(const unsigned char *addr, int len)
{
  int nleft = len;
  const unsigned short *w = (const unsigned short *)addr;
  unsigned int sum = 0;
  unsigned short answer = 0;

  /*
   * Our algorithm is simple, using a 32 bit accumulator (sum), we add
   * sequential 16 bit words to it, and at the end, fold back all the
   * carry bits from the top 16 bits into the lower 16 bits.
   */
  while (nleft > 1)  {
    sum += *w++;
    nleft -= 2;
  }

  /* mop up an odd byte, if necessary */
  if (nleft == 1) {
    *(unsigned char *)(&answer) = *(const unsigned char *)w;
    sum += answer;
  }

  /* add back carry outs from top 16 bits to low 16 bits */
  sum = (sum & 0xffff) + (sum >> 16);
  sum += (sum >> 16);
  /* guaranteed now that the lower 16 bits of sum are correct */

  answer = ~sum; /* truncate to 16 bits */
  return answer;
}

//
// send(int sport, int dst, int dport, char *buf, int len)
//
uint64
sys_send(void)
{
  struct proc *p = myproc();
  int sport;
  int dst;
  int dport;
  uint64 bufaddr;
  int len;

  argint(0, &sport);
  argint(1, &dst);
  argint(2, &dport);
  argaddr(3, &bufaddr);
  argint(4, &len);

  int total = len + sizeof(struct eth) + sizeof(struct ip) + sizeof(struct udp);
  if(total > PGSIZE)
    return -1;

  char *buf = kalloc();
  if(buf == 0){
    printf("sys_send: kalloc failed\n");
    return -1;
  }
  memset(buf, 0, PGSIZE);

  struct eth *eth = (struct eth *) buf;
  memmove(eth->dhost, host_mac, ETHADDR_LEN);
  memmove(eth->shost, local_mac, ETHADDR_LEN);
  eth->type = htons(ETHTYPE_IP);

  struct ip *ip = (struct ip *)(eth + 1);
  ip->ip_vhl = 0x45; // version 4, header length 4*5
  ip->ip_tos = 0;
  ip->ip_len = htons(sizeof(struct ip) + sizeof(struct udp) + len);
  ip->ip_id = 0;
  ip->ip_off = 0;
  ip->ip_ttl = 100;
  ip->ip_p = IPPROTO_UDP;
  ip->ip_src = htonl(local_ip);
  ip->ip_dst = htonl(dst);
  ip->ip_sum = in_cksum((unsigned char *)ip, sizeof(*ip));

  struct udp *udp = (struct udp *)(ip + 1);
  udp->sport = htons(sport);
  udp->dport = htons(dport);
  udp->ulen = htons(len + sizeof(struct udp));

  char *payload = (char *)(udp + 1);
  if(copyin(p->pagetable, payload, bufaddr, len) < 0){
    kfree(buf);
    printf("send: copyin failed\n");
    return -1;
  }

  e1000_transmit(buf, total);

  return 0;
}

void
ip_rx(char *buf, int len)
{
  // don't delete this printf; make grade depends on it.
  static int seen_ip = 0;
  if(seen_ip == 0)
    printf("ip_rx: received an IP packet\n");
  seen_ip = 1;

  /*
   * My version:
   *
   * if(len < (int)(sizeof(struct eth) + sizeof(struct ip))){
   *   kfree(buf);
   *   return;
   * }
   * struct eth *eth = (struct eth *)buf;
   * struct ip *ip = (struct ip *)(eth + 1);
   * if(ip->ip_p != IPPROTO_UDP){
   *   kfree(buf);
   *   return;
   * }
   *
   * // Read UDP destination port.
   * struct udp *udp = (struct udp *)(ip + 1);
   * uint16 dport = ntohs(udp->dport);
   *
   * // Map port -> queue; drop if unbound or queue full.
   * acquire(&netlock);
   * struct udp_binding *b = udp_lookup(dport);
   * if(b == 0 || b->count >= UDP_RXQ_LEN){
   *   release(&netlock);
   *   kfree(buf);
   *   return;
   * }
   *
   * // Enqueue the packet and wake any sleeping receiver.
   * b->q[b->tail].pkt = buf;
   * b->q[b->tail].len = len;
   * b->tail = (b->tail + 1) % UDP_RXQ_LEN;
   * b->count++;
   * wakeup(b);
   * release(&netlock);
   */

  // Parse headers and decide whether this is a UDP packet that some
  // user process has bound to.
  if(len < (int)(sizeof(struct eth) + sizeof(struct ip))){
    kfree(buf);
    return;
  }

  struct eth *eth = (struct eth *)buf;
  struct ip *ip = (struct ip *)(eth + 1);

  // ip_vhl: high 4 bits = version, low 4 bits = header length in 32-bit words.
  int ip_v = ip->ip_vhl >> 4;
  int ip_hlen = (ip->ip_vhl & 0x0f) * 4;
  if(ip_v != 4 || ip_hlen < (int)sizeof(struct ip)){
    kfree(buf);
    return;
  }
  if(len < (int)(sizeof(struct eth) + ip_hlen)){
    kfree(buf);
    return;
  }

  // Only accept packets addressed to us.
  if(ntohl(ip->ip_dst) != local_ip){
    kfree(buf);
    return;
  }

  // Total IP length includes IP header.
  int ip_total = ntohs(ip->ip_len);
  if(ip_total < ip_hlen || ip_total > (len - (int)sizeof(struct eth))){
    kfree(buf);
    return;
  }

  // Only handle UDP for this lab.
  if(ip->ip_p != IPPROTO_UDP){
    kfree(buf);
    return;
  }
  if(ip_total < ip_hlen + (int)sizeof(struct udp)){
    kfree(buf);
    return;
  }

  struct udp *udp = (struct udp *)((char *)ip + ip_hlen);
  int ulen = ntohs(udp->ulen);
  if(ulen < (int)sizeof(struct udp) || ulen > (ip_total - ip_hlen)){
    kfree(buf);
    return;
  }

  uint16 dport = ntohs(udp->dport);

  acquire(&netlock);
  struct udp_binding *b = udp_lookup(dport);
  if(b == 0){
    // No process bound to this port: drop.
    release(&netlock);
    kfree(buf);
    return;
  }
  if(b->count >= UDP_RXQ_LEN){
    // Queue full: drop to avoid unbounded memory use.
    release(&netlock);
    kfree(buf);
    return;
  }

  // Enqueue the full packet buffer; sys_recv() will dequeue and kfree().
  b->q[b->tail].pkt = buf;
  b->q[b->tail].len = len;
  b->tail = (b->tail + 1) % UDP_RXQ_LEN;
  b->count++;

  // Wake up any receivers sleeping on this binding's queue.
  wakeup(b);
  release(&netlock);
}

//
// send an ARP reply packet to tell qemu to map
// xv6's ip address to its ethernet address.
// this is the bare minimum needed to persuade
// qemu to send IP packets to xv6; the real ARP
// protocol is more complex.
//
void
arp_rx(char *inbuf)
{
  static int seen_arp = 0;

  if(seen_arp){
    kfree(inbuf);
    return;
  }
  printf("arp_rx: received an ARP packet\n");
  seen_arp = 1;

  struct eth *ineth = (struct eth *) inbuf;
  struct arp *inarp = (struct arp *) (ineth + 1);

  char *buf = kalloc();
  if(buf == 0)
    panic("send_arp_reply");
  
  struct eth *eth = (struct eth *) buf;
  memmove(eth->dhost, ineth->shost, ETHADDR_LEN); // ethernet destination = query source
  memmove(eth->shost, local_mac, ETHADDR_LEN); // ethernet source = xv6's ethernet address
  eth->type = htons(ETHTYPE_ARP);

  struct arp *arp = (struct arp *)(eth + 1);
  arp->hrd = htons(ARP_HRD_ETHER);
  arp->pro = htons(ETHTYPE_IP);
  arp->hln = ETHADDR_LEN;
  arp->pln = sizeof(uint32);
  arp->op = htons(ARP_OP_REPLY);

  memmove(arp->sha, local_mac, ETHADDR_LEN);
  arp->sip = htonl(local_ip);
  memmove(arp->tha, ineth->shost, ETHADDR_LEN);
  arp->tip = inarp->sip;

  e1000_transmit(buf, sizeof(*eth) + sizeof(*arp));

  kfree(inbuf);
}

void
net_rx(char *buf, int len)
{
  struct eth *eth = (struct eth *) buf;

  if(len >= sizeof(struct eth) + sizeof(struct arp) &&
     ntohs(eth->type) == ETHTYPE_ARP){
    arp_rx(buf);
  } else if(len >= sizeof(struct eth) + sizeof(struct ip) &&
     ntohs(eth->type) == ETHTYPE_IP){
    ip_rx(buf, len);
  } else {
    kfree(buf);
  }
}
