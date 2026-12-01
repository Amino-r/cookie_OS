/*
 * ipc.c
 *
 *  Created on: Sep 28, 2026
 *      Author: HP
 */
#include <kern/ipc/ipc.h>
#include <inc/error.h>
#include <kern/mem/kheap.h>
#include <kern/conc/kspinlock.h>
#include <kern/conc/channel.h>
#include <kern/proc/user_environment.h>
#include <kern/cpu/cpu.h>

//==================================================================================//
//============================== GIVEN FUNCTIONS ===================================//
//==================================================================================//
/******************************************************************************/
//TODO: [PROJECT'26.IM#5] IPC#2 - [0] GIVEN FUNCTIONS
//=============================
// [1] Allocate MailboxHandle:
//=============================
//Allocate MailboxHandle object from the local storage of the given env
//Return:
//	a) if found: new MailboxHandle object
//	b) else: NULL
struct MailboxHandle* allocate_mailbox_handle(struct Env* e)
{
	struct MailboxHandle* handle = LIST_FIRST(&(e->__fmbhl__));
	if (handle == NULL) return NULL;
	LIST_REMOVE(&(e->__fmbhl__), handle);
	return handle;
}
//===========================
// [2] Free MailboxHandle:
//===========================
//Free MailboxHandle object by adding it to the local storage of the given env
void free_mailbox_handle(struct Env* e, struct MailboxHandle* mailboxHandle)
{
	if (mailboxHandle == NULL) return ;
	memset(mailboxHandle, 0, sizeof(struct MailboxHandle));
	LIST_INSERT_HEAD(&(e->__fmbhl__), mailboxHandle);
}
/******************************************************************************/

//=====================================================================================//
//============================== REQUIRED FUNCTIONS ===================================//
//=====================================================================================//

/**********************/
/*Kernel IPC Functions*/
/**********************/
int ipc_create_env_mailbox(struct Env *e, uint32 mailboxSize)
{
    //TODO: [PROJECT'26.IM#4] IPC#1 - [2] ipc_create_env_mailbox
    //Your code is here
    //Comment the following line
    //warn("Not Implemented Yet!");
    //Note: this function already called in initialize_environment(...)

    /* allocate new mailbox? dynamic allocator
    void *alloc_block(uint32 requiredSize)
    initialize
    uint32 ownerID;                 //Env ID of the owner
    int msgsMaxCnt;                 //Mailbox capacity
    zeros and null -> memset()
    */
    
    //struct Mailbox *myMailbox;
    if(e == NULL) return E_BAD_ENV;
    if(mailboxSize == 0 || mailboxSize > MB_MAX_MESSAGES) return E_MB_INV_MSG;
    struct Mailbox *myMailbox = (struct Mailbox*)kmalloc(sizeof(struct Mailbox));
    if(myMailbox==NULL) return E_NO_MEM;
    memset(myMailbox, 0, sizeof(struct Mailbox)); 
    myMailbox->ownerID = e->env_id;
    myMailbox->msgsMaxCnt = mailboxSize;
    e->myMailBox = myMailbox;
    init_channel(&myMailbox->blockedReceivers, "blocked receivers");
    init_channel(&myMailbox->blockedSenders, "blocked senders");
    init_kspinlock(&myMailbox->lk, "mailbox lock");
    LIST_INIT(&(myMailbox->messages));
    
    return 0;
}
int ipc_delete_env_mailbox(struct Env *e)
{
    //TODO: [PROJECT'26.IM#4] IPC#1 - [3] ipc_delete_env_mailbox
    //Your code is here
    //Comment the following line
    //panic("ipc_delete_env_mailbox() is not implemented yet...!!");
    if (e == NULL)  return E_BAD_ENV;
    struct Mailbox *mb = e->myMailBox;
    if (mb == NULL) return E_MB_NOT_EXIST;
    acquire_kspinlock(&mb->lk);

    struct Message *msg;
    while ((msg = LIST_FIRST(&mb->messages)) != NULL)
    {
        LIST_REMOVE(&mb->messages, msg);
        kfree(msg);
    }
    mb->msgsCnt = 0;
    struct Env *sender;
    LIST_FOREACH(sender, &mb->blockedSenders.queue, Env)
    {   
        if (sender->myMailBox == NULL || sender->myMailBox == mb)  continue;
        struct Message *m = (struct Message *)kmalloc(sizeof(struct Message));
        if (m == NULL)  continue;

        memset(m, 0, sizeof(struct Message));
        m->type = MSG_SEND_INV_MB;
        m->receiverID = sender->env_id;
        m->senderID = e->env_id;

        acquire_kspinlock(&sender->myMailBox->lk);
        LIST_INSERT_TAIL(&sender->myMailBox->messages, m);
        sender->myMailBox->msgsCnt++;
        wakeup_one(&sender->myMailBox->blockedSenders);
        release_kspinlock(&sender->myMailBox->lk);
    }

    wakeup_all(&mb->blockedSenders);
    release_kspinlock(&mb->lk);
    e->myMailBox = NULL;
    memset(mb, 0, sizeof(struct Mailbox));
    kfree(mb);

    return 0;
}
int ipc_get_mailbox(uint32 mailboxHandle, struct Mailbox **mb, uint8 connectType)
{
	//TODO: [PROJECT'26.IM#5] IPC#2 - [5] ipc_get_mailbox
	//Your code is here
	//Comment the following line
	panic("ipc_get_mailbox() is not implemented yet...!!");

	/* Get a pointer to the mailbox object using the info from the given handle
	 * "mb" is a return param (passed by reference)
	 */
}

