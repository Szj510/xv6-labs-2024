#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "e1000_dev.h"

#define TX_RING_SIZE 16
static struct tx_desc tx_ring[TX_RING_SIZE] __attribute__((aligned(16)));
static char *tx_bufs[TX_RING_SIZE];

#define RX_RING_SIZE 16
static struct rx_desc rx_ring[RX_RING_SIZE] __attribute__((aligned(16)));
static char *rx_bufs[RX_RING_SIZE];

// remember where the e1000's registers live.
static volatile uint32 *regs;

struct spinlock e1000_lock;

// called by pci_init().
// xregs is the memory address at which the
// e1000's registers are mapped.
void
e1000_init(uint32 *xregs)
{
  int i;

  initlock(&e1000_lock, "e1000");

  regs = xregs;

  // Reset the device
  regs[E1000_IMS] = 0; // disable interrupts
  regs[E1000_CTL] |= E1000_CTL_RST;
  regs[E1000_IMS] = 0; // redisable interrupts
  __sync_synchronize();

  // [E1000 14.5] Transmit initialization
  memset(tx_ring, 0, sizeof(tx_ring));
  for (i = 0; i < TX_RING_SIZE; i++) {
    tx_ring[i].status = E1000_TXD_STAT_DD;
    tx_bufs[i] = 0;
  }
  regs[E1000_TDBAL] = (uint64) tx_ring;
  if(sizeof(tx_ring) % 128 != 0)
    panic("e1000");
  regs[E1000_TDLEN] = sizeof(tx_ring);
  regs[E1000_TDH] = regs[E1000_TDT] = 0;
  
  // [E1000 14.4] Receive initialization
  memset(rx_ring, 0, sizeof(rx_ring));
  for (i = 0; i < RX_RING_SIZE; i++) {
    rx_bufs[i] = kalloc();
    if (!rx_bufs[i])
      panic("e1000");
    rx_ring[i].addr = (uint64) rx_bufs[i];
  }
  regs[E1000_RDBAL] = (uint64) rx_ring;
  if(sizeof(rx_ring) % 128 != 0)
    panic("e1000");
  regs[E1000_RDH] = 0;
  regs[E1000_RDT] = RX_RING_SIZE - 1;
  regs[E1000_RDLEN] = sizeof(rx_ring);

  // filter by qemu's MAC address, 52:54:00:12:34:56
  regs[E1000_RA] = 0x12005452;
  regs[E1000_RA+1] = 0x5634 | (1<<31);
  // multicast table
  for (int i = 0; i < 4096/32; i++)
    regs[E1000_MTA + i] = 0;

  // transmitter control bits.
  regs[E1000_TCTL] = E1000_TCTL_EN |  // enable
    E1000_TCTL_PSP |                  // pad short packets
    (0x10 << E1000_TCTL_CT_SHIFT) |   // collision stuff
    (0x40 << E1000_TCTL_COLD_SHIFT);
  regs[E1000_TIPG] = 10 | (8<<10) | (6<<20); // inter-pkt gap

  // receiver control bits.
  regs[E1000_RCTL] = E1000_RCTL_EN | // enable receiver
    E1000_RCTL_BAM |                 // enable broadcast
    E1000_RCTL_SZ_2048 |             // 2048-byte rx buffers
    E1000_RCTL_SECRC;                // strip CRC
  
  // ask e1000 for receive interrupts.
  regs[E1000_RDTR] = 0; // interrupt after every received packet (no timer)
  regs[E1000_RADV] = 0; // interrupt after every packet (no timer)
  regs[E1000_IMS] = (1 << 7); // RXDW -- Receiver Descriptor Write Back
}

