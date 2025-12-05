

os_lab3

### Speed up system calls

按照老师的步骤整理进行操作：

1 在 kernel/proc.c 文件里的 alloc_proc()函数里，加入对 USYSCALL 页面的创建过程，并在之后对 usyscall结构体的 pid 成员变量进行赋值。

```c
  // Allocate a USYSCALL page.--完全仿照 TRAPFRAME 页面的构建方法
  if((p->usyscall = (struct usyscall *)kalloc()) == 0){
    freeproc(p);
    release(&p->lock);
    return 0;
  }
  // Initialize shared struct with current pid; zero other bytes just in case.
  memset(p->usyscall, 0, PGSIZE);
  p->usyscall->pid = p->pid;
```

同时在 kernel/proc.h 文件也加入声明，比如：`struct usyscall *usyscall;`

2 在 kernel/proc.c 文件里的 procpagetable()里，加入对 USYSCALL 页面的映射过程并赋予适当的权限（仿照 trapframe 和 TRAMPOLINE 的映射方法）

```c
// map the shared USYSCALL page (read-only for user)
  if(mappages(pagetable, USYSCALL, PGSIZE,
              (uint64)(p->usyscall), PTE_R | PTE_U) < 0){
    // rollback previously mapped special pages
    uvmunmap(pagetable, TRAPFRAME, 1, 0);
    uvmunmap(pagetable, TRAMPOLINE, 1, 0);
    uvmfree(pagetable, 0);
    return 0;
  }
```

要点：USYSCALL 必须使用 PTE_R|PTE_U 权限；若映射失败，应回滚之前的 TRAPFRAME/TRAMPOLINE 映射，避免泄漏。

3 在进程退出或者分配内存失败的情况下，记得释放 USYSCALL 和相关的页面，防止内存泄漏（例如在 freeproc()函数里添加相关的内存撤销/回收语句）

```c
//freeproc()--直接仿照 TRAPFRAME
if(p->usyscall)
    kfree((void*)p->usyscall);
  p->usyscall = 0;

//通过查找，proc_freepagetable()也需要修改
void
proc_freepagetable(pagetable_t pagetable, uint64 sz)
{
  uvmunmap(pagetable, TRAMPOLINE, 1, 0);
  uvmunmap(pagetable, TRAPFRAME, 1, 0);
  // ------update------
  uvmunmap(pagetable, USYSCALL, 1, 0);
  // ------------------
  uvmfree(pagetable, sz);
}
```

为了避免对其它实验造成影响，我对上面的代码都使用了编译条件：

```c
#ifdef LAB_PGTBL
#endif
```

4 测试

```
$ pgtbltest
print_pgtbl starting
va 0x0 pte 0x21FC7C5B pa 0x87F1F000 perm 0x5B
va 0x1000 pte 0x21FC7017 pa 0x87F1C000 perm 0x17
va 0x2000 pte 0x21FC6C07 pa 0x87F1B000 perm 0x7
va 0x3000 pte 0x21FC68D7 pa 0x87F1A000 perm 0xD7
va 0x4000 pte 0x0 pa 0x0 perm 0x0
va 0x5000 pte 0x0 pa 0x0 perm 0x0
va 0x6000 pte 0x0 pa 0x0 perm 0x0
va 0x7000 pte 0x0 pa 0x0 perm 0x0
va 0x8000 pte 0x0 pa 0x0 perm 0x0
va 0x9000 pte 0x0 pa 0x0 perm 0x0
va 0xFFFF6000 pte 0x0 pa 0x0 perm 0x0
va 0xFFFF7000 pte 0x0 pa 0x0 perm 0x0
va 0xFFFF8000 pte 0x0 pa 0x0 perm 0x0
va 0xFFFF9000 pte 0x0 pa 0x0 perm 0x0
va 0xFFFFA000 pte 0x0 pa 0x0 perm 0x0
va 0xFFFFB000 pte 0x0 pa 0x0 perm 0x0
va 0xFFFFC000 pte 0x0 pa 0x0 perm 0x0
va 0xFFFFD000 pte 0x21FD4C13 pa 0x87F53000 perm 0x13
va 0xFFFFE000 pte 0x21FD00C7 pa 0x87F40000 perm 0xC7
va 0xFFFFF000 pte 0x2000184B pa 0x80006000 perm 0x4B
print_pgtbl: OK
ugetpid_test starting
ugetpid_test: OK
print_kpgtbl starting
print_kpgtbl: OK
superpg_test starting
pgtbltest: superpg_test failed: pte different, pid=3

```

### Print a page table

这里只需要修改一个文件，kernel/vm.c

看看freework可以提供什么帮助：

