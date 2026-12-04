#include <inc/memlayout.h>
#include "shared_memory_manager.h"

#include <inc/mmu.h>
#include <inc/error.h>
#include <inc/string.h>
#include <inc/assert.h>
#include <inc/queue.h>
#include <inc/syscall.h>
#include <inc/environment_definitions.h>
#include <kern/cpu/cpu.h>
#include <kern/proc/user_environment.h>
#include "kheap.h"
#include "memory_manager.h"

void free_share(struct Share* ptrShare);
struct Share* alloc_share(int32 ownerID, char* shareName, uint32 size, uint8 isWritable);

/************************************************************************************/
//==================================================================================//
//============================== GIVEN FUNCTIONS ===================================//
//==================================================================================//
//TODO: [PROJECT'26.IM#6] SHARED MEMORY - [0] GIVEN FUNCTIONS
//===========================
// [1] INITIALIZE SHARES:
//===========================
//Initialize the list and the corresponding lock
void sharing_init()
{
#if USE_KHEAP
	LIST_INIT(&AllShares.shares_list) ;
	init_kspinlock(&AllShares.shareslock, "shares lock");
	//init_sleeplock(&AllShares.sharessleeplock, "shares sleep lock");
#else
	panic("not handled when KERN HEAP is disabled");
#endif
}
//===========================
// [2] Allocate ShareHandle:
//===========================
//Allocate ShareHandle object from the local storage of the given env
//Return:
//	a) if found: new ShareHandle object
//	b) else: NULL
struct ShareHandle* allocate_share_handle(struct Env* e)
{
	struct ShareHandle* handle = LIST_FIRST(&(e->__fshl__));
	if (handle == NULL) return NULL;
	LIST_REMOVE(&(e->__fshl__), handle);
	return handle;
}
//===========================
// [3] Free ShareHandle:
//===========================
//Free ShareHandle object by adding it to the local storage of the given env
void free_share_handle(struct Env* e, struct ShareHandle* shareHandle)
{
	if (shareHandle == NULL) return ;
	memset(shareHandle, 0, sizeof(struct ShareHandle));
	LIST_INSERT_HEAD(&(e->__fshl__), shareHandle);
}
//=========================
// [4] Find Share Object:
//=========================
//Search for the given shared object in the "shareHandles" of the owner env
//Return:
//	a) if found: ID of the shared object
//	b) else: E_SHARED_MEM_NOT_EXISTS
int find_share(int32 ownerID, char* name)
{
#if USE_KHEAP
	struct Env* ownerEnv;
	envid2env(ownerID, &ownerEnv, 0);

	int ret = E_SHARED_MEM_NOT_EXISTS;
	struct ShareHandle* shrHandle = NULL;
	acquire_kspinlock(&(ownerEnv->shareHandles.handleslock));
	{
		LIST_FOREACH(shrHandle, &(ownerEnv->shareHandles.share_handles_list), ShareHandle)
		{
			//cprintf("shared var name = %s compared with %s\n", name, shr->name);
			if(strcmp(name, shrHandle->name)==0)
			{
				//cprintf("%s found\n", name);
				ret = shrHandle->ID;
				break;
			}
		}
	}
	release_kspinlock(&(ownerEnv->shareHandles.handleslock));
	return ret;
#else
	panic("not handled when KERN HEAP is disabled");
#endif
}
/************************************************************************************/


//==================================================================================//
//============================ REQUIRED FUNCTIONS ==================================//
//==================================================================================//

//=====================================
// [1] Alloc & Initialize Share Object:
//=====================================
//Allocates a new shared object and initialize its member
//It dynamically creates the "framesStorage"
//Return: allocatedObject (pointer to struct Share) passed by reference
struct Share* alloc_share(int32 ownerID, char* shareName, uint32 size, uint8 isWritable)
{
	//TODO: [PROJECT'26.IM#6] SHARED MEMORY - [1] alloc_share
	//Your code is here
	//Comment the following line
	//panic("alloc_share() is not implemented yet...!!");
	struct Share* allocated_Object = (struct Share*) kmalloc(sizeof(struct Share));//allocate new shared object
	
