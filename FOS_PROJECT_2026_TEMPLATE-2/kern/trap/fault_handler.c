/*
 * fault_handler.c
 *
 *  Created on: Oct 12, 2022
 *      Author: HP
 */

#include "trap.h"
#include <kern/proc/user_environment.h>
#include <kern/cpu/sched.h>
#include <kern/cpu/cpu.h>
#include <kern/disk/pagefile_manager.h>
#include <kern/mem/memory_manager.h>
#include <kern/mem/kheap.h>

uint8 bypassInstrLength = 0;

//===============================
// REPLACEMENT STRATEGIES
//===============================
//2020
void setPageReplacmentAlgorithmLRU(int LRU_TYPE)
{
	assert(LRU_TYPE == PG_REP_LRU_TIME_APPROX || LRU_TYPE == PG_REP_LRU_LISTS_APPROX);
	_PageRepAlgoType = LRU_TYPE ;
}
void setPageReplacmentAlgorithmCLOCK(){_PageRepAlgoType = PG_REP_CLOCK;}
void setPageReplacmentAlgorithmFIFO(){_PageRepAlgoType = PG_REP_FIFO;}
void setPageReplacmentAlgorithmModifiedCLOCK(){_PageRepAlgoType = PG_REP_MODIFIEDCLOCK;}
/*2023*/
void setPageReplacmentAlgorithmDynamicLocal(){_PageRepAlgoType = PG_REP_DYNAMIC_LOCAL;}
/*2024*/
void setPageReplacmentAlgorithmNchanceCLOCK(int PageWSMaxSweeps){_PageRepAlgoType = PG_REP_NchanceCLOCK;  page_WS_max_sweeps = PageWSMaxSweeps;}
void setFASTNchanceCLOCK(bool fast){ FASTNchanceCLOCK = fast; };
/*2025*/
void setPageReplacmentAlgorithmOPTIMAL(){ _PageRepAlgoType = PG_REP_OPTIMAL; };

uint32 isPageReplacmentAlgorithmLRU(int LRU_TYPE){return _PageRepAlgoType == LRU_TYPE ? 1 : 0;}
uint32 isPageReplacmentAlgorithmCLOCK(){if(_PageRepAlgoType == PG_REP_CLOCK) return 1; return 0;}
uint32 isPageReplacmentAlgorithmFIFO(){if(_PageRepAlgoType == PG_REP_FIFO) return 1; return 0;}
uint32 isPageReplacmentAlgorithmModifiedCLOCK(){if(_PageRepAlgoType == PG_REP_MODIFIEDCLOCK) return 1; return 0;}
/*2023*/
uint32 isPageReplacmentAlgorithmDynamicLocal(){if(_PageRepAlgoType == PG_REP_DYNAMIC_LOCAL) return 1; return 0;}
/*2024*/
uint32 isPageReplacmentAlgorithmNchanceCLOCK(){if(_PageRepAlgoType == PG_REP_NchanceCLOCK) return 1; return 0;}
/*2025*/
uint32 isPageReplacmentAlgorithmOPTIMAL(){if(_PageRepAlgoType == PG_REP_OPTIMAL) return 1; return 0;}

//===============================
// PAGE BUFFERING
//===============================
void enableModifiedBuffer(uint32 enableIt){_EnableModifiedBuffer = enableIt;}
uint8 isModifiedBufferEnabled(){  return _EnableModifiedBuffer ; }
void enableBuffering(uint32 enableIt){_EnableBuffering = enableIt;}
uint8 isBufferingEnabled(){  return _EnableBuffering ; }
void setModifiedBufferLength(uint32 length) { _ModifiedBufferLength = length;}
uint32 getModifiedBufferLength() { return _ModifiedBufferLength;}

//===============================
// FAULT HANDLERS
//===============================

//Handle the table fault
void table_fault_handler(struct Env * curenv, uint32 fault_va);
//Handle the page fault
void page_fault_handler(struct Env * curenv, uint32 fault_va);
//Handle the page fault with buffering
void __page_fault_handler_with_buffering(struct Env * curenv, uint32 fault_va);

void fault_handler_init()
{
	setPageReplacmentAlgorithmFIFO();
}

uint32 last_eip = 0;
uint32 before_last_eip = 0;
uint32 last_fault_va = 0;
uint32 before_last_fault_va = 0;
int8 num_repeated_fault  = 0;
extern uint32 sys_calculate_free_frames() ;
struct Env* last_faulted_env = NULL;