freewalk 提供了遍历 Sv39 多级页表的骨架：按 512 项逐条扫描、用 PTE_V 跳过无效项、通过 (PTE_R|PTE_W|PTE_X) 判别叶子与非叶子、用 PTE2PA 得到下级页表并递归；那么在 vmprint 中只需复用这个遍历/判别逻辑，并且把“释放”替换为“打印”并对虚拟地址做 Sv39 符号扩展即可。

在vm.c可以看到关于Sv39的地址模式：
```c
// The risc-v Sv39 scheme has three levels of page-table
// pages. A page-table page contains 512 64-bit PTEs.
// A 64-bit virtual address is split into five fields:
//   39..63 -- must be zero.
//   30..38 -- 9 bits of level-2 index.
//   21..29 -- 9 bits of level-1 index.
//   12..20 -- 9 bits of level-0 index.
//    0..11 -- 12 bits of byte offset within the page.
```

那么可以据此写下符号扩展的函数，vmprint 通过级别索引计算出的 va39 只包含 39 位，需要符号扩展才能正确显示/比较虚拟地址（特别是映射到高虚拟地址空间的条目，如用户高端或内核 trampoline/TRAPFRAME）。

```c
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
```

参照freewalk, 写一个vmprint_walk，另外用上riscv.h末尾的一些宏定义，最终代码如下：
```c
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
```

`vmprint_walk` 从当前页表页按索引遍历所有 PTE（使用 PXMASK+1 作为项数），对每项先检查 PTE_V，跳过无效项；对有效项计算该项覆盖的虚拟地址基（va39 = vabase + ((uint64)i << PXSHIFT(level))），再经 sign_extend_sv39 做 Sv39 符号扩展得到打印用 VA，并用 PTE2PA 取物理地址；按层级打印缩进（L2→1 次“ ..”，L1→2 次，L0→3 次），输出一行“va、pte、pa”（用 %p 并强转为 void*）；若该 PTE 非叶子（!PTE_LEAF(pte)），说明指向下级页表，则将其当作子页表递归调用 vmprint_walk(child, level-1, va39)，否则为叶子仅打印不下探；整个流程由 vmprint 以 level=2、vabase=0 发起，不修改/释放任何页表内存，仅做结构化打印。

最后再撰写vmprint函数：

```c
void
vmprint(pagetable_t pagetable) {
  printf("page table %p\n", pagetable);
  vmprint_walk(pagetable, 2 /* top level = L2 */, 0);
}
```

测试如下：

```
print_kpgtbl starting
page table 0x0000000087f22000
 ..0x0000000000000000: pte 0x0000000021fc7801 pa 0x0000000087f1e000
 .. ..0x0000000000000000: pte 0x0000000021fc7401 pa 0x0000000087f1d000
 .. .. ..0x0000000000000000: pte 0x0000000021fc7c5b pa 0x0000000087f1f000
 .. .. ..0x0000000000001000: pte 0x0000000021fc70d7 pa 0x0000000087f1c000
 .. .. ..0x0000000000002000: pte 0x0000000021fc6c07 pa 0x0000000087f1b000
 .. .. ..0x0000000000003000: pte 0x0000000021fc68d7 pa 0x0000000087f1a000
 ..0x0000003fc0000000: pte 0x0000000021fc8401 pa 0x0000000087f21000
 .. ..0x0000003fffe00000: pte 0x0000000021fc8001 pa 0x0000000087f20000
 .. .. ..0x0000003fffffd000: pte 0x0000000021fd4c13 pa 0x0000000087f53000
 .. .. ..0x0000003fffffe000: pte 0x0000000021fd00c7 pa 0x0000000087f40000
 .. .. ..0x0000003ffffff000: pte 0x000000002000184b pa 0x0000000080006000
print_kpgtbl: OK

```

### Use superpages

#### 第一步

首先修改kalloc.c，保留一部分内存用于 2MB 页分配

```c
#ifdef LAB_PGTBL
// Reserve a handful of 2MB-aligned regions for future superpage allocation.
// In this step we only carve them out so that 4KB allocator won't use them.
#define NSUPER_RESERVE 8
static void *super_resv[NSUPER_RESERVE];
static int super_nresv = 0;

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
```

说明（逻辑与流程）：

- 预留池结构：定义最多 NSUPER_RESERVE 个 2MB 对齐的保留段（super_resv[]），并用 super_nresv 记录实际数量。
- in_super_reserved(p)：线性扫描已保留的 2MB 窗口，判断 4KB 页 p 是否落入某个 [base, base+2MB) 区间，命中则返回 1。
- reserve_superpages(pa_start, pa_end)：
  - 将起始地址上取整到下一个 2MB 边界（SUPERPGROUNDUP）。
  - 循环选择 2MB 对齐块：把当前 2MB 基址写入 super_resv[]，计数+1。
  - 指针前移 2MB，直到越过 pa_end 或达到 NSUPER_RESERVE 上限。
