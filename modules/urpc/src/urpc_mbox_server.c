/*
 * Modified by EA5JQP (2026) for the CSK6 c62 board port;
 * see the git history of this repository for the changes.
 */
/*
 * urpc_server_eth_udp.c
 *
 *  Created on: Jan 30, 2016
 *      Author: rob
 */

#include <errno.h>
#include <string.h>
#include <xtensa/config/core.h>
#include "xos.h"
#include "xos_timer.h"
#include <xtensa/xtutil.h>
//#include "FreeRTOS.h"
//#include "queue.h"
//#include "semphr.h"
#include "Driver_MBX.h"
#include "urpc.h"
#include "urpc_mbox.h"
#include "urpc_mbox_server.h"
#include "urpc_server.h"

static void ping_handler(urpc_frame* frame);
static urpc_server_stub URPC_MBOX_SERVER_STUB;
//static SemaphoreHandle_t send_sema;
XOS_MSGQ_ALLOC(send_sema, 1, sizeof(uint32_t));
static uint8_t state = 0;
static volatile uint8_t s_ap_lost;	/* see urpc_mbox_send_server() */
static volatile uint32_t s_withdrawn;
static urpc_handle rpc_ep0_handles[] = {
		{NULL, URPC_FLAG_RESPONSE | URPC_FLAG_ASYNC, URPC_DESC("id0")},
		{ping_handler, URPC_FLAG_RESPONSE | URPC_FLAG_SYNC, URPC_DESC("ping")}
      };

static int8_t mbox_cb(uint32_t event, uint32_t param)
{
//	BaseType_t resch;
	int8_t ret = 0;
	switch(event) {
	case CSK_MBX_EVENT_RECEIVE_COMPLETE:
		s_ap_lost = 0;	/* the AP talks to us: it is alive (again) */
		ret = _urpc_recv_notify_server((urpc_server_stub *)&URPC_MBOX_SERVER_STUB, URPC_CONN_SERVER, param);
		break;
	case CSK_MBX_EVENT_SEND_COMPLETE:
//		xSemaphoreTakeFromISR(send_sema, NULL);
		/* never block in the ISR: the token may have been released by a
		 * send timeout already (see urpc_mbox_send_server) */
		if (!xos_msgq_empty(send_sema))
			xos_msgq_get(send_sema, &param);
		break;
	default:
//		CLOGD("rx err\n");
		break;
	}
	return ret;
}

/*
 * c62 port: survive an AP reboot while the CP runs.
 *
 * Each send waits until the AP has read the previous message (send_sema, one
 * slot). When the AP reboots (power-off on the C62 is a reset, and so is every
 * J-Link flash), one CP->AP message stays unread in the mailbox. The rebooting
 * AP enables its mailbox interrupt (urpc ap_zephyr install_mbx_isr, POST_KERNEL
 * 0) long before it reloads the CP or registers a handler, so that stale
 * message lands in Default_Handler and the AP hangs until a power cycle.
 *
 * So: if the AP has not read a message within URPC_MBOX_SEND_TIMEOUT_MS, the
 * message is withdrawn and later sends are dropped (reported as sent) until
 * the AP sends something again. A rebooted AP never does: it reloads the CP.
 * A merely slow AP loses one message, which the LSF streams tolerate (their
 * consumers and producers re-read the shared indices).
 */
#define URPC_MBOX_SEND_TIMEOUT_MS   20

uint32_t urpc_mbox_server_withdrawn(void)
{
	return s_withdrawn | (s_ap_lost ? 0x80000000u : 0);
}

int8_t urpc_mbox_send_server(urpc_connection* s_conn, uint8_t* buf, uint16_t chn)
{
//	xSemaphoreGive(send_sema);
	uint32_t tmp = 0, pending = 0, ps;

	if (s_ap_lost)
		return URPC_SUCCESS;

	if (xos_msgq_put_timeout(send_sema, &tmp,
				 xos_msecs_to_cycles(URPC_MBOX_SEND_TIMEOUT_MS)) != XOS_OK) {
		ps = xos_disable_interrupts();
		MBX_Control(s_conn, CSK_MBX_CP_CTRL_GET_TX, &pending);
		if (pending) {
			MBX_Control(s_conn, CSK_MBX_CP_CTRL_WITHDRAW, NULL);
			s_ap_lost = 1;
			s_withdrawn++;
		}
		/* that message will never be acknowledged: release its token */
		if (!xos_msgq_empty(send_sema))
			xos_msgq_get(send_sema, &tmp);
		xos_restore_interrupts(ps);
		if (s_ap_lost)
			return URPC_SUCCESS;
		/* the AP had read it, the acknowledgement was just late: go on */
		xos_msgq_put(send_sema, &tmp);
	}
	return urpc_mbox_send(s_conn, buf, chn);
}

static void ping_handler(urpc_frame* frame)
{
	uint8_t id;

	if(frame->header.flags & URPC_FLAG_SYNC) {
		//response
		state = URPC_STATE_CONN;
		id = frame->rpc.dst_id;
		frame->rpc.dst_id = frame->rpc.src_id;
		frame->rpc.src_id = id;
		urpc_send_sync_server(&URPC_MBOX_SERVER_STUB, frame);
	} else {
		//error
		state = 0;
	}

}

urpc_server_stub* urpc_mbox_get_server_stub(void)
{
    return &URPC_MBOX_SERVER_STUB;
}

int8_t urpc_mbox_init_server(urpc_server* server, urpc_endpoint* s_endpoint)
{
	state = 0;
//    send_sema = xSemaphoreCreateBinary();
	xos_msgq_create(send_sema, 1, sizeof(uint32_t), XOS_MSGQ_WAIT_PRIORITY);
    //attach end point 0 handers
    s_endpoint[0].handles = rpc_ep0_handles;
    s_endpoint[0].handles_cnt = sizeof(rpc_ep0_handles)/sizeof(urpc_handle);
    MBX_Initialize(URPC_CONN_SERVER, mbox_cb);

    return URPC_SUCCESS;
}

int8_t urpc_mbox_accept(urpc_server* server, urpc_connection* conn, urpc_frame* frame)
{
    if(state) {
    	return URPC_SUCCESS;
    } else {
    	return URPC_ERROR;
    }
}

int8_t urpc_mbox_peek_server(urpc_connection* s_conn, uint8_t* buf, uint16_t chn)
{
	uint32_t arg, ps;

//	taskENTER_CRITICAL();
	ps  = xos_disable_interrupts();
	MBX_Control(s_conn, CSK_MBX_CP_CTRL_GET_RX, &arg);
	if(!arg) {
		// receive next
		MBX_Receive(s_conn, buf, chn);
		MBX_Control(s_conn, CSK_MBX_CP_CTRL_NOTIFY, NULL);
	}
//	taskEXIT_CRITICAL();
	xos_restore_interrupts(ps);
    return URPC_SUCCESS;
}

/* Note that this would be PROGMEM for embedded platformds */
static urpc_server_stub URPC_MBOX_SERVER_STUB = {
    ._send       = &urpc_mbox_send_server,
    ._peek       = &urpc_mbox_peek_server,
    ._recv       = &urpc_mbox_recv,
    .init_server = &urpc_mbox_init_server,
    .accept      = &urpc_mbox_accept,
};
