#include "param.h"
#include "types.h"
#include "memlayout.h"
#include "elf.h"
#include "riscv.h"
#include "defs.h"
#include "spinlock.h"
#include "proc.h"
#include "fs.h"

/*
 * the kernel's page table.
 */
pagetable_t kernel_pagetable;

extern char etext[];  // kernel.ld sets this to end of kernel code.

extern char trampoline[]; // trampoline.S

// Make a direct-map page table for the kernel.
pagetable_t
kvmmake(void)
{
  pagetable_t kpgtbl;

  kpgtbl = (pagetable_t) kalloc();
  memset(kpgtbl, 0, PGSIZE);

  // uart registers
  kvmmap(kpgtbl, UART0, UART0, PGSIZE, PTE_R | PTE_W);

  // virtio mmio disk interface
  kvmmap(kpgtbl, VIRTIO0, VIRTIO0, PGSIZE, PTE_R | PTE_W);

#ifdef LAB_NET
  // PCI-E ECAM (configuration space), for pci.c
  kvmmap(kpgtbl, 0x30000000L, 0x30000000L, 0x10000000, PTE_R | PTE_W);

  // pci.c maps the e1000's registers here.
  kvmmap(kpgtbl, 0x40000000L, 0x40000000L, 0x20000, PTE_R | PTE_W);
#endif  

  // PLIC
  kvmmap(kpgtbl, PLIC, PLIC, 0x4000000, PTE_R | PTE_W);

  // map kernel text executable and read-only.
  kvmmap(kpgtbl, KERNBASE, KERNBASE, (uint64)etext-KERNBASE, PTE_R | PTE_X);

  // map kernel data and the physical RAM we'll make use of.
  kvmmap(kpgtbl, (uint64)etext, (uint64)etext, PHYSTOP-(uint64)etext, PTE_R | PTE_W);

  // map the trampoline for trap entry/exit to
  // the highest virtual address in the kernel.
  kvmmap(kpgtbl, TRAMPOLINE, (uint64)trampoline, PGSIZE, PTE_R | PTE_X);

  // allocate and map a kernel stack for each process.
  proc_mapstacks(kpgtbl);
  
  return kpgtbl;
}

// Initialize the one kernel_pagetable
void
kvminit(void)
{
  kernel_pagetable = kvmmake();
}

// Switch h/w page table register to the kernel's page table,
// and enable paging.
void
kvminithart()
{
  // wait for any previous writes to the page table memory to finish.
  sfence_vma();

  w_satp(MAKE_SATP(kernel_pagetable));

  // flush stale entries from the TLB.
  sfence_vma();
}

// Return the address of the PTE in page table pagetable
// that corresponds to virtual address va.  If alloc!=0,
// create any required page-table pages.
//
// The risc-v Sv39 scheme has three levels of page-table
// pages. A page-table page contains 512 64-bit PTEs.
// A 64-bit virtual address is split into five fields:
//   39..63 -- must be zero.
//   30..38 -- 9 bits of level-2 index.
//   21..29 -- 9 bits of level-1 index.
//   12..20 -- 9 bits of level-0 index.
//    0..11 -- 12 bits of byte offset within the page.
pte_t *
walk(pagetable_t pagetable, uint64 va, int alloc)
{
  if(va >= MAXVA)
    panic("walk");

  for(int level = 2; level > 0; level--) {
    pte_t *pte = &pagetable[PX(level, va)];
    if(*pte & PTE_V) {
      pagetable = (pagetable_t)PTE2PA(*pte);
#ifdef LAB_PGTBL
      if(PTE_LEAF(*pte)) {
        return pte;
      }
#endif
    } else {
      if(!alloc || (pagetable = (pde_t*)kalloc()) == 0)
        return 0;
      memset(pagetable, 0, PGSIZE);
      *pte = PA2PTE(pagetable) | PTE_V;
    }
  }
  return &pagetable[PX(0, va)];
}

