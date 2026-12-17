<?php
//
// This file is part of nalloc project <https://github.com/romanpauk/nalloc>
//
// See LICENSE for license and copyright information
// SPDX-License-Identifier: MIT
//

$t = [];
for ($i = 0; $i < 300000; $i++) {
  $t[] = ['id' => $i, 'name' => "user$i", 'tags' => ["a" . ($i % 17), "b" . ($i % 31)], 'nested' => ['x' => $i, 'y' => (string)($i * 3)]];
}
$by = [];
foreach ($t as $o) { $by[$o['name']] = $o; }
$s = [];
for ($i = 0; $i < 200000; $i++) { $s[] = $i . ":" . $by["user$i"]['nested']['y']; }
echo strlen(implode(",", $s)), " ", count($by), "\n";
