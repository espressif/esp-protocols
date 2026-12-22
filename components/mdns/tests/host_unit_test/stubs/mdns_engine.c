/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include "mdns.h"
#include "mdns_private.h"
#include "mdns_querier.h"
#include "mdns_browser.h"
#include "mdns_send.h"
#include "mdns_responder.h"
#include "mdns_receive.h"
#include "mdns_mem_caps.h"
#include "mdns_netif.h"
#include "mdns_pcb.h"
#include "mdns_engine_test.h"

#define MAX_HELD_ACTIONS 8

static bool s_hold;
static mdns_action_t *s_held[MAX_HELD_ACTIONS];
static size_t s_held_count;

void mdns_test_engine_hold_system_events(bool hold)
{
    for (size_t i = 0; i < s_held_count; i++) {
        mdns_mem_free(s_held[i]);
    }
    s_held_count = 0;
    s_hold = hold;
}

static void run_system_event(const mdns_action_t *action)
{
    mdns_if_t mdns_if = action->data.sys_event.interface;
    mdns_event_actions_t event = action->data.sys_event.event_action;
    if (!mdns_priv_netif_is_action_current(action)) {
        return;
    }
    if (event & MDNS_EVENT_ENABLE_IP4) {
        mdns_priv_pcb_enable(mdns_if, MDNS_IP_PROTOCOL_V4);
    }
    if (event & MDNS_EVENT_ENABLE_IP6) {
        mdns_priv_pcb_enable(mdns_if, MDNS_IP_PROTOCOL_V6);
    }
    if (event & MDNS_EVENT_DISABLE_IP4) {
        mdns_priv_pcb_disable(mdns_if, MDNS_IP_PROTOCOL_V4);
    }
    if (event & MDNS_EVENT_DISABLE_IP6) {
        mdns_priv_pcb_disable(mdns_if, MDNS_IP_PROTOCOL_V6);
    }
}

size_t mdns_test_engine_run_held(void)
{
    size_t count = s_held_count;
    for (size_t i = 0; i < count; i++) {
        run_system_event(s_held[i]);
        mdns_mem_free(s_held[i]);
    }
    s_held_count = 0;
    return count;
}

static void execute_action(mdns_action_t *action)
{
    switch (action->type) {
    case ACTION_SYSTEM_EVENT:
        break;
    case ACTION_SEARCH_ADD:
    case ACTION_SEARCH_SEND:
    case ACTION_SEARCH_END:
        mdns_priv_query_action(action, ACTION_RUN);
        break;
    case ACTION_BROWSE_START:
    case ACTION_BROWSE_END:
        mdns_priv_browse_action(action, ACTION_RUN);
        break;

    case ACTION_TX_HANDLE:
        mdns_priv_send_action(action, ACTION_RUN);
        break;
    case ACTION_RX_HANDLE:
        mdns_priv_receive_action(action, ACTION_RUN);
        break;
    case ACTION_HOSTNAME_SET:
    case ACTION_INSTANCE_SET:
    case ACTION_DELEGATE_HOSTNAME_ADD:
    case ACTION_DELEGATE_HOSTNAME_SET_ADDR:
    case ACTION_DELEGATE_HOSTNAME_REMOVE:
        mdns_priv_responder_action(action, ACTION_RUN);
        break;
    default:
        break;
    }
    mdns_mem_free(action);
}

bool mdns_priv_queue_action(mdns_action_t *action)
{
    if (s_hold && action->type == ACTION_SYSTEM_EVENT) {
        if (s_held_count == MAX_HELD_ACTIONS) {
            return false;
        }
        s_held[s_held_count++] = action;
        return true;
    }
    execute_action(action);
    return true;
}

void mdns_priv_service_lock(void)
{
}

void mdns_priv_service_unlock(void)
{
}