// Look up a virtual address, return the physical address,
// or 0 if not mapped.
// Can only be used to look up user pages.
uint64
walkaddr(pagetable_t pagetable, uint64 va)
{
  pte_t *pte = 0;
  uint64 pa;

  if(va >= MAXVA)
    return 0;

#ifdef LAB_PGTBL
  // Manually walk to find leaf level for correct offset computation.
  pagetable_t pt = pagetable;
  int level;
  for(level = 2; level > 0; level--){
    pte = &pt[PX(level, va)];
    if((*pte & PTE_V) == 0)
      return 0;
    if(PTE_LEAF(*pte))
      break; // leaf at this level
    pt = (pagetable_t)PTE2PA(*pte);
  }
  if(level == 0){
    pte = &pt[PX(0, va)];
    if((*pte & PTE_V) == 0)
      return 0;
  }
  if((*pte & PTE_U) == 0)
    return 0;
  pa = PTE2PA(*pte);
  if(level == 1)
    pa += (va & (SUPERPGSIZE - 1));
  else
    pa += (va & (PGSIZE - 1));
  return pa;
#else
  pte = walk(pagetable, va, 0);
  if(pte == 0)
    return 0;
  if((*pte & PTE_V) == 0)
    return 0;
  if((*pte & PTE_U) == 0)
    return 0;
  pa = PTE2PA(*pte);
  return pa;
#endif
}


// add a mapping to the kernel page table.
// only used when booting.
// does not flush TLB or enable paging.
void
kvmmap(pagetable_t kpgtbl, uint64 va, uint64 pa, uint64 sz, int perm)
{
  if(mappages(kpgtbl, va, sz, pa, perm) != 0)
    panic("kvmmap");
}

// Create PTEs for virtual addresses starting at va that refer to
// physical addresses starting at pa.
// va and size MUST be page-aligned.
// Returns 0 on success, -1 if walk() couldn't
// allocate a needed page-table page.
int
mappages(pagetable_t pagetable, uint64 va, uint64 size, uint64 pa, int perm)
{
  uint64 a, last;
  pte_t *pte;

  if((va % PGSIZE) != 0)
    panic("mappages: va not aligned");

  if((size % PGSIZE) != 0)
    panic("mappages: size not aligned");

  if(size == 0)
    panic("mappages: size");
  
  a = va;
  last = va + size - PGSIZE;
  for(;;){
    if((pte = walk(pagetable, a, 1)) == 0)
      return -1;
    if(*pte & PTE_V)
      panic("mappages: remap");
    *pte = PA2PTE(pa) | perm | PTE_V;
    if(a == last)
      break;
    a += PGSIZE;
    pa += PGSIZE;
  }
  return 0;
}

// Map a range with 2MB superpages by installing L1 leaf PTEs.
// size must be a multiple of SUPERPGSIZE and va/pa must be SUPERPGSIZE-aligned.
#ifdef LAB_PGTBL
static int
mappages_super(pagetable_t pagetable, uint64 va, uint64 pa, uint64 size, int perm)
{
  if((va % SUPERPGSIZE) != 0 || (pa % SUPERPGSIZE) != 0 || (size % SUPERPGSIZE) != 0)
    panic("mappages_super: alignment");

  for(uint64 a = va; a < va + size; a += SUPERPGSIZE, pa += SUPERPGSIZE){
    // Level-2 (top) PTE
    pte_t *pte2 = &pagetable[PX(2, a)];
    pagetable_t pt1;
    if((*pte2 & PTE_V) == 0){
      pt1 = (pagetable_t)kalloc();
      if(pt1 == 0)
        return -1;
      memset(pt1, 0, PGSIZE);
      *pte2 = PA2PTE((uint64)pt1) | PTE_V;
    }else{
      if(PTE_LEAF(*pte2))
        return -1; // conflict: leaf at L2
      pt1 = (pagetable_t)PTE2PA(*pte2);
    }

    // Install L1 leaf for this 2MB chunk
    pte_t *pte1 = &pt1[PX(1, a)];
    if(*pte1 & PTE_V)
      return -1; // conflict
    *pte1 = PA2PTE(pa) | perm | PTE_V;
  }
  return 0;
}
#endif