void fault_handler(struct Trapframe *tf)
{
	//cprintf("Fault Handler\n");
	//print_trapframe(tf);
	uint32 fault_va = rcr2();
	struct Env* cur_env = get_cpu_proc();

	if (last_fault_va == fault_va && last_faulted_env == cur_env)
	{
		num_repeated_fault++ ;
		if (num_repeated_fault == 3)
		{
			print_trapframe(tf);
			panic("Failed to handle fault! fault @ at va = %x from eip = %x causes va (%x) to be faulted for 3 successive times\n", before_last_fault_va, before_last_eip, fault_va);
		}
	}
	else
	{
		before_last_fault_va = last_fault_va;
		before_last_eip = last_eip;
		num_repeated_fault = 0;
	}
	last_eip = (uint32)tf->tf_eip;
	last_fault_va = fault_va ;
	last_faulted_env = cur_env;

	int userTrap = 0;
	if ((tf->tf_cs & 3) == 3) {
		userTrap = 1;
	}
	//Check if fault due to stack overflow or heap overflow or kernel heap overflow
	if (!userTrap)
	{
		//cprintf("User Kernel Stack: fault at %x\n", fault_va);
		//TODO: [PROJECT'26.GM#3] FAULT HANDLER I - [1] check for stack overflow exceptions - (check README for details)
		//[1] Check for stack overflow exceptions [DONE for you]
		struct CpuInfo* c = mycpu();
		if (cur_env && fault_va >= (uint32)cur_env->kstack && fault_va < (uint32)cur_env->kstack + PAGE_SIZE)
			panic("User Kernel Stack: overflow exception!");
		else if (fault_va >= (uint32)c->stack && fault_va < (uint32)c->stack + PAGE_SIZE)
			panic("Sched Kernel Stack of CPU #%d: overflow exception!", c - cpus);
		//[2] Check for Kernel heap overflow exceptions [DONE for you]
#if USE_KHEAP
		if (fault_va >= KERNEL_HEAP_MAX)
			panic("Kernel: heap overflow exception!");
#endif
	}
	else
	{
		//TODO: [PROJECT'26.GM#3] FAULT HANDLER I - [2] check for stack underflow exception - (check README for details)
		//[2] Check for stack underflow exception [DONE for you]
		if (fault_va >= USTACKTOP && fault_va < USER_TOP)
			panic("User: stack underflow exception!");
	}

	struct Env* faulted_env = cur_env;
	if (faulted_env == NULL)
	{
		cprintf("\nFaulted VA = %x\n", fault_va);
		print_trapframe(tf);
		panic("faulted env == NULL!");
	}

	//Check if it's a table fault, then handle it
	if ( (faulted_env->env_page_directory[PDX(fault_va)] & PERM_PRESENT) != PERM_PRESENT)
	{
		faulted_env->tableFaultsCounter ++ ;
		table_fault_handler(faulted_env, fault_va);
	}
	else
	{
		if (userTrap)
		{
			//TODO: [PROJECT'26.GM#3] FAULT HANDLER I - [11] Check for invalid pointers - (check README for details)
			//[11] Check for invalid pointers
			if (fault_va >= USER_TOP)
			{
				cprintf("[%s] invalid pointer %x (kernel address): killing the env\n", faulted_env->prog_name, fault_va);
				env_exit();
				return;
			}

			int the_pag_perms_status = pt_get_page_permissions(faulted_env->env_page_directory, fault_va);

			if (fault_va >= USER_HEAP_START && fault_va < USER_HEAP_MAX)
			{
				if (the_pag_perms_status == -1 || (the_pag_perms_status & PERM_UHPAGE) == 0)
				{
					cprintf("[%s] invalid pointer %x (unmarked user heap page): killing the env\n", faulted_env->prog_name, fault_va);
					env_exit();
					return;
				}
			}

			if (the_pag_perms_status != -1 && (the_pag_perms_status & PERM_PRESENT))
			{
				cprintf("[%s] invalid pointer %x (access rights violation): killing the env\n", faulted_env->prog_name, fault_va);
				env_exit();
				return;
			}
		}

		//If page is exist in memory but not present due to ACCESS RIGHTS violation, then panic
		int perms = pt_get_page_permissions(faulted_env->env_page_directory, fault_va);
		if (perms & PERM_PRESENT)
			panic("Page @va=%x is exist! page fault due to violation of ACCESS RIGHTS\n", fault_va) ;

		//Handle the page fault
		faulted_env->pageFaultsCounter ++ ;

		if(isBufferingEnabled())
		{
			__page_fault_handler_with_buffering(faulted_env, fault_va);
		}
		else
		{
			page_fault_handler(faulted_env, fault_va);
		}

		//Reset the tracking variables
		{
			num_repeated_fault = 0;
			last_eip = 0;
			before_last_eip = 0;
			last_fault_va = 0;
			before_last_fault_va = 0;
		}
	}
	tlbflush();
}

