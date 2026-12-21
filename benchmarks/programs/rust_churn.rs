//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

use std::alloc::System;
use std::hint::black_box;

#[global_allocator]
static ALLOCATOR: System = System;

struct Entry {
    label: String,
    path: Box<str>,
    payload: Vec<u8>,
}

fn entry(id: u64) -> Entry {
    let n = id.wrapping_mul(0x9E3779B97F4A7C15);
    let len = match n >> 60 {
        0 => 1024 + (n as usize & 1023),
        1..=4 => 176 + (n as usize & 255),
        _ => 16 + (n as usize & 127),
    };
    Entry {
        label: format!("job-{id:08}-{}", n >> 32),
        path: format!("/project/{:08x}/chunks/{:08x}", n >> 32, n as u32).into_boxed_str(),
        payload: vec![(n as u8) | 1; len],
    }
}

fn main() {
    const LIVE: usize = 96 * 1024;
    const UPDATES: u64 = 750_000;
    let mut entries: Vec<_> = (0..LIVE as u64).map(entry).collect();
    let mut index = 0xC715_A43B_D173_AA19u64;
    let mut checksum = 0u64;
    for id in LIVE as u64..LIVE as u64 + UPDATES {
        index ^= index << 13;
        index ^= index >> 7;
        index ^= index << 17;
        let row = &mut entries[(index as usize) % LIVE];
        checksum += row.label.len() as u64
            + row.path.len() as u64
            + u64::from(row.payload[0])
            + row.payload.len() as u64;
        *row = entry(id);
    }
    black_box(&entries);
    println!("{checksum}");
}
