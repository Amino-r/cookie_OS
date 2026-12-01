/*
 * channel.c
 *
 *  Created on: Sep 22, 2024
 *      Author: HP
 */
#include "channel.h"
#include <kern/proc/user_environment.h>
#include <kern/cpu/sched.h>
#include <kern/cpu/cpu.h>
#include <inc/string.h>
#include <inc/disk.h>

/************************************************************************************/
//==================================================================================//
//============================== GIVEN FUNCTIONS ===================================//
//==================================================================================//
//TODO: [PROJECT'26.GM#4] BLOCKING - [0] GIVEN FUNCTIONS
//===============================
// 1) INITIALIZE THE CHANNEL:
//===============================
// initialize its lock & queue
void init_channel(struct Channel *chan, char *name)
{
	strcpy(chan->name, name);
	init_queue(&(chan->queue));
}
/************************************************************************************/

//=====================================================================================//
//============================== REQUIRED FUNCTIONS ===================================//
//=====================================================================================//
//===============================
// 2) SLEEP ON A GIVEN CHANNEL:
//===============================
// Atomically release lock and sleep on chan.
// Reacquires lock when awakened.
// Ref: xv6-x86 OS code
void sleep(struct Channel *chan, struct kspinlock* lk)
{
	//TODO: [PROJECT'26.GM#4] BLOCKING - [13] Channel sleep
	//Your code is here
	//panic("wakeup_one() is not implemented yet...!!");

	//process that we want to sleep it
	struct Env *current_pro = get_cpu_proc();

	//lock the process queue then release the spinlock 
	acquire_kspinlock(&ProcessQueues.qlock);
    release_kspinlock(lk);
	//make current process blocked
	current_pro ->env_status = ENV_BLOCKED;
    //add current process to channel (blocked queue)
	enqueue(&(chan->queue), current_pro);
    //schedule the next ready process
	sched();
	//release the spinlock 
	release_kspinlock(&ProcessQueues.qlock);
	acquire_kspinlock(lk);

}

//==================================================
// 3) WAKEUP ONE BLOCKED PROCESS ON A GIVEN CHANNEL:
//==================================================
// Wake up ONE process sleeping on chan.
// The qlock must be held.
// Ref: xv6-x86 OS code
// chan MUST be of type "struct Env_Queue" to hold the blocked processes
void wakeup_one(struct Channel *chan)
{
	//TODO: [PROJECT'26.GM#4] BLOCKING - [14] Channel wakeup_one
	//Your code is here
	//Comment the following line
    //panic("wakeup_one() is not implemented yet...!!");

	acquire_kspinlock(&ProcessQueues.qlock);
	//check if any processes in channel (blocked queue)? 
	if (queue_size(&(chan->queue)) != 0)      
	{
		struct Env *process = dequeue(&(chan->queue));  
		//change status from blocked to ready  
		//process ->env_status = ENV_READY; المغترض نمسحهااا 
		//add process to ready queue
		sched_insert_ready(process);
	}     
	release_kspinlock(&ProcessQueues.qlock);
}

//====================================================
// 4) WAKEUP ALL BLOCKED PROCESSES ON A GIVEN CHANNEL:
//====================================================
// Wake up all processes sleeping on chan.
// The queues lock must be held.
// Ref: xv6-x86 OS code
// chan MUST be of type "struct Env_Queue" to hold the blocked processes
void wakeup_all(struct Channel *chan)
{
	//TODO: [PROJECT'26.GM#4] BLOCKING - [15] Channel wakeup_all
	//Your code is here
	//Comment the following line
	//panic("wakeup_all() is not implemented yet...!!");

	//same as wakeup_one function but  we want to wakeup all processes in the channel (using while loop)
	acquire_kspinlock(&ProcessQueues.qlock);
	while (queue_size(&(chan->queue))!=0)
	{
		struct Env *process = dequeue(&(chan->queue));  
		//process ->env_status = ENV_READY;
		sched_insert_ready(process);
	}
	release_kspinlock(&ProcessQueues.qlock);
	
}