void table_fault_handler(struct Env * curenv, uint32 fault_va)
{
	//panic("table_fault_handler() is not implemented yet...!!");
	//Write your code here, remove the panic and write your code
	//[1] Allocate a new page table for the faulted page.
	//[2] Set its permissions.
	//[3] Map it in the page directory.
	//[4] Update the TLB.

	//COMMENT THE FOLLOWING LINE BEFORE START CODING
	//panic("table_fault_handler() is not implemented yet...!!");
	uint32* ptr_table;
#if USE_KHEAP
	{
		ptr_table = create_page_table(curenv->env_page_directory, (uint32)fault_va);
	}
#else
	{
		__static_cpt(curenv->env_page_directory, (uint32)fault_va, &ptr_table);
	}
#endif
}

int get_optimal_num_faults(struct WS_List *initWorkingSet, int maxWSSize, struct PageRef_List *pageReferences)
{
	//Write your code here
	panic("get_optimal_num_faults() is not implemented yet...!!");
}

//TODO: [PROJECT'26.GM#3] FAULT HANDLER I - [12] Placement - (check README for details)
//TODO: [PROJECT'26.IM#1] FAULT HANDLER II - [1] FIFO Replacement - (check README for details)
//TODO: [PROJECT'26.IM#1] FAULT HANDLER II - [2] LRU Placement - (check README for details)
//TODO: [PROJECT'26.IM#1] FAULT HANDLER II - [3] LRU Replacement - (check README for details)
//	 [12] Placement:
//		1. Check if the faulted page is already in the WS.
//		2. If not, check if the WS is full.
//		3. If not full, allocate a new frame for the faulted page and add it to the WS.
//		4. If full, replace a victim page.
//	 [1] FIFO Replacement:
//		- Victim is the oldest page in the WS (page_last_WS_element).
//	 [2] LRU Placement:
//		- Check Second List first (hit) before allocating a new page.
//	 [3] LRU Replacement:
//		- Victim is the LRU page in the Second List.

static void __load_faulted_page(struct Env* faulted_env, uint32 fault_va)
{
	uint32 va = ROUNDDOWN(fault_va, PAGE_SIZE);
	struct FrameInfo *ptr_frame_info = NULL;
	if (allocate_frame(&ptr_frame_info) != 0)
		panic("page_fault_handler: cannot allocate a frame");
	map_frame(faulted_env->env_page_directory, ptr_frame_info, va, PERM_USER | PERM_WRITEABLE);

	int ret = pf_read_env_page(faulted_env, (void*)va);
	if (ret == E_PAGE_NOT_EXIST_IN_PF)
	{
		bool isStack = (va >= USTACKBOTTOM && va < USTACKTOP);
		bool isHeap  = (va >= USER_HEAP_START && va < USER_HEAP_MAX);
		if (!isStack && !isHeap)
		{
			unmap_frame(faulted_env->env_page_directory, va);
			cprintf("[%s] page %x is neither in the page file nor a stack/heap page: killing the env\n", faulted_env->prog_name, va);
			env_exit();
		}
		memset((void*)va, 0, PAGE_SIZE);
		// FIX for tpp STEP A: DO NOT write new stack/heap page to Page File here.
		// It should be written only when it becomes a victim (via pf_update_env_page).
		pt_set_page_permissions(faulted_env->env_page_directory, va, 0, PERM_MODIFIED);
	}
}