	if (allocated_Object == NULL) {
		return NULL; // Allocation failed
	}

	allocated_Object->ownerID = ownerID;
	allocated_Object->size = size;
	allocated_Object->isWritable = isWritable;
	strncpy(allocated_Object->name, shareName, NAMELEN - 1);
	allocated_Object->name[NAMELEN - 1] = '\0';
	allocated_Object->ID=((uint32)allocated_Object) & 0x7FFFFFFF;
	allocated_Object->references=1;
	allocated_Object->handle = NULL;
	uint32 numOfFrames = ROUNDUP(size, PAGE_SIZE)/PAGE_SIZE;
	allocated_Object->framesStorage = kmalloc(numOfFrames * sizeof(struct FrameInfo*));

	if (allocated_Object->framesStorage == NULL) {// if we failed to allocate frameStorage 
		kfree(allocated_Object);// free the allocated Share object
		return NULL;
	}
	for (uint32 i = 0; i < numOfFrames; i++) {
		allocated_Object->framesStorage[i] = NULL;  
	}
	return allocated_Object;
}


//=========================
// [2] Create Share Object:
//=========================
int create_shared_object(int32 ownerID, char* shareName, uint32 size, uint8 isWritable, void* virtual_address)
{
	//TODO: [PROJECT'26.IM#6] SHARED MEMORY - [4] create_shared_object
	//Your code is here
	//Comment the following line
	//panic("create_shared_object() is not implemented yet...!!");

	struct Env* myenv = get_cpu_proc(); //The calling environment
	struct Env *ownerEnv = NULL;
	int res = envid2env(ownerID, &ownerEnv, 0);

	if (res != 0)
    	return res;
	int e_id= find_share(ownerID , shareName);
	if(e_id != E_SHARED_MEM_NOT_EXISTS)
		return E_SHARED_MEM_EXISTS;
	struct Share *cshare = alloc_share(ownerID,shareName,size,isWritable);
	if(cshare==NULL)
		return E_NO_SHARE;
	acquire_kspinlock(&AllShares.shareslock);
	LIST_INSERT_HEAD(&AllShares.shares_list,cshare);
	release_kspinlock(&AllShares.shareslock);
	struct ShareHandle *handle = allocate_share_handle(ownerEnv);
	if (handle == NULL) {
		acquire_kspinlock(&AllShares.shareslock);
		LIST_REMOVE(&AllShares.shares_list,cshare);
		release_kspinlock(&AllShares.shareslock);
   
	kfree(cshare->framesStorage);
	kfree(cshare);
    	return E_NO_SHARE_HANDLE;
}
	strncpy(handle->name,shareName,NAMELEN-1);
	handle->name[NAMELEN-1]= '\0';
	handle->ID=cshare->ID;
	cshare->handle=handle;

	acquire_kspinlock(&ownerEnv->shareHandles.handleslock);
	LIST_INSERT_HEAD(&ownerEnv->shareHandles.share_handles_list,handle);
	release_kspinlock(&ownerEnv->shareHandles.handleslock);

	 
	uint32 numFrames = ROUNDUP(size, PAGE_SIZE) / PAGE_SIZE;

	for (uint32 i = 0; i < numFrames; i++) {
    	struct FrameInfo *nFrame = NULL;
    	int res=allocate_frame(&nFrame);
		if(res !=0 ){
			for(uint32 j =0; j<i; j++){
				uint32 prev_va = (uint32)virtual_address + j*PAGE_SIZE;
		 		unmap_frame(myenv->env_page_directory , prev_va);
			}
			return res;
		}
		cshare->framesStorage[i]=nFrame;
    	uint32 va = (uint32)virtual_address + i*PAGE_SIZE;
		int perm= PERM_USER;
		if(cshare->isWritable)
		perm |= PERM_WRITEABLE;
		res = map_frame(myenv->env_page_directory , nFrame , va , perm);
		if(res !=0){
			kfree(cshare->framesStorage);
			kfree(cshare);
		}
}
	 
	return cshare->ID;
}

