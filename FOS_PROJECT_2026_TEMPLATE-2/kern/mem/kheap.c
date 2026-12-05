#include "kheap.h"
#include <inc/memlayout.h>
#include <inc/dynamic_allocator.h>
#include <kern/conc/sleeplock.h>
#include <kern/proc/user_environment.h>
#include <kern/mem/memory_manager.h>
#include "../conc/kspinlock.h"
#include "../conc/ksemaphore.h"
#include <kern/cpu/cpu.h>

// page table bit that marks a kernel heap page as a buddy system page
// must be one of the AVAILABLE bits (0xE00) so the hardware ignores it
// if inc/mmu.h already defines it (or this bit is used for something else) remove/change this
#ifndef BUDDY_SYS_FLAG
#define BUDDY_SYS_FLAG 0x800
#endif

// one free area (a run of free pages) in the page allocator
// start = virtual address of the first page, pages = number of pages
struct Area {
    uint32 start;
    uint32 pages;
    LIST_ENTRY(Area) prev_next_info;
};
LIST_HEAD(FreeAreaList, Area);
LIST_HEAD(UsedAreaList, Area) ;
struct FreeAreaList free_areas;      // free areas below the break, sorted by address
uint32 allocSize[NUM_OF_KHEAP_PAGES];
#define MAX_PHYS_FRAMES (256U * 1024U * 1024U / PAGE_SIZE)
uint32 frameToVA[MAX_PHYS_FRAMES];
//uint32 frameToVA[NUM_OF_KHEAP_PAGES];

// pool of nodes for the free areas (can't use kmalloc to make them)
#define MAX_FREE_AREAS 2048
struct Area nodePool[MAX_FREE_AREAS];
struct FreeAreaList unusedNodes;
int pageAllocReady = 0;

// lock for the whole kernel heap (free list, break, allocSize, frameToVA, buddy lists)
// it is a global so it starts as 0 (= free), kheap_init is given so I can't init it there
// kmalloc can call itself on the same CPU (map_frame -> create_page_table -> kmalloc, or
// kfree -> free_block -> delete_buddy_space) and a normal spinlock would deadlock,
// so I count how many times the owner CPU took it
struct kspinlock kheapLock;
int kheapLockOwner = -1;   // cpu that holds the lock
int kheapLockDepth = 0;    // how many times the owner took it

static void kheap_lock()
{
	pushcli();                      // mycpu()/cpunum() need interrupts disabled
	int me = cpunum();
	if (kheapLockOwner == me)
	{
		kheapLockDepth++;           // I already hold it (nested call)
	}
	else
	{
		acquire_kspinlock(&kheapLock);
		kheapLockOwner = me;
		kheapLockDepth = 1;
	}
	popcli();
}

static void kheap_unlock()
{
	pushcli();
	kheapLockDepth--;
	if (kheapLockDepth == 0)
	{
		kheapLockOwner = -1;
		release_kspinlock(&kheapLock);
	}
	popcli();
}

/************************************************************************************/
//==================================================================================//
//============================== MY HELPERS ========================================//
//==================================================================================//

static void init_page_alloc()
{
	if (pageAllocReady) return;
	LIST_INIT(&free_areas);
	LIST_INIT(&unusedNodes);
	for (int i = 0; i < MAX_FREE_AREAS; i++)
	{
		LIST_INSERT_TAIL(&unusedNodes, &nodePool[i]);
	}
	pageAllocReady = 1;
}

static struct Area* get_node()
{
	struct Area* node = LIST_FIRST(&unusedNodes);
	if (node != NULL)
		LIST_REMOVE(&unusedNodes, node);
	return node;
}

static void put_node(struct Area* node)
{
	LIST_INSERT_HEAD(&unusedNodes, node);
}

// remember which va the frame is mapped to (used by kheap_virtual_address)
static void set_frame_va(struct FrameInfo* frame, uint32 va)
{
	uint32 num = to_frame_number(frame);
	if (num < number_of_frames && num < MAX_PHYS_FRAMES)
		frameToVA[num] = va;
}