/*************************/
/*Kernel IPC System Calls*/
/*************************/
int sys_ipc_send(uint32 destMailboxHandle, struct Message *msg)
{
    //TODO: [PROJECT'26.IM#4] IPC#1 - [5] sys_ipc_send
    //Your code is here
    //Comment the following line
    //panic("sys_ipc_send() is not implemented yet...!!");
    if (msg == NULL) return E_MB_INV_REQUEST;
    if ((uint32)msg >= USER_TOP) env_exit();
    struct Mailbox *mb = NULL;

    if (destMailboxHandle == 0)
    {   struct Env *destinationenv = NULL;
        int ret = envid2env(msg->receiverID, &destinationenv, 0);
        if (ret != 0 || destinationenv == NULL) return E_BAD_ENV;
        mb = destinationenv->myMailBox;
        if (mb == NULL) return E_MB_NOT_EXIST;
    }else{
        int ret = ipc_get_mailbox(destMailboxHandle, &mb, MB_SENDER); 
        if (ret < 0 ) return ret;
        if (mb == NULL) return E_MB_NOT_EXIST;  
       
    }
    acquire_kspinlock(&(mb->lk));
    while (mb->msgsCnt >= mb->msgsMaxCnt)   sleep(&(mb->blockedSenders), &(mb->lk));
    struct Message *kern_msg = kmalloc(sizeof(struct Message));

    if (kern_msg == NULL){
        release_kspinlock(&(mb->lk));
        return E_NO_MEM;
    }
    kern_msg->type = msg->type;
    kern_msg->senderID = msg->senderID;
    kern_msg->receiverID = msg->receiverID;
    kern_msg->length = msg->length;
    if (msg->type == MSG_DATA && msg->length > 0
         && msg->length <= MSG_MAX_SIZE)
        memcpy(kern_msg->data, msg->data, msg->length);
    if (msg->type == MSG_DATA && msg->length > MSG_MAX_SIZE)    return E_MB_INV_MSG;
    LIST_INSERT_TAIL(&(mb->messages), kern_msg);
    mb->msgsCnt++;
    wakeup_one(&(mb->blockedReceivers));
    release_kspinlock(&(mb->lk));
    return 0;
}