- 结果：这里只“登记”对齐好的 2MB 窗口，不移动或填充物理内存；后续通过 freerange() 跳过这些窗口，保证它们不会被 4KB 分配器占用。

```c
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
```

说明（逻辑与流程）：

- freerange() 将 [pa_start, pa_end) 按 4KB 步长遍历，并把每一页交给 kmem 的 4KB freelist。
- 在 LAB_PGTBL 下，先通过 in_super_reserved(p) 检查该页是否落入之前登记的 2MB 保留窗口：
  - 命中则 continue 跳过，保持该 2MB 连续块的完整性；
  - 未命中则调用 kfree(p) 加入 4KB 空闲链表。
- 复杂度与开销：仅多一次 O(NSUPER_RESERVE) 的线性检查，且 NSUPER_RESERVE 很小（常数级），开销可以忽略。
- 效果：非预留页由 4KB 分配器管理，已预留的 2MB 窗口保持“未使用”状态，供后续超页分配器接管。

接着在 kalloc.c 中添加 superalloc()和superfree()函数，对应于分配一个 2MB 页和释放一个 2MB 页

```c
// superpage free list (2MB chunks)
struct srun { struct srun *next; };
static struct {
  struct spinlock lock;
  struct srun *freelist;
} smem;
```

说明：为 2MB 超页单独维护一条 free list（smem.freelist），与 4KB kmem.freelist 互不干扰。srun 充当 2MB 块的链表头，配套一把独立自旋锁 smem.lock 保障并发安全。

- 流程：
  - 使用 srun 作为“节点头”来串联每个 2MB 物理块。
  - smem 结构体中包含一把专用锁和表头指针，形成超页分配器的全局状态。
  - 后续会在 kinit 阶段把前面预留的 super_resv[] 转化为这条 smem.freelist。

```c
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
```

说明（逻辑与流程）：

- 初始化 smem.lock：为 2MB 超页分配器建立独立的并发保护。
- reserve_superpages()：复用“第一步”中的保留逻辑，拿到一组 2MB 对齐的物理块基址数组 super_resv[]。
- 构建 smem.freelist：
  - 加锁 smem.lock；
  - 遍历 super_resv[]，把每个 2MB 基址强转为 srun 节点，采用头插法挂到 smem.freelist；
  - 解锁 smem.lock。
- 最后再执行 freerange()：4KB 分配器回收剩余物理页；由于 freerange 内部会跳过保留窗口，上述 2MB 块不会被 4KB 分配器吞掉。

接下来实现superalloc()和superfree()函数

```c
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
```

说明（逻辑与流程）：

- superalloc()：
  - 加锁 smem.lock，弹出 freelist 表头节点 r（若为空则返回 0 表示耗尽）。
  - 解锁后，对整块 2MB 用字节 0x5 填充，便于调试时识别未初始化/残留数据。
  - 返回该 2MB 物理块的起始地址（对齐且物理连续）。
- superfree(pa)：
  - 健全性检查：必须 2MB 对齐，且位于内核映像末端 end 之后、物理上限 PHYSTOP 之内；否则 panic。
  - 用字节 0x1 填充整块，帮助暴露悬垂引用。
  - 将该块作为 srun 节点头插回 smem.freelist（加锁/解锁保护）。
- 并发与安全：所有对 smem.freelist 的修改都在 smem.lock 保护之下；配合 freerange 中的“预留跳过”，不会与 4KB 分配器产生资源竞争。

最后记得在defs.h添加定义：

```c
#ifdef LAB_PGTBL
void*           superalloc(void);
void            superfree(void *);
#endif
```

说明（逻辑与流程）：

- 对外暴露 superalloc/superfree 的函数原型，便于 vm.c 等模块按需调用超页分配/释放接口。
- 使用 LAB_PGTBL 条件编译包裹，避免未做本实验的构建场景下出现未定义符号或无用声明。
- 两个接口仅在内核内部使用：参数/返回值都是物理地址（对齐到 2MB）。

#### 第二步

阅读 user/pgtbltest.c 中的 superpgtest 函数，观察测试代码是怎么使用sbrk 的

发现是用 sbrk(N) 扩大地址空间（N=8MB），拿到扩展前的 end。

#### 第三步

从 kernel/sysproc.c 中的 syssbrk 函数开始，跟随调用路径，一路探索内核如何为 sbrk 系统调用分配所需内存。

用户执行 sbrk(n) 触发陷入，系统在 `sys_sbrk` 中用 `argint(0,&n)` 从当前进程的 trapframe 读取第0个参数 n，取 `myproc()->sz` 作为返回的旧堆顶，然后调用 `growproc(n)` 实际调整内存；growproc 若 n>0，则调用 `uvmalloc(p->pagetable, sz, sz+n, PTE_W)`：按页对齐后循环为每个 4KB 段用 `kalloc()` 分配物理页、再通过 `mappages()`（内部用 `walk()` 建/找各级页表项）建立用户页表映射；若 n<0 则调用 `uvmdealloc()`，它计算需要收缩的页数并交给 `uvmunmap()` 逐页清 PTE、在需要时 `kfree()` 物理页；最后 `growproc` 更新 `p->sz` 并返回 0，`sys_sbrk` 返回旧的 sz 给用户态。

