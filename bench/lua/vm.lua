-- Interpreter speed. Build examples/lua_cli and pass this file as the
-- script. The first argument divides every size (default 1), the second is
-- the number of rounds (default 5). Prints the best round in CPU ms.
local scale = tonumber(arg[1] or "1")
local rounds = tonumber(arg[2] or "5")

local function fib(n) if n < 2 then return n end return fib(n - 1) + fib(n - 2) end

local function calls(n)
  local c = 0
  for i = 1, n do c = c + fib(20) end
  assert(c == n * 6765)
end

local function loop(n)
  local s = 0
  for i = 1, n do s = s + i % 7 end
end

-- What a server script does for one event.
local function events(n)
  local c = 0
  for i = 1, n do
    local e = {player = "user" .. i, host = "play.example.net", tags = {"a", "b"}}
    local p = e.player:sub(1, 4)
    if e.host:find("example", 1, true) then c = c + #e.tags end
    if p == "user" then c = c + 1 end
  end
  assert(c == 3 * n)
end

local Point = {}
Point.__index = Point
function Point:move(d) self.x = self.x + d; return self end

local function objects(n)
  local p = setmetatable({x = 0}, Point)
  for i = 1, n do p:move(1) end
  assert(p.x == n)
end

local function arrays(n)
  local t = {}
  for i = 1, n do t[i] = i end
  local s = 0
  for _, v in ipairs(t) do s = s + v end
  for i = 1, #t do s = s - t[i] end
  assert(s == 0)
end

local function closures(n)
  local s = 0
  for i = 1, n do
    local f = function(x) return x + i end
    s = s + select(2, pcall(f, 1))
  end
end

local function strings(n)
  local t = {}
  for i = 1, n do t[#t + 1] = string.format("%d:%s", i, i % 10) end
  assert(#table.concat(t, ",") > n)
  local c = 0
  for w in table.concat(t, ","):gmatch("%d+:") do c = c + 1 end
  assert(c == n)
end

local function sorting(n)
  local t, x = {}, 42
  for i = 1, n do x = (x * 1103515245 + 12345) % 2147483648; t[i] = x end
  table.sort(t, function(a, b) return a < b end)
  for i = 2, n do assert(t[i - 1] <= t[i]) end
end

local function measure(name, f, n)
  n = n // scale
  local best = math.huge
  for _ = 1, rounds do
    collectgarbage()
    local start = os.clock()
    f(n)
    best = math.min(best, os.clock() - start)
  end
  print(string.format("%-10s %9d %10.2f ms", name, n, best * 1000))
end

measure("fib(20)", calls, 30)
measure("loop", loop, 3000000)
measure("events", events, 100000)
measure("methods", objects, 1000000)
measure("arrays", arrays, 300000)
measure("closures", closures, 200000)
measure("strings", strings, 50000)
measure("sort", sorting, 30000)