int
e1000_transmit(char *buf, int len)
{
  /*
   * My version (commented out):
   *
   * int idx = regs[E1000_TDT];
   * if (!(tx_ring[idx].status & E1000_TXD_STAT_DD)) {
   *   return -1; // no free descriptor
   * } else {
   *   if (tx_bufs[idx] != 0)
   *     kfree(tx_bufs[idx]);
   * }
   * tx_ring[idx].addr = (uint64) buf;
   * tx_ring[idx].length = len;
   * tx_ring[idx].cmd = E1000_TXD_CMD_EOP | E1000_TXD_CMD_RS;
   * tx_bufs[idx] = buf;
   * regs[E1000_TDT] = (idx + 1) % TX_RING_SIZE;
   * return 0;
   */

  if(buf == 0)
    return -1;
  if(len < 0 || len > DATA_MAX)
    return -1;

  // Wait for a free descriptor instead of failing spuriously.
  // This matches the rest of the lab code, which doesn't check transmit errors.
  acquire(&e1000_lock);
  struct tx_desc *desc;
  int idx;
  for(;;){
    idx = regs[E1000_TDT];
    desc = &tx_ring[idx];
    if(desc->status & E1000_TXD_STAT_DD)
      break;
    // Let other CPUs/interrupts run; then retry.
    release(&e1000_lock);
    for(volatile int spin = 0; spin < 1000; spin++)
      ;
    acquire(&e1000_lock);
  }

  // Safe to free the previous buffer associated with this descriptor.
  if(tx_bufs[idx] != 0){
    kfree(tx_bufs[idx]);
    tx_bufs[idx] = 0;
  }

  // Program the descriptor for this packet.
  desc->addr = (uint64)buf;
  desc->length = len;
  desc->cmd = E1000_TXD_CMD_EOP | E1000_TXD_CMD_RS;
  desc->status = 0; // clear DD; hardware will set DD when done

  // Remember buffer for later free once hardware sets DD.
  tx_bufs[idx] = buf;

  // Ensure descriptor writes are visible before updating TDT.
  __sync_synchronize();
  regs[E1000_TDT] = (idx + 1) % TX_RING_SIZE;

  release(&e1000_lock);
  return 0;
}

static void
e1000_recv(void)
{
  /*
   * My version:
   *
   * acquire(&e1000_lock);
   * int idx = (regs[E1000_RDT] + 1) % RX_RING_SIZE;
   * if (!(rx_ring[idx].status & E1000_RXD_STAT_DD)) {
   *   return;
   * }
   * while (rx_ring[idx].status & E1000_RXD_STAT_DD) {
   *   int addr = rx_ring[idx].addr;
   *   int length = rx_ring[idx].length;
   *   release(&e1000_lock);
   *   net_rx((char *)addr, length);
   *   char *new_buf = kalloc();
   *   rx_ring[idx].addr = (uint64)new_buf;
   *   rx_ring[idx].length = 0;
   *   rx_ring[idx].status = 0;
   *   regs[E1000_RDT] = idx;
   *   idx = (idx + 1) % RX_RING_SIZE;
   *   acquire(&e1000_lock);
   * }
   * release(&e1000_lock);
   */

  acquire(&e1000_lock);

  // Reclaim any transmit buffers whose descriptors have completed.
  // We do this on RX interrupts so TX buffers don't leak even if ring slots
  // are not reused later.
  for(int i = 0; i < TX_RING_SIZE; i++){
    if(tx_bufs[i] != 0 && (tx_ring[i].status & E1000_TXD_STAT_DD)){
      kfree(tx_bufs[i]);
      tx_bufs[i] = 0;
    }
  }

  // Start from the descriptor just past the current tail.
  uint32 idx = (regs[E1000_RDT] + 1) % RX_RING_SIZE;

  while(rx_ring[idx].status & E1000_RXD_STAT_DD){
    struct rx_desc *desc = &rx_ring[idx];

    // Buffer that hardware DMA'ed into.
    char *buf = rx_bufs[idx];
    int len = desc->length;

    // Allocate a replacement buffer before handing the old one up.
    char *newbuf = kalloc();
    if(newbuf == 0){
      // Out of memory: drop packet but keep receiving by reusing the old buffer.
      desc->status = 0;
      desc->length = 0;
      regs[E1000_RDT] = idx;
      release(&e1000_lock);
      return;
    }

    rx_bufs[idx] = newbuf;
    desc->addr = (uint64)newbuf;
    desc->status = 0;
    desc->length = 0;

    // Hand descriptor back to hardware.
    regs[E1000_RDT] = idx;

    // Move to next descriptor before calling into the network stack.
    idx = (idx + 1) % RX_RING_SIZE;

    release(&e1000_lock);

    // Deliver the received packet. net_rx() will kfree(buf) eventually.
    net_rx(buf, len);

    acquire(&e1000_lock);
  }

  release(&e1000_lock);

}

void
e1000_intr(void)
{
  // tell the e1000 we've seen this interrupt;
  // without this the e1000 won't raise any
  // further interrupts.
  regs[E1000_ICR] = 0xffffffff;

  e1000_recv();
}
