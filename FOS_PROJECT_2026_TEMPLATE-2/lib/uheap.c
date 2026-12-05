#include <inc/lib.h>

/************************************************************************************/
//==================================================================================//
//============================== GIVEN FUNCTIONS ===================================//
//==================================================================================//
//TODO: [PROJECT'26.IM#2] USER HEAP - [0] GIVEN FUNCTION
int __firstTimeFlag = 1;
void uheap_init()
{
	if(__firstTimeFlag)
	{
		buddy_init();
		uheapPlaceStrategy = sys_get_uheap_strategy();
		uheapPageAllocStart = USER_HEAP_START;
		uheapPageAllocBreak = USER_HEAP_START;
		__firstTimeFlag = 0;
	}
}
/************************************************************************************/

//==================================================================================//
//============================ MY HELPERS (PAGE ALLOCATOR) =========================//
//==================================================================================//

// number of pages in the whole user heap
#define UH_PAGES ((USER_HEAP_MAX - USER_HEAP_START) / PAGE_SIZE)

// max number of free areas I can keep track of at the same time
#define MAX_FREE_AREAS 4096

// value stored in pageInfo for a page that belongs to the buddy system
#define BUDDY_PAGE 0xFFFFFFFF

// one free area (a run of free pages) inside the page allocator
// startPage is the page index relative to USER_HEAP_START
struct FreeArea
{
	uint32 startPage;
	uint32 npages;
	LIST_ENTRY(FreeArea) prev_next_info;
};
LIST_HEAD(FreeArea_List, FreeArea);

// pageInfo[i]:
//   0          -> not the first page of an allocation (or free)
//   BUDDY_PAGE -> this page is used by the buddy system
//   n          -> first page of a page-allocator allocation of n pages
uint32 pageInfo[UH_PAGES];

struct FreeArea nodePool[MAX_FREE_AREAS];
struct FreeArea_List unusedNodes;   // nodes that are not used right now
struct FreeArea_List freeAreas;     // free areas below the break, sorted by address
int pageAllocReady = 0;

static void init_page_alloc()
{
	if (pageAllocReady) return;
	LIST_INIT(&unusedNodes);
	LIST_INIT(&freeAreas);
	for (int i = 0; i < MAX_FREE_AREAS; i++)
	{
		LIST_INSERT_TAIL(&unusedNodes, &nodePool[i]);
	}
	pageAllocReady = 1;
}

static struct FreeArea* get_node()
{
	struct FreeArea* node = LIST_FIRST(&unusedNodes);
	if (node != NULL)
		LIST_REMOVE(&unusedNodes, node);
	return node;
}

static void put_node(struct FreeArea* node)
{
	LIST_INSERT_HEAD(&unusedNodes, node);
}

static uint32 page_index(uint32 va)
{
	return (va - USER_HEAP_START) / PAGE_SIZE;
}

// CUSTOM FIT: exact fit -> worst fit (below the break) -> extend the break
// returns the va of the n pages, or 0 if there is no space
static uint32 find_pages(uint32 n)
{
	init_page_alloc();

	struct FreeArea *it;
	struct FreeArea *chosen = NULL;

	LIST_FOREACH(it, &freeAreas, FreeArea)
	{
		if (it->npages == n)
		{
			chosen = it;   // exact fit, stop searching
			break;
		}
		if (it->npages > n)
		{
			if (chosen == NULL || it->npages > chosen->npages)
				chosen = it;   // biggest so far (worst fit)
		}
	}

	if (chosen != NULL)
	{
		uint32 va = USER_HEAP_START + chosen->startPage * PAGE_SIZE;
		if (chosen->npages == n)
		{
			// whole area is used, remove it
			LIST_REMOVE(&freeAreas, chosen);
			put_node(chosen);
		}
		else
		{
			// take the n pages from the beginning of the area
			chosen->startPage += n;
			chosen->npages -= n;
		}
		return va;
	}

	// nothing suitable below the break, try to move the break up
	uint32 pagesLeft = (USER_HEAP_MAX - (uint32)uheapPageAllocBreak) / PAGE_SIZE;
	if (n > pagesLeft)
		return 0;

	uint32 va = (uint32)uheapPageAllocBreak;
	uheapPageAllocBreak = va + n * PAGE_SIZE;
	return va;
}

