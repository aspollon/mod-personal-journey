-- Personal Journey: where the people stand who ask something of you (a yellow "!") or wait for your word (a yellow "?").
-- On the world map a pin at the spot; on the minimap the same sign, at its edge while they are further off. Close by
-- the game's own sign on the minimap takes over. The realm sends the spots (addon prefix PJ: MARKS clears, MARK adds).

local ICON = { ["!"] = "Interface\\GossipFrame\\AvailableQuestIcon", ["?"] = "Interface\\GossipFrame\\ActiveQuestIcon" }
local NEAR = 70   -- yards: from here on the game shows the giver itself
-- half the width of what the minimap shows, in yards, by zoom step
local OUTDOORS = { [0] = 233.3, 200, 166.7, 133.3, 100, 66.7 }
local INDOORS = { [0] = 150, 120, 90, 60, 40, 25 }

local marks = {}          -- { kind, who, what, areas = { [map id] = { x, y, w, h } } }
local mapPins, miniPins = {}, {}

local function Tip(self)
  local m = self.mark
  if not m then return end
  GameTooltip:SetOwner(self, "ANCHOR_RIGHT")
  GameTooltip:AddLine(m.who ~= "" and m.who or "Personal Journey", 1, 0.82, 0)
  if m.what ~= "" then GameTooltip:AddLine(m.what, 1, 1, 1) end
  GameTooltip:AddLine(m.kind == "!" and "has something to ask of you" or "waits for your word", 0.7, 0.7, 0.7)
  if self.yards then GameTooltip:AddLine(string.format("%d yards", self.yards), 0.7, 0.7, 0.7) end
  GameTooltip:Show()
end
local function NoTip() GameTooltip:Hide() end

local function Pin(list, i, parent, size)
  local f = list[i]
  if not f then
    f = CreateFrame("Frame", nil, parent)
    f:SetWidth(size) f:SetHeight(size)
    f.icon = f:CreateTexture(nil, "OVERLAY")
    f.icon:SetAllPoints(f)
    f:EnableMouse(true)
    f:SetScript("OnEnter", Tip)
    f:SetScript("OnLeave", NoTip)
    f:Hide()
    list[i] = f
  end
  return f
end

local function HideFrom(list, i)
  for k = i, #list do list[k].mark = nil list[k]:Hide() end
end

-- the map the client has open; its own numbers count one higher than the realm's
local function Area()
  local id = GetCurrentMapAreaID and GetCurrentMapAreaID()
  return id and id - 1
end

local function DrawMap()
  local n = 0
  local on = WorldMapDetailFrame
  if on and WorldMapFrame:IsShown() then
    local id, w, h = Area(), on:GetWidth(), on:GetHeight()
    -- the client marks a finished task's turn-in itself while its quest objectives are shown on the map
    local own = GetCVarBool and GetCVarBool("questPOI")
    for _, m in ipairs(marks) do
      local a = m.areas[id]
      if a and a.x >= 0 and a.x <= 1 and a.y >= 0 and a.y <= 1 and not (m.kind == "?" and own) then
        n = n + 1
        local f = Pin(mapPins, n, WorldMapButton or on, 26)
        f.mark = m
        f.icon:SetTexture(ICON[m.kind])
        f:SetFrameLevel((WorldMapButton or on):GetFrameLevel() + 12)
        f:ClearAllPoints()
        f:SetPoint("CENTER", on, "TOPLEFT", a.x * w, -a.y * h)
        f:Show()
      end
    end
  end
  HideFrom(mapPins, n + 1)
end

local asked = 0
local function DrawMini()
  if #marks == 0 then return HideFrom(miniPins, 1) end
  local id = Area()
  local px, py = GetPlayerMapPosition("player")
  local here = false
  for _, m in ipairs(marks) do here = here or (m.areas[id] ~= nil) end
  if not here or (px == 0 and py == 0) then
    if WorldMapFrame and WorldMapFrame:IsShown() then return end   -- another land is being looked at: leave them be
    -- the client still has an old map open: the one we stand in, now and then
    if not InCombatLockdown() and GetTime() - asked > 3 then asked = GetTime() SetMapToCurrentZone() end
    return HideFrom(miniPins, 1)
  end
  local reach = (IsIndoors and IsIndoors() and INDOORS or OUTDOORS)[Minimap:GetZoom()] or 233.3
  local half = Minimap:GetWidth() / 2
  local rim = half - 6
  local square = GetMinimapShape and GetMinimapShape() == "SQUARE"
  local turn = GetCVar("rotateMinimap") == "1" and GetPlayerFacing and GetPlayerFacing() or nil
  local n = 0
  for _, m in ipairs(marks) do
    local a = m.areas[id]
    if a then
      local dx, dy = (a.x - px) * a.w, (py - a.y) * a.h   -- yards east and north
      local yards = math.sqrt(dx * dx + dy * dy)
      if yards > NEAR then
        if turn then
          local c, s = math.cos(turn), math.sin(turn)
          dx, dy = dx * c + dy * s, dy * c - dx * s
        end
        local x, y = dx / reach * half, dy / reach * half
        local far = square and math.max(math.abs(x), math.abs(y)) or math.sqrt(x * x + y * y)
        local out = far > rim
        if out then x, y = x * rim / far, y * rim / far end
        n = n + 1
        local f = Pin(miniPins, n, Minimap, 16)
        f.mark, f.yards = m, yards
        f.icon:SetTexture(ICON[m.kind])
        f:SetAlpha(out and 0.85 or 1)
        f:SetFrameLevel(Minimap:GetFrameLevel() + 6)
        f:ClearAllPoints()
        f:SetPoint("CENTER", Minimap, "CENTER", x, y)
        f:Show()
      end
    end
  end
  HideFrom(miniPins, n + 1)
end

local function Read(msg)
  local kind, who, what, areas = msg:match("^MARK\t([!?])\t([^\t]*)\t([^\t]*)\t(.+)$")
  if not kind then return end
  local m = { kind = kind, who = who, what = what, areas = {} }
  for id, x, y, w, h in areas:gmatch("(%d+):(%-?[%d%.]+):(%-?[%d%.]+):(%d+):(%d+)") do
    m.areas[tonumber(id)] = { x = tonumber(x), y = tonumber(y), w = tonumber(w), h = tonumber(h) }
  end
  marks[#marks + 1] = m
end

local ev = CreateFrame("Frame")
ev:RegisterEvent("CHAT_MSG_ADDON")
ev:RegisterEvent("WORLD_MAP_UPDATE")
ev:SetScript("OnEvent", function(_, event, prefix, msg, _, sender)
  if event == "WORLD_MAP_UPDATE" then return DrawMap() end
  if prefix ~= "PJ" or sender ~= UnitName("player") then return end
  if msg == "MARKS" or msg == "OFF" then marks = {}
  elseif msg:sub(1, 5) == "MARK\t" then Read(msg)
  else return end
  DrawMap() DrawMini()
end)
local wait = 0
ev:SetScript("OnUpdate", function(_, e)
  wait = wait + e
  if wait < 0.1 then return end
  wait = 0
  DrawMini()
end)
if WorldMapFrame then WorldMapFrame:HookScript("OnShow", DrawMap) end