#### 第四步

修改 uvmalloc 函数，使其使用 2MB 页面提升进程内存大小，且不影响原来的 4KB 内存分配。

代码如下：
```c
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
```

```c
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
```

说明：uvmalloc() 被改造成“三段式”：

- 头段 head：[oldsz, mid_start) 用 4KB 分配（处理对齐前的小尾巴）。

- 中段 middle：[mid_start, mid_end) 优先尝试按 2MB 粒度 superalloc()+mappages_super()；若 superalloc 失败则回退为 4KB 分配。

- 尾段 tail：[mid_end, newsz) 继续用 4KB 分配（处理末尾不足 2MB 的部分）。

这样既不改变原有 4KB 语义，又能在对齐良好的大区间里用 2MB 超页减少页表项数量、提升 TLB 命中率。整个过程中出错会调用 uvmdealloc 回滚，保持一致性。

#### 第五步

修改 uvmcopy()函数和 uvmunmap()函数

```c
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
	...
```

说明：uvmunmap() 不再简单地固定步长为 PGSIZE，而是“逐级下行”定位叶子层级：

- 若在 L1 发现叶子，则表明这是一个 2MB 映射，步长设为 SUPERPGSIZE，且在 do_free 时调用 superfree() 归还物理 2MB。

- 否则降到 L0，按 4KB 路径处理并调用 kfree()。

同时为避免早期引导期或特殊映射导致的“误判非叶子”，添加了 level==0 时的再次取 L0 项逻辑，修复了“uvmunmap: not a leaf”的潜在 panic。

```c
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
	...
```

说明：walkaddr() 为 copyin/copyout/copyinstr 提供 VA→PA 的页内偏移转换。改动后先逐级查找叶子所在层级，再用对应的页内掩码累加偏移：L1 叶子加 (va & (SUPERPGSIZE-1))，L0 叶子加 (va & (PGSIZE-1))，从而在超页下也能返回正确的物理地址。

```c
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
	...
```

说明：uvmcopy() 复制父进程页表到子进程时，按 VA 从 0 到 sz 递进，但每一步的增量取决于父页映射粒度：

- 若父页在 L1 是叶子（2MB），则 superalloc() 出一块 2MB，memmove() 整块复制，再用 mappages_super() 建立子进程对应的 L1 叶子，步进 SUPERPGSIZE；

- 否则按 4KB 逻辑，用 kalloc()+mappages()，步进 PGSIZE；

错误处理用 uvmunmap 回滚（它已支持混合大小），确保子进程不留半成品映射。

**测试结果：**
![image-20251106145234908](/home/szj/.config/Typora/typora-user-images/image-20251106145234908.png)

### 实验心得

第一部分把 getpid 放到一个只读的 USYSCALL 共享页里，这个点最容易忽略的是权限和生命周期，页面要 PTE_R|PTE_U，释放时要和 TRAPFRAME、TRAMPOLINE 一起清理，否则很容易留下漏网之鱼。第二部分写 vmprint，过程里踩了两个小坑：一个是 %p 需要把整数强转成 (void*) 才不报警，另一个是 Sv39 的符号扩展，不扩的话高地址打印完全对不上。同时把 PXSHIFT/PXMASK/PTE_LEAF 这些宏用起来，整体就很顺了。最后是 superpages，难点在“既不破坏 4KB 行为，又能吃到 2MB 的好处”。我把 uvmalloc 拆成“头/中/尾”三段：对齐前后用 4KB，中间的整块优先用 superalloc+mappages_super。fork 的时候在 uvmcopy 里按映射粒度复制：2MB 的整块搬；退出/收缩用 uvmunmap 逐级下行找叶子，L1 就按 2MB 释放，L0 就 4KB 释放；walkaddr 也要按叶子层级加上正确的页内偏移。中间遇到一次“uvmunmap: not a leaf”的 panic，最后发现是没在 level==0 时再拿 L0 项，补上就稳定了。

关于 ai 的使用，前两个小实验（加速系统调用、打印页表）更多是它帮我读代码、梳理概念、顺手处理一些小坑。因为源代码有参照，所以我都是先自己尝试编写，报错了再让 ai 修改。而第三个小实验基本是“人肉把关 + 大模型助跑”的配合方式，虽然实验文档给予了思路，但是也只能编写有限的代码，因此具体实现都交给了 ai，我自己再根据 ai 给的代码不断询问从而进行理解。