int sys_ipc_receive(uint32 srcMailboxHandle, struct Message *msg)
{
    //TODO: [PROJECT'26.IM#4] IPC#1 - [7] sys_ipc_receive
    //Your code is here
    //Comment the following line
    //panic("sys_ipc_receive() is not implemented yet...!!");

    if (msg == NULL) return E_MB_INV_REQUEST;
    if ((uint32)msg >= USER_TOP) env_exit();
    struct Env *env = get_cpu_proc();
    if (env == NULL)    return E_BAD_ENV;
    struct Mailbox *mb;
    if (srcMailboxHandle == 0){
        struct Env *sourceenv = NULL;
        int ret = envid2env(msg->senderID, &sourceenv, 0);
        if (ret != 0 || sourceenv == NULL) return E_BAD_ENV;
        mb = sourceenv->myMailBox;
        if (mb == NULL)     return E_MB_NOT_EXIST;
    }else{
        int ret = ipc_get_mailbox(srcMailboxHandle, &mb, MB_RECEIVER);
        if (ret < 0 )  return ret;
        if (mb == NULL) return E_MB_NOT_EXIST;
    }
    acquire_kspinlock(&mb->lk);
    while (mb->msgsCnt == 0)    sleep(&mb->blockedReceivers, &mb->lk);
    struct Message *m = LIST_FIRST(&mb->messages);
    if (m == NULL)
    {
        release_kspinlock(&mb->lk);
        return E_MB_OPER_FAILED;
    }
    LIST_REMOVE(&mb->messages, m);
    mb->msgsCnt--;
    msg->receiverID = m->receiverID;
    msg->senderID = m->senderID;
    msg->type = m->type;
    msg->length = m->length;
    if (m->type == MSG_DATA && m->length > 0 
        && m->length <= MSG_MAX_SIZE)
        memcpy(msg->data, m->data, m->length);
    else    msg->length = 0;
    kfree(m);
    if(mb->msgsCnt == 0) wakeup_all(&mb->blockedSenders);
    else   wakeup_one(&mb->blockedSenders);
    release_kspinlock(&mb->lk);

    return 0;
}

int sys_ipc_create_mailbox(char *mailboxName)
{
	//TODO: [PROJECT'26.IM#5] IPC#2 - [1] sys_ipc_create_mailbox
	//Your code is here
	//Comment the following line
	panic("sys_ipc_create_mailbox() is not implemented yet...!!");
}

int sys_ipc_delete_mailbox(uint32 mailboxHandle)
{
	struct Env *env = get_cpu_proc();
	struct Mailbox *mb = NULL;
	struct MailboxHandle *handle;
	int ret;

	if (env == NULL) return E_BAD_ENV;
	ret = ipc_get_mailbox(mailboxHandle, &mb, MB_OWNER);
	if (ret < 0) return ret;
	if (mb == NULL) return E_MB_NOT_EXIST;

	/* A mailbox cannot be deleted while other environments are connected. */
	for (int i = 0; i < MB_MAX_SENDERS; i++)
		if (mb->senders[i] != 0) return E_MB_ENV_CONNECTED;
	for (int i = 0; i < MB_MAX_RECEIVERS; i++)
		if (mb->receivers[i] != 0) return E_MB_ENV_CONNECTED;

	acquire_kspinlock(&env->mailboxHandles.handleslock);
	handle = LIST_FIRST(&env->mailboxHandles.mailbox_handles_list);
	while (handle != NULL && handle->mailboxVA != mailboxHandle)
        handle = LIST_NEXT(handle);
	if (handle == NULL)
	{
		release_kspinlock(&env->mailboxHandles.handleslock);
		return E_MB_NOT_EXIST;
	}
	LIST_REMOVE(&env->mailboxHandles.mailbox_handles_list, handle);
	free_mailbox_handle(env, handle);
	release_kspinlock(&env->mailboxHandles.handleslock);

	acquire_kspinlock(&mb->lk);
	struct Message *msg;
	while ((msg = LIST_FIRST(&mb->messages)) != NULL)
	{
		LIST_REMOVE(&mb->messages, msg);
		kfree(msg);
	}
	LIST_REMOVE(&mailbox_list, mb);
	release_kspinlock(&mb->lk);
	memset(mb, 0, sizeof(struct Mailbox));
	kfree(mb);
	return 0;
}

int sys_ipc_connect(uint32 ownerID, char *mailboxName, uint8 connectType)
{
	//TODO: [PROJECT'26.IM#5] IPC#2 - [3] sys_ipc_connect
	//Your code is here
	//Comment the following line
	panic("sys_ipc_connect() is not implemented yet...!!");
}

int sys_ipc_disconnect(uint32 mailboxHandle)
{
	//TODO: [PROJECT'26.IM#5] IPC#2 - [4] sys_ipc_disconnect
	//Your code is here
	//Comment the following line
	panic("sys_ipc_disconnect() is not implemented yet...!!");
}

int sys_ipc_broadcast(uint32 destMailboxHandle, struct Message *msg)
{
	//TODO: [PROJECT'26.IM#5] IPC#2 - [7] sys_ipc_broadcast
	//Your code is here
	//Comment the following line
	panic("sys_ipc_broadcast() is not implemented yet...!!");
}
