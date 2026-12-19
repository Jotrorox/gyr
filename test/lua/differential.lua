-- Stable results only. Compare these with the reference VM, including
-- rejected source, without comparing addresses, paths, or table order.
for _, source in ipairs{
  "global function t.a() end", "global function t:b() end",
  "global x; return missing", "global x; local _ENV={}; return x",
  "for i=1,3 do local function f() i=3 end end",
  "for k,v in pairs({}) do k=1 end", "for k,v in pairs({}) do v=1 end",
  "goto after; local x; ::after:: print(x)",
  "::l:: do ::l:: end", "local x <close> = nil; x=1",
} do
  print(source, type(load(source)))
end
local function limit() return 3, 10 end
for i=1,limit() do print(i, math.type(i)) end
for i="2",1,"-1" do print(i, math.type(i)) end
for i=1,"2.75" do print(i, math.type(i)) end
print(pcall(function() for i=1,2,nil do end end) and "bad" or "step rejected")
print(pcall(type))
print(pcall(type, nil))
print(pcall(tonumber))
print(pcall(math.abs, false))
print(pcall(string.len, {}))
print(pcall(rawget, {}))
print(select("#", pairs({})))
local t = setmetatable({}, {
  __len=function() return 3 end,
  __index=function(_, k) return k*2 end,
})
print(table.unpack(t))
debug.setmetatable(nil, {__add=function(a,b) return (a or 1)+(b or 2) end})
print(nil + 23, 10 + nil, nil + nil)
debug.setmetatable(nil, nil)
local co=coroutine.create(function()
  local guard <close> = setmetatable({}, {__close=function() coroutine.yield("close") end})
  return setmetatable({}, {__add=function() coroutine.yield("add"); return 42 end}) + 1
end)
for i=1,3 do print(coroutine.resume(co)) end
local function guard(n) return setmetatable({}, {__gc=function() print("gc", n) end}) end
collectgarbage("stop")
do local a,b = guard(1),guard(2) end
collectgarbage("collect")
for i=1,2000 do
  local f = assert(load("return "..i))
  assert(f()==i)
  if i%50==0 then collectgarbage() end
end
print("OK")