// CUSTOM FIT: exact fit -> worst fit (below the break) -> move the break up
// returns the va of the n pages, or 0 if there is no space
static uint32 find_pages(uint32 n)
{
	init_page_alloc();

	struct Area *it;
	struct Area *chosen = NULL;

	LIST_FOREACH(it, &free_areas, Area)
	{
		if (it->pages == n)
		{
			chosen = it;   // exact fit, stop
			break;
		}
		if (it->pages > n)
		{
			if (chosen == NULL || it->pages > chosen->pages)
				chosen = it;   // biggest so far (worst fit)
		}
	}

	if (chosen != NULL)
	{
		uint32 va = chosen->start;
		if (chosen->pages == n)
		{
			LIST_REMOVE(&free_areas, chosen);
			put_node(chosen);
		}
		else
		{
			// take the pages from the beginning of the area
			chosen->start += n * PAGE_SIZE;
			chosen->pages -= n;
		}
		return va;
	}

	// nothing below the break, try to move the break up
	uint32 pagesLeft = (KERNEL_HEAP_MAX - kheapPageAllocBreak) / PAGE_SIZE;
	if (n > pagesLeft)
		return 0;

	uint32 va = kheapPageAllocBreak;
	kheapPageAllocBreak = va + n * PAGE_SIZE;
	return va;
}

// give n pages starting at va back to the page allocator
// merges with the neighbours and moves the break down if it was the last area
static void release_pages(uint32 va, uint32 n)
{
	init_page_alloc();

	struct Area *it;
	struct Area *prev = NULL;
	struct Area *next = NULL;
	LIST_FOREACH(it, &free_areas, Area)
	{
		if (it->start > va)
		{
			next = it;
			break;
		}
		prev = it;
	}

	struct Area *cur;
	if (prev != NULL && prev->start + prev->pages * PAGE_SIZE == va)
	{
		// merge with the area behind
		prev->pages += n;
		cur = prev;
	}
	else
	{
		cur = get_node();
		if (cur == NULL)
			return;   // no more nodes, these pages are lost (should not happen normally)
		cur->start = va;
		cur->pages = n;
		if (prev == NULL)
			LIST_INSERT_HEAD(&free_areas, cur);
		else
			LIST_INSERT_AFTER(&free_areas, prev, cur);
	}

	// merge with the area in front
	if (next != NULL && cur->start + cur->pages * PAGE_SIZE == next->start)
	{
		cur->pages += next->pages;
		LIST_REMOVE(&free_areas, next);
		put_node(next);
	}

	// if this area touches the break, move the break down
	if (cur->start + cur->pages * PAGE_SIZE == kheapPageAllocBreak)
	{
		kheapPageAllocBreak = cur->start;
		LIST_REMOVE(&free_areas, cur);
		put_node(cur);
	}
}

// small allocation using the buddy system
// alloc_block() never asks for new space by itself, so if it fails
// I create a new buddy page, cut it into 2 blocks of the biggest level
// (page = 4KB, biggest block = 2KB) and try again
static void* alloc_small(uint32 size)
{
	void* ret = alloc_block(size);
	if (ret != NULL)
		return ret;

	void* page = create_buddy_space();
	if (page == NULL)
		return NULL;

	// buddy pages are in the kernel heap too, so remember their frame
	uint32 *page_table = NULL;
	struct FrameInfo *frame = get_frame_info(ptr_page_directory, (uint32)page, &page_table);
	if (frame != NULL)
		set_frame_va(frame, (uint32)page);

	for (int i = 0; i < PAGE_SIZE / DYN_ALLOC_MAX_BLOCK_SIZE; i++)
	{
		struct BlockMetaData *block = (struct BlockMetaData *)((char *)page + i * DYN_ALLOC_MAX_BLOCK_SIZE);
		block->level = BUDDY_UPPER_LEVEL;
		block->is_free = 1;
		LIST_INSERT_HEAD(&freeBlockLists[BUDDY_UPPER_LEVEL], block);
	}

	return alloc_block(size);
}

/************************************************************************************/
//==================================================================================//
//============================== GIVEN FUNCTIONS ===================================//
//==================================================================================//
//TODO: [PROJECT'26.GM#2] KERNEL HEAP - [0] GIVEN FUNCTIONS
//==============================================
// [1] INITIALIZE KERNEL HEAP:
//==============================================
void kheap_init()
{
	//==================================================================================
	//DON'T CHANGE THESE LINES==========================================================
	//==================================================================================
	{
		buddy_init();
		set_kheap_strategy(KHP_PLACE_CUSTOMFIT);
		kheapPageAllocStart = KERNEL_HEAP_START;
		kheapPageAllocBreak = KERNEL_HEAP_START;
	}
	//==================================================================================
	//==================================================================================
}
/************************************************************************************/