static void __lru_insert_in_active(struct Env* e, struct WorkingSetElement* wse)
{
	struct WS_List* active = &(e->page_WS_active_list);
	struct WS_List* second = &(e->page_WS_second_list);
	uint32 activeMax = e->page_WS_max_size - e->page_2nd_WS_size;

	if (e->page_2nd_WS_size > 0 && LIST_SIZE(active) >= activeMax)
	{
		struct WorkingSetElement* tail = LIST_LAST(active);
		LIST_REMOVE(active, tail);
		LIST_INSERT_HEAD(second, tail);
		pt_set_page_permissions(e->env_page_directory, tail->virtual_address, 0, PERM_PRESENT);
		tlb_invalidate(e->env_page_directory, (void*)tail->virtual_address);
	}
	LIST_INSERT_HEAD(active, wse);
}

static bool __lru_second_list_hit(struct Env* e, uint32 fault_va)
{
	uint32 va = ROUNDDOWN(fault_va, PAGE_SIZE);
	struct WorkingSetElement* wse = NULL;
	LIST_FOREACH(wse, &(e->page_WS_second_list), WorkingSetElement)
	{
		if (ROUNDDOWN(wse->virtual_address, PAGE_SIZE) == va)
		{
			LIST_REMOVE(&(e->page_WS_second_list), wse);
			pt_set_page_permissions(e->env_page_directory, va, PERM_PRESENT, 0);
			__lru_insert_in_active(e, wse);
			return 1;
		}
	}
	return 0;
}

static int __handle_new_page(struct Env* faulted_env, uint32 fault_page_va)
{
	struct FrameInfo *ptr_frame = NULL;
	if (allocate_frame(&ptr_frame) == E_NO_MEM)
		panic("page_fault_handler: Out of physical memory!");
	map_frame(faulted_env->env_page_directory, ptr_frame, fault_page_va, PERM_USER | PERM_WRITEABLE);
	int disk_read_ress = pf_read_env_page(faulted_env, (void*)fault_page_va);
	if (disk_read_ress == E_PAGE_NOT_EXIST_IN_PF)
	{
		bool isStack = (fault_page_va >= USTACKBOTTOM && fault_page_va < USTACKTOP);
		bool isHeap  = (fault_page_va >= USER_HEAP_START && fault_page_va < USER_HEAP_MAX);
		if (!isStack && !isHeap)
		{
			unmap_frame(faulted_env->env_page_directory, fault_page_va);
			env_exit();
			return -1;
		}
		memset((void*)fault_page_va, 0, PAGE_SIZE);
		// FIX for tpp STEP A: DO NOT call pf_add_empty_env_page here.
		// New stack pages should NOT be written to Page File until evicted as victim.
		pt_set_page_permissions(faulted_env->env_page_directory, fault_page_va, 0, PERM_MODIFIED);
	}
	return 0;
}

