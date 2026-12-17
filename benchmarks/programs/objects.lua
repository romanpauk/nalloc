--
-- This file is part of nalloc project <https://github.com/romanpauk/nalloc>
--
-- See LICENSE for license and copyright information
-- SPDX-License-Identifier: MIT
--

local t = {}
for i = 1, 300000 do
  t[i] = {id = i, name = "user" .. i, tags = {"a" .. (i % 17), "b" .. (i % 31)}, nested = {x = i, y = tostring(i * 3)}}
end
local by = {}
for _, o in ipairs(t) do by[o.name] = o end
local s = {}
for i = 1, 200000 do s[#s + 1] = string.format("%d:%s", i, by["user" .. i].nested.y) end
local joined = table.concat(s, ",")
local fns = {}
for i = 1, 200000 do local k = i; fns[i] = function() return k end end
local acc = 0
for i = 1, #fns do acc = acc + fns[i]() end
print(#joined, acc)
