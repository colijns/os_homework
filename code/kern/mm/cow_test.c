#ifdef LAB5_COW_TEST

#include <error.h>
#include <pmm.h>
#include <stdio.h>
#include <string.h>
#include <vmm.h>

// Used at boot so allocation failures can be checked without exhausting RAM.
static const struct pmm_manager *saved_pmm;
static struct pmm_manager limited_pmm;
static size_t pages_remaining;

static struct Page *limited_alloc_pages(size_t n)
{
    if (n > pages_remaining)
    {
        return NULL;
    }
    pages_remaining -= n;
    return saved_pmm->alloc_pages(n);
}

static void limit_allocations(size_t pages)
{
    saved_pmm = pmm_manager;
    limited_pmm = *saved_pmm;
    limited_pmm.alloc_pages = limited_alloc_pages;
    pages_remaining = pages;
    pmm_manager = &limited_pmm;
}

static void restore_allocator(void)
{
    pmm_manager = saved_pmm;
}

static struct mm_struct *test_mm_create(void)
{
    struct mm_struct *mm = mm_create();
    struct Page *root = alloc_page();
    assert(mm != NULL && root != NULL);
    mm->pgdir = page2kva(root);
    memset(mm->pgdir, 0, PGSIZE);
    return mm;
}

static void test_mm_destroy(struct mm_struct *mm)
{
    exit_mmap(mm);
    free_page(kva2page(mm->pgdir));
    mm_destroy(mm);
}

static int test_dup_mmap(struct mm_struct *to, struct mm_struct *from)
{
    lock_mm(from);
    int ret = dup_mmap(to, from);
    unlock_mm(from);
    return ret;
}

static pte_t leaf_pte(struct mm_struct *mm, uintptr_t addr)
{
    pte_t *pte = get_pte(mm->pgdir, addr, 0);
    assert(pte != NULL && (*pte & PTE_V));
    return *pte;
}

void check_cow(void)
{
    size_t free_before = nr_free_pages();
    const uintptr_t data = UTEXT;
    const uintptr_t sparse = data + PTSIZE;
    const uintptr_t readonly = data - PGSIZE;
    const pte_t write_bits = PTE_W | PTE_COW;
    struct mm_struct *parent = test_mm_create();
    assert(mm_map(parent, data, PTSIZE + PGSIZE, VM_READ | VM_WRITE, NULL) == 0);
    assert(mm_map(parent, readonly, PGSIZE, VM_READ, NULL) == 0);
    struct Page *original = pgdir_alloc_page(parent->pgdir, data, PTE_U | PTE_R | PTE_W);
    assert(original != NULL);
    assert(pgdir_alloc_page(parent->pgdir, sparse, PTE_U | PTE_R | PTE_W) != NULL);
    struct Page *read_page = pgdir_alloc_page(parent->pgdir, readonly, PTE_U | PTE_R);
    assert(read_page != NULL);
    memset(page2kva(original), 0x25, PGSIZE);

    // Two page-table pages allow the first leaf to be installed before failure.
    struct mm_struct *partial = test_mm_create();
    pte_t original_pte = leaf_pte(parent, data);
    limit_allocations(2);
    int ret = test_dup_mmap(partial, parent);
    restore_allocator();
    assert(ret == -E_NO_MEM);
    assert(get_page(partial->pgdir, data, NULL) == original);
    assert(get_page(partial->pgdir, sparse, NULL) == NULL);
    assert(leaf_pte(parent, data) == original_pte && page_ref(original) == 2);
    test_mm_destroy(partial);
    assert(page_ref(original) == 1);

    struct mm_struct *child = test_mm_create();
    assert(test_dup_mmap(child, parent) == 0);
    assert(get_page(child->pgdir, data, NULL) == original && page_ref(original) == 2);
    assert((leaf_pte(parent, data) & write_bits) == PTE_COW);
    assert((leaf_pte(child, data) & write_bits) == PTE_COW);
    assert(get_page(child->pgdir, readonly, NULL) == read_page);
    assert((leaf_pte(child, readonly) & write_bits) == 0);
    assert(do_cow_fault(child, readonly) == -E_INVAL);
    assert(!user_buffer_check(child, data + PGSIZE, sizeof(int), 1));

    struct mm_struct *sibling = test_mm_create();
    assert(test_dup_mmap(sibling, parent) == 0);
    assert(get_page(sibling->pgdir, data, NULL) == original && page_ref(original) == 3);
    assert((leaf_pte(sibling, data) & write_bits) == PTE_COW);
    test_mm_destroy(sibling);
    assert(page_ref(original) == 2);

    pte_t shared_pte = leaf_pte(child, data);
    limit_allocations(0);
    ret = do_cow_fault(child, data + 7);
    restore_allocator();
    assert(ret == -E_NO_MEM && leaf_pte(child, data) == shared_pte);
    assert(page_ref(original) == 2);

    assert(do_cow_fault(child, data + 7) == 0);
    struct Page *private = get_page(child->pgdir, data, NULL);
    assert(private != NULL && private != original && page_ref(original) == 1);
    assert(page_ref(private) == 1 && (leaf_pte(child, data) & write_bits) == PTE_W);
    assert(memcmp(page2kva(private), page2kva(original), PGSIZE) == 0);
    ((uint8_t *)page2kva(private))[7] = 0x73;
    assert(((uint8_t *)page2kva(original))[7] == 0x25);

    limit_allocations(0);
    ret = do_cow_fault(parent, data);
    restore_allocator();
    assert(ret == 0 && get_page(parent->pgdir, data, NULL) == original);
    assert((leaf_pte(parent, data) & write_bits) == PTE_W);

    test_mm_destroy(child);
    test_mm_destroy(parent);
    assert(nr_free_pages() == free_before);
    cprintf("check_cow() succeeded!\n");
}

#endif