//==============================
// [3] Get Info of Share Object:
//==============================
int get_share_info(int32 ownerID, char* shareName, int *size)
{
	//TODO: [PROJECT'26.IM#6] SHARED MEMORY - [2] get_share_info
	//Your code is here
	//Comment the following line
	//panic("get_share_info() is not implemented yet...!!");
	struct Env *ownerEnv = NULL;
	int res = envid2env(ownerID , &ownerEnv, 0);
	if(res != 0){
		*size = 0;	
		return E_SHARED_MEM_NOT_EXISTS;
		 
	}
	 struct ShareHandle *handle = NULL;
		int found_id = E_SHARED_MEM_NOT_EXISTS;
		acquire_kspinlock(&ownerEnv-> shareHandles.handleslock);

		LIST_FOREACH(handle,(&ownerEnv->shareHandles.share_handles_list),ShareHandle){
			if(strcmp(shareName,handle->name)==0){
				found_id = handle->ID;
				break;
			}
		}
		
		release_kspinlock(&ownerEnv-> shareHandles.handleslock);

		if(found_id== E_SHARED_MEM_NOT_EXISTS){
			*size = 0;
			return E_SHARED_MEM_NOT_EXISTS;
		}
		struct Share *share = (struct Share*)((uint32)found_id | 0x80000000);
		 acquire_kspinlock(&AllShares.shareslock);
		*size= share->size;
		release_kspinlock(&AllShares.shareslock);
		return found_id; 

		
}


//======================
// [4] Get Share Object:
//======================
int get_shared_object(int shareID, void* virtual_address)
{
	//TODO: [PROJECT'26.IM#6] SHARED MEMORY - [6] get_shared_object
	//Your code is here
	//Comment the following line
	//panic("get_shared_object() is not implemented yet...!!");

	struct Env* myenv = get_cpu_proc(); //The calling environment
	struct Share *share = (struct Share*)((uint32)shareID | 0x80000000);//get va of share obj
	if(shareID != share->ID){//validate share obj 
		return E_SHARED_MEM_NOT_EXISTS; 
	} 
	uint32 frame_num = ROUNDUP(share->size , PAGE_SIZE)/PAGE_SIZE;
	for(uint32 i =0; i< frame_num; i++){//get the PA frames of share obj from framesStorage
		struct FrameInfo * frame = share->framesStorage[i];
		uint32 va = (uint32)virtual_address + i*PAGE_SIZE;
		int perm= PERM_USER;
		if(share->isWritable)
		perm |= PERM_WRITEABLE;
		int res = map_frame(myenv->env_page_directory , frame , va , perm);//share frames with current process
		if(res !=0 ){
			for(uint32 j =0; j<i; j++){
				uint32 prev_va = (uint32)virtual_address + j*PAGE_SIZE;
		 		unmap_frame(myenv->env_page_directory , prev_va);
			}
			return res;
		}

	}
	acquire_kspinlock(&AllShares.shareslock);
		share->references++;//update references
		release_kspinlock(&AllShares.shareslock);

return 0;

}

//==================================================================================//
//============================== BONUS FUNCTIONS ===================================//
//==================================================================================//
//=========================
// [1] Delete Share Object:
//=========================
//delete the given shared object from the "shares_list"
//it should free its framesStorage and the share object itself
void free_share(struct Share* ptrShare)
{
	//TODO: [PROJECT'26.BONUS#4] EXIT #2 - [4] free_share
	//Your code is here
	//Comment the following line
	panic("free_share() is not implemented yet...!!");
}

//=========================
// [2] Free Share Object:
//=========================
int delete_shared_object(struct Env* e, int shareID, void *startVA)
{
	//TODO: [PROJECT'26.BONUS#4] EXIT #2 - [5] delete_shared_object
	//Your code is here
	//Comment the following line
	panic("delete_shared_object() is not implemented yet...!!");
}
