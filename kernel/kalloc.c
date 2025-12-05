// Physical memory allocator, for user processes,
// kernel stacks, page-table pages,
// and pipe buffers. Allocates whole 4096-byte pages.

#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "riscv.h"
#include "defs.h"

void freerange(void *pa_start, void *pa_end);

extern char end[]; // first address after kernel.
                   // defined by kernel.ld.

struct run {
  struct run *next;
};

struct {
  struct spinlock lock;
  struct run *freelist;
} kmem;

#ifdef LAB_PGTBL
// Reserve a handful of 2MB-aligned regions for future superpage allocation.
// In this step we only carve them out so that 4KB allocator won't use them.
#define NSUPER_RESERVE 8
static void *super_resv[NSUPER_RESERVE];
static int super_nresv = 0;

// superpage free list (2MB chunks)
struct srun { struct srun *next; };
static struct {
  struct spinlock lock;
  struct srun *freelist;
} smem;

// return 1 if address p lies inside any reserved 2MB region.
static int
in_super_reserved(void *p)
{
  for(int i = 0; i < super_nresv; i++){
    char *base = (char*)super_resv[i];
    if((char*)p >= base && (char*)p < base + SUPERPGSIZE)
      return 1;
  }
  return 0;
}

// pick a few 2MB-aligned chunks from [pa_start, pa_end) and mark as reserved
static void
reserve_superpages(void *pa_start, void *pa_end)
{
  // start from the next 2MB boundary
  uint64 p = SUPERPGROUNDUP((uint64)pa_start);
  while(p + SUPERPGSIZE <= (uint64)pa_end && super_nresv < NSUPER_RESERVE){
    super_resv[super_nresv++] = (void*)p;
    p += SUPERPGSIZE;
  }
}
#endif

void
kinit()
{
  initlock(&kmem.lock, "kmem");
#ifdef LAB_PGTBL
  // Reserve a few 2MB chunks so they are not added to 4KB freelist.
  initlock(&smem.lock, "smem");
  reserve_superpages(end, (void*)PHYSTOP);
  // Build superpage freelist from reserved blocks.
  acquire(&smem.lock);
  smem.freelist = 0;
  for(int i = 0; i < super_nresv; i++){
    struct srun *r = (struct srun*)super_resv[i];
    r->next = smem.freelist;
    smem.freelist = r;
  }
  release(&smem.lock);
#endif
  freerange(end, (void*)PHYSTOP);
}

void
freerange(void *pa_start, void *pa_end)
{
  char *p;
  p = (char*)PGROUNDUP((uint64)pa_start);
  for(; p + PGSIZE <= (char*)pa_end; p += PGSIZE){
#ifdef LAB_PGTBL
    if(in_super_reserved(p))
      continue; // skip pages belonging to reserved 2MB regions
#endif
    kfree(p);
  }
}

#ifdef LAB_PGTBL
// Allocate one 2MB superpage (physically contiguous, 2MB-aligned), or 0 if none.
void *
superalloc(void)
{
  struct srun *r;
  acquire(&smem.lock);
  r = smem.freelist;
  if(r)
    smem.freelist = r->next;
  release(&smem.lock);
  if(r)
    memset((char*)r, 5, SUPERPGSIZE);
  return (void*)r;
}

// Free a 2MB superpage previously returned by superalloc().
void
superfree(void *pa)
{
  if(((uint64)pa % SUPERPGSIZE) != 0 || (char*)pa < end || (uint64)pa >= PHYSTOP)
    panic("superfree");
  // fill with junk to catch dangling refs
  memset(pa, 1, SUPERPGSIZE);
  struct srun *r = (struct srun*)pa;
  acquire(&smem.lock);
  r->next = smem.freelist;
  smem.freelist = r;
  release(&smem.lock);
}
#endif

// Free the page of physical memory pointed at by pa,
// which normally should have been returned by a
// call to kalloc().  (The exception is when
// initializing the allocator; see kinit above.)
void
kfree(void *pa)
{
  struct run *r;

  if(((uint64)pa % PGSIZE) != 0 || (char*)pa < end || (uint64)pa >= PHYSTOP)
    panic("kfree");

  // Fill with junk to catch dangling refs.
  memset(pa, 1, PGSIZE);

  r = (struct run*)pa;

  acquire(&kmem.lock);
  r->next = kmem.freelist;
  kmem.freelist = r;
  release(&kmem.lock);
}

// Allocate one 4096-byte page of physical memory.
// Returns a pointer that the kernel can use.
// Returns 0 if the memory cannot be allocated.
void *
kalloc(void)
{
  struct run *r;

  acquire(&kmem.lock);
  r = kmem.freelist;
  if(r)
    kmem.freelist = r->next;
  release(&kmem.lock);

  if(r)
    memset((char*)r, 5, PGSIZE); // fill with junk
  return (void*)r;
}
