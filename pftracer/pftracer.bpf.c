// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/* Copyright (c) 2020 Facebook */
#include <linux/bpf.h>
#include <linux/types.h>

#include "bpf/bpf_helpers.h"

char LICENSE[] SEC("license") = "Dual BSD/GPL";

#define MAX_RB_ENTRIES 1024 * 1024 /* 1MB */
#define mask_page_address(addr) ((addr) &0x0000fffffffff000UL)

const volatile int target_pid = 0;
const volatile long wakeup_rb_size = 0;

const volatile long unsigned int page_address_start = 0;
const volatile long unsigned int page_address_end = 0;

const volatile long unsigned long write_page_address = 0;

struct trace_entry {
    short unsigned int type;
    unsigned char flags;
    unsigned char preempt_count;
    int pid;
};

struct trace_event_raw_x86_exceptions {
    struct trace_entry ent;
    long unsigned int address;
    long unsigned int ip;
    long unsigned int error_code;
    char __data[0];
};

struct {
    __uint(type, BPF_MAP_TYPE_RINGBUF);
    __uint(max_entries, MAX_RB_ENTRIES);
} rb SEC(".maps");

static __always_inline long get_flags() {
    long sz;

    if (!wakeup_rb_size)
        return 0;

    sz = bpf_ringbuf_query(&rb, BPF_RB_AVAIL_DATA);
    return sz >= wakeup_rb_size ? BPF_RB_FORCE_WAKEUP : BPF_RB_NO_WAKEUP;
}

SEC("tp/exceptions/page_fault_user")
int handle_tp(struct trace_event_raw_x86_exceptions* ctx) {
    int pid = bpf_get_current_pid_tgid() >> 32;
    long unsigned int* page_address;

    if (pid != target_pid)
        return 0;
    if (ctx->address < page_address_start || ctx->address > page_address_end)
        return 0;

    page_address = bpf_ringbuf_reserve(&rb, sizeof(long unsigned int) * 2, 0);
    if (!page_address) {
        bpf_printk("Failed to reserve page_address\n");
        return 0;
    }

    page_address[0] = bpf_ktime_get_ns();
    page_address[1] = mask_page_address(ctx->address);
    page_address[1] |= (ctx->error_code & (1 << 1)) ? write_page_address : 0;
    bpf_ringbuf_submit(page_address, get_flags());

    return 0;
}