//==================================================================================//
//============================ REQUIRED FUNCTIONS ==================================//
//==================================================================================//
/**************************************************/
/* BLOCK ALLOCATOR */
/**************************************************/
// NOT MINE (written by someone else) - only the "/*" before "void buddy_page" was
// added because the "*/" below it had no start and the file would not compile
void* create_buddy_space()
{
	//TODO: [PROJECT'26.GM#2] KERNEL HEAP - [4] create_buddy_space
	//Your code is here
	/*void buddy_page = kmalloc(PAGE_SIZE);
	if (buddy_page == NULL)
		return NULL;*/

	uint32 buddy_page = kheapPageAllocBreak; //pointer to the next free page in kernel heap

	if (buddy_page > KERNEL_HEAP_MAX - PAGE_SIZE) // check if the page is beyond the kernel heap limit
		return NULL;

	int status = alloc_page(ptr_page_directory, buddy_page, PERM_WRITEABLE, 1);
	if (status != 0)
		return NULL;

	uint32 *page_table = NULL;
	if (get_page_table(ptr_page_directory, buddy_page, &page_table) == TABLE_NOT_EXIST) {
		unmap_frame(ptr_page_directory, buddy_page);
		return NULL;
	}

	page_table[PTX(buddy_page)] |= BUDDY_SYS_FLAG;

	struct FrameInfo *buddy_frame =
		get_frame_info(ptr_page_directory, buddy_page, &page_table);

	if (buddy_frame == NULL) {
		page_table[PTX(buddy_page)] &= ~BUDDY_SYS_FLAG;
		unmap_frame(ptr_page_directory, buddy_page);
		return NULL;
	}

	set_frame_va(buddy_frame, buddy_page);

	kheapPageAllocBreak = kheapPageAllocBreak + PAGE_SIZE; //update the break pointer to the next free page

	//kheapPageAllocBreak += PAGE_SIZE;
	return (void *)buddy_page;

	//Comment the following line
	// panic("create_buddy_space() not implemented");
}
void  delete_buddy_space(void *va)
{
	//TODO: [PROJECT'26.GM#2] KERNEL HEAP - [5] delete_buddy_space
	//Your code is here
	uint32 page_va = ROUNDDOWN((uint32)va,PAGE_SIZE);
	uint32 *page_table = NULL;
	struct FrameInfo *ptr_frame = get_frame_info(ptr_page_directory,page_va,&page_table);
	if(ptr_frame != NULL){
	page_table[PTX(page_va)] &= ~BUDDY_SYS_FLAG;
	unmap_frame(ptr_page_directory,page_va);
	if (page_va + PAGE_SIZE == kheapPageAllocBreak)
		kheapPageAllocBreak -= PAGE_SIZE;
	}
	//Comment the following line
	// panic("delete_buddy_space() not implemented");
}

/**************************************************/
/* PAGE ALLOCATOR */
/**************************************************/
static void* kmalloc_nolock(unsigned int size)
{
	//TODO: [PROJECT'26.GM#2] KERNEL HEAP - [6] kmalloc
	if (size == 0)
		return NULL;

	// small size -> block allocator (buddy system)
	// (alloc_block adds the meta data size, so it must still fit in the biggest block)
	if (size + META_DATA_SIZE <= DYN_ALLOC_MAX_BLOCK_SIZE)
		return alloc_small(size);

	// big size -> page allocator
	if (size > KERNEL_HEAP_MAX - KERNEL_HEAP_START)
		return NULL;

	uint32 numOfPages = size / PAGE_SIZE;
	if (size % PAGE_SIZE != 0)
		numOfPages++;

	uint32 va = find_pages(numOfPages);
	if (va == 0)
		return NULL;

	// the kernel heap is not lazy, so allocate and map all the frames now
	for (uint32 i = 0; i < numOfPages; i++)
	{
		struct FrameInfo *frame_info = NULL;
		int ret = allocate_frame(&frame_info);
		if (ret == 0)
		{
			ret = map_frame(ptr_page_directory, frame_info, va + i * PAGE_SIZE, PERM_WRITEABLE | PERM_PRESENT);
			if (ret != 0)
				free_frame(frame_info);   // allocated but could not be mapped
		}

		if (ret != 0)
		{
			// undo the pages already mapped
			for (uint32 j = 0; j < i; j++)
			{
				uint32 *page_table = NULL;
				struct FrameInfo *f = get_frame_info(ptr_page_directory, va + j * PAGE_SIZE, &page_table);
				if (f != NULL)
					set_frame_va(f, 0);
				unmap_frame(ptr_page_directory, va + j * PAGE_SIZE);
			}
			release_pages(va, numOfPages);
			return NULL;
		}

		set_frame_va(frame_info, va + i * PAGE_SIZE);
	}

	// remember how many pages this allocation has (needed by kfree)
	allocSize[(va - KERNEL_HEAP_START) / PAGE_SIZE] = numOfPages;
	return (void*) va;

	/*EFFICIENT IMPLEMENTATION ~O(#FREE BLOCKS + #ALLOCATED PAGES) IS REQUIRED */
}


void* kmalloc(unsigned int size)
{
	kheap_lock();
	void* ret = kmalloc_nolock(size);
	kheap_unlock();
	return ret;
}