// Remove npages of mappings starting from va. va must be
// page-aligned. The mappings must exist.
// Optionally free the physical memory.
void
uvmunmap(pagetable_t pagetable, uint64 va, uint64 npages, int do_free)
{
  uint64 a;
  pte_t *pte;
  int sz;

  if((va % PGSIZE) != 0)
    panic("uvmunmap: not aligned");

  for(a = va; a < va + npages*PGSIZE; a += sz){
#ifdef LAB_PGTBL
    // detect leaf level (L1 superpage or L0 regular page)
    pagetable_t pt = pagetable;
    int level;
    for(level = 2; level > 0; level--){
      pte = &pt[PX(level, a)];
      if((*pte & PTE_V) == 0)
        panic("uvmunmap: not mapped");
      if(PTE_LEAF(*pte))
        break;
      pt = (pagetable_t)PTE2PA(*pte);
    }
    if(level == 0){
      // descend to level-0 entry
      pt = (pagetable_t)PTE2PA(*pte);
      pte = &pt[PX(0, a)];
      if((*pte & PTE_V) == 0)
        panic("uvmunmap: not mapped");
    }
    if((*pte & PTE_V) == 0)
      panic("uvmunmap: not mapped");
    if(PTE_FLAGS(*pte) == PTE_V)
      panic("uvmunmap: not a leaf");
    sz = (level == 1) ? SUPERPGSIZE : PGSIZE;
    if(do_free){
      uint64 pa = PTE2PA(*pte);
      if(level == 1)
        superfree((void*)pa);
      else
        kfree((void*)pa);
    }
    *pte = 0;
#else
    sz = PGSIZE;
    if((pte = walk(pagetable, a, 0)) == 0)
      panic("uvmunmap: walk");
    if((*pte & PTE_V) == 0) {
      printf("va=%ld pte=%ld\n", a, *pte);
      panic("uvmunmap: not mapped");
    }
    if(PTE_FLAGS(*pte) == PTE_V)
      panic("uvmunmap: not a leaf");
    if(do_free){
      uint64 pa = PTE2PA(*pte);
      kfree((void*)pa);
    }
    *pte = 0;
#endif
  }
}

// create an empty user page table.
// returns 0 if out of memory.
pagetable_t
uvmcreate()
{
  pagetable_t pagetable;
  pagetable = (pagetable_t) kalloc();
  if(pagetable == 0)
    return 0;
  memset(pagetable, 0, PGSIZE);
  return pagetable;
}

// Load the user initcode into address 0 of pagetable,
// for the very first process.
// sz must be less than a page.
void
uvmfirst(pagetable_t pagetable, uchar *src, uint sz)
{
  char *mem;

  if(sz >= PGSIZE)
    panic("uvmfirst: more than a page");
  mem = kalloc();
  memset(mem, 0, PGSIZE);
  mappages(pagetable, 0, PGSIZE, (uint64)mem, PTE_W|PTE_R|PTE_X|PTE_U);
  memmove(mem, src, sz);
}