void page_fault_handler(struct Env * faulted_env, uint32 fault_va)
{
	uint32 fault_page_va = ROUNDDOWN(fault_va, PAGE_SIZE);
#if USE_KHEAP
	struct WorkingSetElement *victimWSElement = NULL;
	uint32 activeWSSize = LIST_SIZE(&(faulted_env->page_WS_active_list));
	uint32 secondWSSize = LIST_SIZE(&(faulted_env->page_WS_second_list));
#else
	int iWS = faulted_env->page_last_WS_index;
	uint32 activeWSSize = env_page_ws_get_size(faulted_env);
#endif

	// PLACEMENT: WS لسه فيه مكان
	if (activeWSSize + secondWSSize < (faulted_env->page_WS_max_size))
	{
		//TODO: [PROJECT'26.GM#3] FAULT HANDLER I - [12] Placement - FIFO
		if (isPageReplacmentAlgorithmFIFO())
		{
			if (__handle_new_page(faulted_env, fault_page_va) != 0)
				return;
			struct WorkingSetElement *element_pttr = env_page_ws_list_create_element(faulted_env, fault_page_va);
			LIST_INSERT_TAIL(&(faulted_env->page_WS_active_list), element_pttr);
			if (LIST_SIZE(&(faulted_env->page_WS_active_list)) == faulted_env->page_WS_max_size)
				faulted_env->page_last_WS_element = LIST_FIRST(&(faulted_env->page_WS_active_list));
			else
				faulted_env->page_last_WS_element = NULL;
		}
		//TODO: [PROJECT'26.IM#1] FAULT HANDLER II - [2] LRU Placement
		else if (isPageReplacmentAlgorithmLRU(PG_REP_LRU_LISTS_APPROX))
		{
			if (__lru_second_list_hit(faulted_env, fault_page_va))
				return;
			if (__handle_new_page(faulted_env, fault_page_va) != 0)
				return;
			struct WorkingSetElement *element_pttr = env_page_ws_list_create_element(faulted_env, fault_page_va);
			__lru_insert_in_active(faulted_env, element_pttr);
		}
	}
	// REPLACEMENT: WS اتملى
	else
	{
		//TODO: [PROJECT'26.IM#1] FAULT HANDLER II - [1] FIFO Replacement
		if (isPageReplacmentAlgorithmFIFO())
		{
			victimWSElement = faulted_env->page_last_WS_element;
			if (victimWSElement == NULL)
				victimWSElement = LIST_FIRST(&(faulted_env->page_WS_active_list));

			uint32 victim_va = victimWSElement->virtual_address;
			struct WorkingSetElement *next_elem = LIST_NEXT(victimWSElement);

			if (__handle_new_page(faulted_env, fault_page_va) != 0)
				return;

			int victim_perms = pt_get_page_permissions(faulted_env->env_page_directory, victim_va);
			if (victim_perms & PERM_MODIFIED)
			{
				uint32 *ptr_victim_table = NULL;
				struct FrameInfo *victim_frame = get_frame_info(faulted_env->env_page_directory, victim_va, &ptr_victim_table);
				pf_update_env_page(faulted_env, victim_va, victim_frame);
			}
			unmap_frame(faulted_env->env_page_directory, victim_va);
			if (victim_perms & PERM_UHPAGE)
				pt_set_page_permissions(faulted_env->env_page_directory, victim_va, PERM_UHPAGE, 0);

			struct WorkingSetElement *element_pttr = env_page_ws_list_create_element(faulted_env, fault_page_va);
			LIST_INSERT_BEFORE(&(faulted_env->page_WS_active_list), victimWSElement, element_pttr);
			LIST_REMOVE(&(faulted_env->page_WS_active_list), victimWSElement);
			kfree(victimWSElement);

			if (next_elem != NULL)
				faulted_env->page_last_WS_element = next_elem;
			else
				faulted_env->page_last_WS_element = LIST_FIRST(&(faulted_env->page_WS_active_list));
		}
		//TODO: [PROJECT'26.IM#1] FAULT HANDLER II - [3] LRU Replacement
		else if (isPageReplacmentAlgorithmLRU(PG_REP_LRU_LISTS_APPROX))
		{
			if (__lru_second_list_hit(faulted_env, fault_page_va))
				return;

			if (LIST_SIZE(&(faulted_env->page_WS_second_list)) > 0)
				victimWSElement = LIST_LAST(&(faulted_env->page_WS_second_list));
			else
				victimWSElement = LIST_LAST(&(faulted_env->page_WS_active_list));

			if (victimWSElement == NULL)
				panic("LRU Replacement: No victim found, WS is empty!");

			uint32 victim_va = victimWSElement->virtual_address;
			bool victim_in_second = 0;
			struct WorkingSetElement *tmp = NULL;
			LIST_FOREACH(tmp, &(faulted_env->page_WS_second_list), WorkingSetElement)
			{
				if (tmp == victimWSElement) { victim_in_second = 1; break; }
			}

			if (__handle_new_page(faulted_env, fault_page_va) != 0)
				return;

			int victim_perms = pt_get_page_permissions(faulted_env->env_page_directory, victim_va);
			if (victim_perms & PERM_MODIFIED)
			{
				uint32 *ptr_victim_table = NULL;
				struct FrameInfo *victim_frame = get_frame_info(faulted_env->env_page_directory, victim_va, &ptr_victim_table);
				pf_update_env_page(faulted_env, victim_va, victim_frame);
			}
			unmap_frame(faulted_env->env_page_directory, victim_va);
			if (victim_perms & PERM_UHPAGE)
				pt_set_page_permissions(faulted_env->env_page_directory, victim_va, PERM_UHPAGE, 0);

			if (victim_in_second)
				LIST_REMOVE(&(faulted_env->page_WS_second_list), victimWSElement);
			else
				LIST_REMOVE(&(faulted_env->page_WS_active_list), victimWSElement);
			kfree(victimWSElement);

			struct WorkingSetElement *element_pttr = env_page_ws_list_create_element(faulted_env, fault_page_va);
			__lru_insert_in_active(faulted_env, element_pttr);
		}
	}
}

void __page_fault_handler_with_buffering(struct Env * curenv, uint32 fault_va)
{
	panic("this function is not required...!!");
}