// give n pages starting at va back to the page allocator
// merges with the neighbours and moves the break down if it was the last area
static void release_pages(uint32 va, uint32 n)
{
	init_page_alloc();

	uint32 start = page_index(va);

	// find the area before and after the freed pages
	struct FreeArea *it;
	struct FreeArea *prev = NULL;
	struct FreeArea *next = NULL;
	LIST_FOREACH(it, &freeAreas, FreeArea)
	{
		if (it->startPage > start)
		{
			next = it;
			break;
		}
		prev = it;
	}

	struct FreeArea *cur;
	if (prev != NULL && prev->startPage + prev->npages == start)
	{
		// merge with previous
		prev->npages += n;
		cur = prev;
	}
	else
	{
		cur = get_node();
		if (cur == NULL)
			return;   // no more nodes, these pages are lost (should not happen normally)
		cur->startPage = start;
		cur->npages = n;
		if (prev == NULL)
			LIST_INSERT_HEAD(&freeAreas, cur);
		else
			LIST_INSERT_AFTER(&freeAreas, prev, cur);
	}

	// merge with next
	if (next != NULL && cur->startPage + cur->npages == next->startPage)
	{
		cur->npages += next->npages;
		LIST_REMOVE(&freeAreas, next);
		put_node(next);
	}

	// if this area touches the break, move the break down
	uint32 endVA = USER_HEAP_START + (cur->startPage + cur->npages) * PAGE_SIZE;
	if (endVA == (uint32)uheapPageAllocBreak)
	{
		uheapPageAllocBreak = USER_HEAP_START + cur->startPage * PAGE_SIZE;
		LIST_REMOVE(&freeAreas, cur);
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

	for (int i = 0; i < PAGE_SIZE / DYN_ALLOC_MAX_BLOCK_SIZE; i++)
	{
		struct BlockMetaData *block = (struct BlockMetaData *)((char *)page + i * DYN_ALLOC_MAX_BLOCK_SIZE);
		block->level = BUDDY_UPPER_LEVEL;
		block->is_free = 1;
		LIST_INSERT_HEAD(&freeBlockLists[BUDDY_UPPER_LEVEL], block);
	}

	return alloc_block(size);
}

//==================================================================================//
//============================ REQUIRED FUNCTIONS ==================================//
//==================================================================================//

/**************************************************/
/* BLOCK ALLOCATOR */
/**************************************************/
//=================================
// [1] CREATE NEW BUDDY SPACE:
//=================================
void* create_buddy_space()
{
	//TODO: [PROJECT'26.IM#2] USER HEAP - [1] create_buddy_space
	// get one page from the page allocator
	uint32 va = find_pages(1);
	if (va == 0)
		return NULL;

	// reserve it in the kernel (lazy, nothing is allocated until it is accessed)
	sys_allocate_user_mem(va, PAGE_SIZE);

	// mark it as a buddy page
	pageInfo[page_index(va)] = BUDDY_PAGE;

	return (void*) va;
}
//=================================
// [2] DELETE EXISTING BUDDY SPACE:
//=================================
void  delete_buddy_space(void *va)
{
	//TODO: [PROJECT'26.IM#2] USER HEAP - [2] delete_buddy_space
	uint32 address = (uint32) va;

	// free it from memory & page file and unmark it in the kernel
	sys_free_user_mem(address, PAGE_SIZE);

	// unmark it
	pageInfo[page_index(address)] = 0;

	// give the page back to the page allocator
	release_pages(address, 1);
}

/**************************************************/
/* PAGE ALLOCATOR */
/**************************************************/
//=================================
// [3] ALLOCATE SPACE IN USER HEAP:
//=================================

void* malloc(uint32 size)
{
	//==============================================================
	//DON'T CHANGE THIS CODE========================================
	uheap_init();
	if (size == 0) return NULL ;
	//==============================================================
	//TODO: [PROJECT'26.IM#2] USER HEAP - [3] malloc

	// small size -> block allocator (buddy system)
	// (alloc_block adds the meta data size, so it must still fit in the biggest block)
	if (size + META_DATA_SIZE <= DYN_ALLOC_MAX_BLOCK_SIZE)
	{
		return alloc_small(size);
	}

	// big size -> page allocator
	if (size > USER_HEAP_MAX - USER_HEAP_START)
		return NULL;

	uint32 npages = ROUNDUP(size, PAGE_SIZE) / PAGE_SIZE;

	uint32 va = find_pages(npages);
	if (va == 0)
		return NULL;

	// mark the pages as reserved (kernel side)
	sys_allocate_user_mem(va, npages * PAGE_SIZE);

	// remember how many pages this allocation has (needed by free)
	pageInfo[page_index(va)] = npages;

	return (void*) va;
}

//=================================
// [4] FREE SPACE FROM USER HEAP:
//=================================
void free(void* virtual_address)
{
	//TODO: [PROJECT'26.IM#2] USER HEAP - [5] free
	uint32 va = (uint32) virtual_address;

	// must be inside the used part of the heap
	if (va < USER_HEAP_START || va >= (uint32)uheapPageAllocBreak)
		panic("free(): invalid address, not inside the user heap");

	uint32 idx = page_index(va);

	// block allocator
	if (pageInfo[idx] == BUDDY_PAGE)
	{
		free_block(virtual_address);
		return;
	}

	// page allocator: must be the start of an allocation
	if (va % PAGE_SIZE != 0 || pageInfo[idx] == 0)
		panic("free(): invalid address, not the start of an allocation");

	uint32 npages = pageInfo[idx];
	pageInfo[idx] = 0;

	// free from memory & page file and unmark (kernel side)
	sys_free_user_mem(va, npages * PAGE_SIZE);

	// return the pages to the page allocator
	release_pages(va, npages);
}

//=================================
// [5] ALLOCATE SHARED VARIABLE:
//=================================
void* smalloc(char *sharedVarName, uint32 size, uint8 isWritable)
{
	//==============================================================
	//DON'T CHANGE THIS CODE========================================
	uheap_init();
	if (size == 0) return NULL;
	//==============================================================

	uint32 numOfFrames = ROUNDUP(size, PAGE_SIZE) / PAGE_SIZE;

	init_page_alloc();

	struct FreeArea *area = NULL;
	struct FreeArea *exactArea = NULL;
	struct FreeArea *worstArea = NULL;

	LIST_FOREACH(area, &freeAreas, FreeArea)
	{
		if (area->npages == numOfFrames)
		{
			exactArea = area;
			break;
		}
		if (area->npages > numOfFrames &&
		    (worstArea == NULL || area->npages > worstArea->npages))
		{
			worstArea = area;
		}
	}

	uint32 va;
	if (exactArea != NULL)
		va = USER_HEAP_START + exactArea->startPage * PAGE_SIZE;
	else if (worstArea != NULL)
		va = USER_HEAP_START + worstArea->startPage * PAGE_SIZE;
	else
	{
		if (numOfFrames >
		    (USER_HEAP_MAX - uheapPageAllocBreak) / PAGE_SIZE)
			return NULL;

		va = uheapPageAllocBreak;
	}

	int res = sys_create_shared_object(
		sharedVarName, size, isWritable, (void*)va
	);
	if (res < 0)
		return NULL;

	if (exactArea != NULL)
	{
		LIST_REMOVE(&freeAreas, exactArea);
		LIST_INSERT_HEAD(&unusedNodes, exactArea);
	}
	else if (worstArea != NULL)
	{
		worstArea->startPage += numOfFrames;
		worstArea->npages -= numOfFrames;
	}
	else
	{
		uheapPageAllocBreak += numOfFrames * PAGE_SIZE;
	}

	pageInfo[page_index(va)] = numOfFrames;
	return (void*)va;
}
//========================================
// [6] SHARE ON ALLOCATED SHARED VARIABLE:
//========================================
void* sget(int32 ownerEnvID, char *sharedVarName)
{
	//==============================================================
	//DON'T CHANGE THIS CODE========================================
	uheap_init();
	//==============================================================

	int size = 0;
	int shareID = sys_get_share_info(ownerEnvID, sharedVarName, &size);
	if (shareID == E_SHARED_MEM_NOT_EXISTS || size <= 0)
		return NULL;

	uint32 numOfFrames = ROUNDUP((uint32)size, PAGE_SIZE) / PAGE_SIZE;

	init_page_alloc();

	// Custom fit: choose an exact area first; otherwise choose the largest fit.
	struct FreeArea *area = NULL;
	struct FreeArea *exactArea = NULL;
	struct FreeArea *worstArea = NULL;

	LIST_FOREACH(area, &freeAreas, FreeArea)
	{
		if (area->npages == numOfFrames)
		{
			exactArea = area;
			break;
		}

		if (area->npages > numOfFrames &&
			(worstArea == NULL || area->npages > worstArea->npages))
		{
			worstArea = area;
		}
	}

	uint32 va;

	if (exactArea != NULL)
	{
		va = USER_HEAP_START + exactArea->startPage * PAGE_SIZE;
	}
	else if (worstArea != NULL)
	{
		va = USER_HEAP_START + worstArea->startPage * PAGE_SIZE;
	}
	else
	{
		if (uheapPageAllocBreak > USER_HEAP_MAX ||
			numOfFrames > (USER_HEAP_MAX - uheapPageAllocBreak) / PAGE_SIZE)
			return NULL;

		va = uheapPageAllocBreak;
	}

	int ret = sys_get_shared_object(shareID, (void*)va);
	if (ret != 0)
		return NULL;

	// Update the free-area list only after the kernel maps the share.
	if (exactArea != NULL)
	{
		LIST_REMOVE(&freeAreas, exactArea);
		LIST_INSERT_HEAD(&unusedNodes, exactArea);
	}
	else if (worstArea != NULL)
	{
		worstArea->startPage += numOfFrames;
		worstArea->npages -= numOfFrames;
	}
	else
	{
		uheapPageAllocBreak += numOfFrames * PAGE_SIZE;
	}

	pageInfo[page_index(va)] = numOfFrames;

	return (void*)va;
}


//==================================================================================//
//============================== BONUS FUNCTIONS ===================================//
//==================================================================================//
//=================================
// FREE SHARED VARIABLE:
//=================================
void sfree(void* virtual_address)
{
	//TODO: [PROJECT'26.BONUS#4] EXIT #2 - [3] Free Shared Variables (sfree)
	//Your code is here
	//Comment the following line
	panic("sfree() is not implemented yet...!!");
}