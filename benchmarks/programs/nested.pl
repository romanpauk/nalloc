#
# This file is part of nalloc project <https://github.com/romanpauk/nalloc>
#
# See LICENSE for license and copyright information
# SPDX-License-Identifier: MIT
#

my %h; my @a;
for my $i (1..400000) {
  push @{$h{"k".($i % 5000)}}, { id => $i, name => "n$i", tags => ["a$i","b$i"] };
  push @a, "str$i" x (1 + $i % 5);
}
my $n = 0; for my $k (keys %h) { $n += scalar @{$h{$k}} }
@a = sort @a; print "$n ", scalar @a, "\n";