// Allocate PTEs and physical memory to grow process from oldsz to
// newsz, which need not be page aligned.  Returns new size or 0 on error.
uint64
uvmalloc(pagetable_t pagetable, uint64 oldsz, uint64 newsz, int xperm)
{
  char *mem;
  uint64 a;
  int sz;

  if(newsz < oldsz)
    return oldsz;

  oldsz = PGROUNDUP(oldsz);

#ifdef LAB_PGTBL
  // fast path: try to use superpages for the 2MB-aligned middle window
  uint64 cur = oldsz;
  uint64 mid_start = SUPERPGROUNDUP(oldsz);
  if(mid_start < oldsz) mid_start = oldsz; // safety
  if(mid_start > newsz) mid_start = newsz;
  // head: map [oldsz, mid_start) with 4KB pages
  for(a = cur; a < mid_start; a += sz){
    sz = PGSIZE;
    mem = kalloc();
    if(mem == 0){
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
#ifndef LAB_SYSCALL
    memset(mem, 0, sz);
#endif
    if(mappages(pagetable, a, sz, (uint64)mem, PTE_R|PTE_U|xperm) != 0){
      kfree(mem);
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
  }
  cur = mid_start;

  // compute mid_end 2MB aligned down from newsz
  uint64 mid_end = SUPERPGROUNDUP(newsz);
  if(mid_end > newsz) mid_end -= SUPERPGSIZE; // floor to <= newsz
  if(mid_end < mid_start) mid_end = mid_start;

  // middle: map [mid_start, mid_end) with 2MB superpages if possible
  for(a = cur; a + SUPERPGSIZE <= mid_end; a += SUPERPGSIZE){
    void *spa = superalloc();
    if(spa == 0){
      // fall back to 4KB mapping for the rest (including this 2MB chunk)
      break;
    }
  // map this 2MB chunk via an L1 leaf
  if(mappages_super(pagetable, a, (uint64)spa, SUPERPGSIZE, PTE_R|PTE_U|xperm) < 0){
      superfree(spa);
      // fall back to 4KB for this chunk and the remainder of middle
      break;
    }
    cur = a + SUPERPGSIZE;
  }

  // map any remaining middle range (from cur to mid_end) with 4KB pages
  for(a = cur; a < mid_end; a += sz){
    sz = PGSIZE;
    mem = kalloc();
    if(mem == 0){
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
#ifndef LAB_SYSCALL
    memset(mem, 0, sz);
#endif
    if(mappages(pagetable, a, sz, (uint64)mem, PTE_R|PTE_U|xperm) != 0){
      kfree(mem);
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
  }
  cur = mid_end;

  // tail: map [mid_end, newsz) with 4KB pages
  for(a = cur; a < newsz; a += sz){
    sz = PGSIZE;
    mem = kalloc();
    if(mem == 0){
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
#ifndef LAB_SYSCALL
    memset(mem, 0, sz);
#endif
    if(mappages(pagetable, a, sz, (uint64)mem, PTE_R|PTE_U|xperm) != 0){
      kfree(mem);
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
  }
  return newsz;
#else
  // original 4KB-only path
  for(a = oldsz; a < newsz; a += sz){
    sz = PGSIZE;
    mem = kalloc();
    if(mem == 0){
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
#ifndef LAB_SYSCALL
    memset(mem, 0, sz);
#endif
    if(mappages(pagetable, a, sz, (uint64)mem, PTE_R|PTE_U|xperm) != 0){
      kfree(mem);
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
  }
  return newsz;
#endif
}

// Deallocate user pages to bring the process size from oldsz to
// newsz.  oldsz and newsz need not be page-aligned, nor does newsz
// need to be less than oldsz.  oldsz can be larger than the actual
// process size.  Returns the new process size.
uint64
uvmdealloc(pagetable_t pagetable, uint64 oldsz, uint64 newsz)
{
  if(newsz >= oldsz)
    return oldsz;

  if(PGROUNDUP(newsz) < PGROUNDUP(oldsz)){
    int npages = (PGROUNDUP(oldsz) - PGROUNDUP(newsz)) / PGSIZE;
    uvmunmap(pagetable, PGROUNDUP(newsz), npages, 1);
  }

  return newsz;
}

// Recursively free page-table pages.
// All leaf mappings must already have been removed.
void
freewalk(pagetable_t pagetable)
{
  // there are 2^9 = 512 PTEs in a page table.
  for(int i = 0; i < 512; i++){
    pte_t pte = pagetable[i];
    if((pte & PTE_V) && (pte & (PTE_R|PTE_W|PTE_X)) == 0){
      // this PTE points to a lower-level page table.
      uint64 child = PTE2PA(pte);
      freewalk((pagetable_t)child);
      pagetable[i] = 0;
    } else if(pte & PTE_V){
      panic("freewalk: leaf");
    }
  }
  kfree((void*)pagetable);
}

// Free user memory pages,
// then free page-table pages.
void
uvmfree(pagetable_t pagetable, uint64 sz)
{
  if(sz > 0)
    uvmunmap(pagetable, 0, PGROUNDUP(sz)/PGSIZE, 1);
  freewalk(pagetable);
}

// Given a parent process's page table, copy
// its memory into a child's page table.
// Copies both the page table and the
// physical memory.
// returns 0 on success, -1 on failure.
// frees any allocated pages on failure.
int
uvmcopy(pagetable_t old, pagetable_t new, uint64 sz)
{
  pte_t *pte;
  uint64 pa, i;
  uint flags;
  char *mem;
  int szinc;

#ifdef LAB_PGTBL
  for(i = 0; i < sz; i += szinc){
    // Determine mapping level at VA i in parent.
    pagetable_t pt = old;
    int level;
    for(level = 2; level > 0; level--){
      pte = &pt[PX(level, i)];
      if((*pte & PTE_V) == 0)
        panic("uvmcopy: pte should exist");
      if(PTE_LEAF(*pte))
        break;
      pt = (pagetable_t)PTE2PA(*pte);
    }
    if(level == 0)
      pte = &pt[PX(0, i)];
    if((*pte & PTE_V) == 0)
      panic("uvmcopy: page not present");

    pa = PTE2PA(*pte);
    flags = PTE_FLAGS(*pte);
    if(level == 1){
      // copy a full 2MB superpage
      void *s = superalloc();
      if(s == 0)
        goto err;
      memmove(s, (void*)pa, SUPERPGSIZE);
      if(mappages_super(new, i, (uint64)s, SUPERPGSIZE, flags) < 0){
        superfree(s);
        goto err;
      }
      szinc = SUPERPGSIZE;
    } else {
      // 4KB page
      mem = kalloc();
      if(mem == 0)
        goto err;
      memmove(mem, (char*)pa, PGSIZE);
      if(mappages(new, i, PGSIZE, (uint64)mem, flags) != 0){
        kfree(mem);
        goto err;
      }
      szinc = PGSIZE;
    }
  }
  return 0;
#else
  for(i = 0; i < sz; i += szinc){
    szinc = PGSIZE;
    if((pte = walk(old, i, 0)) == 0)
      panic("uvmcopy: pte should exist");
    if((*pte & PTE_V) == 0)
      panic("uvmcopy: page not present");
    pa = PTE2PA(*pte);
    flags = PTE_FLAGS(*pte);
    if((mem = kalloc()) == 0)
      goto err;
    memmove(mem, (char*)pa, PGSIZE);
    if(mappages(new, i, PGSIZE, (uint64)mem, flags) != 0){
      kfree(mem);
      goto err;
    }
  }
  return 0;
#endif

 err:
  uvmunmap(new, 0, i / PGSIZE, 1);
  return -1;
}

// mark a PTE invalid for user access.
// used by exec for the user stack guard page.
void
uvmclear(pagetable_t pagetable, uint64 va)
{
  pte_t *pte;
  
  pte = walk(pagetable, va, 0);
  if(pte == 0)
    panic("uvmclear");
  *pte &= ~PTE_U;
}

// Copy from kernel to user.
// Copy len bytes from src to virtual address dstva in a given page table.
// Return 0 on success, -1 on error.
int
copyout(pagetable_t pagetable, uint64 dstva, char *src, uint64 len)
{
  uint64 n, va0, pa0;
  pte_t *pte;

  while(len > 0){
    va0 = PGROUNDDOWN(dstva);
    if (va0 >= MAXVA)
      return -1;
    if((pte = walk(pagetable, va0, 0)) == 0) {
      // printf("copyout: pte should exist 0x%x %d\n", dstva, len);
      return -1;
    }


    // forbid copyout over read-only user text pages.
    if((*pte & PTE_W) == 0)
      return -1;
    
    pa0 = walkaddr(pagetable, va0);
    if(pa0 == 0)
      return -1;
    n = PGSIZE - (dstva - va0);
    if(n > len)
      n = len;
    memmove((void *)(pa0 + (dstva - va0)), src, n);

    len -= n;
    src += n;
    dstva = va0 + PGSIZE;
  }
  return 0;
}

// Copy from user to kernel.
// Copy len bytes to dst from virtual address srcva in a given page table.
// Return 0 on success, -1 on error.
int
copyin(pagetable_t pagetable, char *dst, uint64 srcva, uint64 len)
{
  uint64 n, va0, pa0;
  
  while(len > 0){
    va0 = PGROUNDDOWN(srcva);
    pa0 = walkaddr(pagetable, va0);
    if(pa0 == 0)
      return -1;
    n = PGSIZE - (srcva - va0);
    if(n > len)
      n = len;
    memmove(dst, (void *)(pa0 + (srcva - va0)), n);

    len -= n;
    dst += n;
    srcva = va0 + PGSIZE;
  }
  return 0;
}

// Copy a null-terminated string from user to kernel.
// Copy bytes to dst from virtual address srcva in a given page table,
// until a '\0', or max.
// Return 0 on success, -1 on error.
int
copyinstr(pagetable_t pagetable, char *dst, uint64 srcva, uint64 max)
{
  uint64 n, va0, pa0;
  int got_null = 0;

  while(got_null == 0 && max > 0){
    va0 = PGROUNDDOWN(srcva);
    pa0 = walkaddr(pagetable, va0);
    if(pa0 == 0)
      return -1;
    n = PGSIZE - (srcva - va0);
    if(n > max)
      n = max;

    char *p = (char *) (pa0 + (srcva - va0));
    while(n > 0){
      if(*p == '\0'){
        *dst = '\0';
        got_null = 1;
        break;
      } else {
        *dst = *p;
      }
      --n;
      --max;
      p++;
      dst++;
    }

    srcva = va0 + PGSIZE;
  }
  if(got_null){
    return 0;
  } else {
    return -1;
  }
}


#ifdef LAB_PGTBL

static uint64
sign_extend_sv39(uint64 va39)
{
  // bit 38 is the top bit of Sv39 VA; sign-extend if set
  const uint64 topbit = 1ULL << 38;
  if (va39 & topbit) {
    return va39 | (~((1ULL << 39) - 1));
  }
  return va39;
}

static void
vmprint_walk(pagetable_t pt, int level, uint64 vabase)
{
  for (int i = 0; i < (PXMASK + 1); i++) {
    pte_t pte = pt[i];
    if ((pte & PTE_V) == 0)
      continue; // skip invalid

    // compute the 39-bit VA base for this entry and sign-extend for printing
    uint64 va39 = vabase + ((uint64)i << PXSHIFT(level));
    uint64 va_print = sign_extend_sv39(va39);
    uint64 pa = PTE2PA(pte);

    // indent: level 2 -> 1 " ..", level 1 -> 2, level 0 -> 3
    int indent = 3 - level;
    for (int d = 0; d < indent; d++)
      printf(" ..");

    // print using the riscv.h macros; cast integer values to (void*) for %%p
    printf("%p: pte %p pa %p\n", (void*)va_print, (void*)pte, (void*)pa);

    // if this PTE points to a lower-level page table, recurse
    if (!PTE_LEAF(pte)) {
      pagetable_t child = (pagetable_t)pa;
      vmprint_walk(child, level-1, va39);
    }
  }
}

void
vmprint(pagetable_t pagetable) {
  printf("page table %p\n", pagetable);
  vmprint_walk(pagetable, 2 /* top level = L2 */, 0);
}
#endif



#ifdef LAB_PGTBL
pte_t*
pgpte(pagetable_t pagetable, uint64 va) {
  return walk(pagetable, va, 0);
}
#endif