static void kfree_nolock(void* virtual_address)
{
	//TODO: [PROJECT'26.GM#2] KERNEL HEAP - [7] kfree
	uint32 va = (uint32) virtual_address;

	if (virtual_address == NULL)
		return;

	// must be inside the used part of the kernel heap
	if (va < KERNEL_HEAP_START || va >= kheapPageAllocBreak)
		panic("kfree(): invalid address, not inside the kernel heap");

	// is it a buddy page? (create_buddy_space marks its pages with BUDDY_SYS_FLAG)
	uint32 *page_table = NULL;
	struct FrameInfo *frame = get_frame_info(ptr_page_directory, va, &page_table);
	if (frame == NULL)
		panic("kfree(): invalid address, page is not mapped");

	if (page_table[PTX(va)] & BUDDY_SYS_FLAG)
	{
		free_block(virtual_address);
		return;
	}

	// page allocator: must be the start of an allocation
	uint32 idx = (va - KERNEL_HEAP_START) / PAGE_SIZE;
	uint32 numOfPages = allocSize[idx];
	if (va % PAGE_SIZE != 0 || numOfPages == 0)
		panic("kfree(): invalid address, not the start of an allocation");

	allocSize[idx] = 0;

	// unmap all the pages (unmap_frame frees the frame)
	for (uint32 i = 0; i < numOfPages; i++)
	{
		uint32 pageVA = va + i * PAGE_SIZE;
		struct FrameInfo *f = get_frame_info(ptr_page_directory, pageVA, &page_table);
		if (f != NULL)
			set_frame_va(f, 0);
		unmap_frame(ptr_page_directory, pageVA);
	}

	// give the pages back to the page allocator (merge + move the break if needed)
	release_pages(va, numOfPages);

	/*EFFICIENT IMPLEMENTATION ~O(#FREE BLOCKS + #FREED PAGES) IS REQUIRED */
}

void kfree(void* virtual_address)
{
	kheap_lock();
	kfree_nolock(virtual_address);
	kheap_unlock();
}

unsigned int kheap_physical_address(unsigned int virtual_address)
{
	//TODO: [PROJECT'26.GM#2] KERNEL HEAP - [8] kheap_physical_address
	//Your code is here
	uint32 *page_table=NULL;
	struct FrameInfo *frame = get_frame_info(ptr_page_directory , virtual_address ,&page_table); 
	if(frame == NULL)
		return 0;
	uint32 offset = virtual_address & (PAGE_SIZE - 1);
	return to_physical_address(frame) + offset;
	//Comment the following line
	// panic("kheap_physical_address() is not implemented yet...!!");

	/*EFFICIENT IMPLEMENTATION ~O(1) IS REQUIRED */
}

static unsigned int kheap_virtual_address_nolock(unsigned int physical_address)
{
	//TODO: [PROJECT'26.GM#2] KERNEL HEAP - [9] kheap_virtual_address
	uint32 frameNum = physical_address / PAGE_SIZE;
	uint32 offset = physical_address % PAGE_SIZE;

	// frameToVA only has number_of_frames entries
	if (frameNum >= number_of_frames || frameNum >= MAX_PHYS_FRAMES)
		return 0;

	uint32 va = frameToVA[frameNum];
	if (va == 0)
		return 0;

	// the entry can be old (page freed, or frame reused), so check that
	// this va is still mapped to this frame
	uint32 *page_table = NULL;
	struct FrameInfo *frame = get_frame_info(ptr_page_directory, va, &page_table);
	if (frame == NULL || to_frame_number(frame) != frameNum)
		return 0;

	return va + offset;

	/*EFFICIENT IMPLEMENTATION ~O(1) IS REQUIRED */
}

unsigned int kheap_virtual_address(unsigned int physical_address)
{
	kheap_lock();
	unsigned int ret = kheap_virtual_address_nolock(physical_address);
	kheap_unlock();
	return ret;
}

//=================================================================================//
//============================== BONUS FUNCTION ===================================//
//=================================================================================//
// krealloc():

//	Attempts to resize the allocated space at "virtual_address" to "new_size" bytes,
//	possibly moving it in the heap.
//	If successful, returns the new virtual_address, in which case the old virtual_address must no longer be accessed.
//	On failure, returns a null pointer, and the old virtual_address remains valid.

//	A call with virtual_address = null is equivalent to kmalloc().
//	A call with new_size = zero is equivalent to kfree().
void *krealloc(void *virtual_address, uint32 new_size)
{
	//TODO: [PROJECT'26.BONUS#1] KERNEL REALLOC - krealloc
	//Your code is here
	//Comment the following line
	panic("krealloc() is not implemented yet...!!");
}