-- Build examples/lua_cli and pass this file as the script. Each sample
-- runs after a full collection. CPU time excludes process startup.
local count = tonumber(arg[1] or "10000")
local function measure(name, mode, f)
  collectgarbage(mode)
  collectgarbage()
  local before = collectgarbage("count")
  local start = os.clock()
  local sum = f()
  local elapsed = os.clock() - start
  assert(sum == count * (count + 1) // 2)
  collectgarbage()
  local delta = collectgarbage("count") - before
  print(string.format("%-15s %-13s %d iterations %.6f CPU seconds %+.2f KiB retained",
                      name, mode, count, elapsed, delta))
end

local function reload()
  local n = 0
  for i = 1, count do
    local f = assert(load("local x=" .. i .. "; return function() return x end"))
    n = n + f()()
  end
  return n
end

local function churn()
  local a = {}
  for i = 1, 20000 do a[i] = i end
  collectgarbage()
  local n = 0
  for i = 1, count do
    local t = {i}
    t.self = t
    n = n + t.self[1]
    if i % 200 == 0 then collectgarbage("step", 256) end
  end
  assert(a[20000] == 20000)
  return n
end

for _, mode in ipairs({"incremental", "generational"}) do
  measure("reload", mode, reload)
  measure("table churn", mode, churn)
end
