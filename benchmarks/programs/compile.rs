//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

// Use distinct key types to instantiate the collection code for each module.
macro_rules! collection_modules {
    ($($module:ident),+) => {
        $(pub mod $module {
            use std::collections::{BTreeMap, HashMap, VecDeque};

            #[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord, Hash)]
            pub struct Key(pub String, pub u32);

            #[derive(Debug, Clone)]
            pub struct Row(pub Key, pub Vec<u64>);

            pub fn group(rows: Vec<Row>) -> BTreeMap<u32, VecDeque<(String, Vec<u64>)>> {
                let mut table = HashMap::<Key, Vec<u64>>::new();
                for Row(key, values) in rows {
                    table.entry(key).or_default().extend(values);
                }
                let mut output = BTreeMap::<u32, VecDeque<(String, Vec<u64>)>>::new();
                for (Key(name, bucket), mut values) in table {
                    values.sort_unstable();
                    output.entry(bucket).or_default().push_back((name, values));
                }
                output
            }
        })+
    };
}

collection_modules!(
    part_0, part_1, part_2, part_3, part_4, part_5, part_6, part_7,
    part_8, part_9, part_10, part_11, part_12, part_13, part_14, part_15
);
