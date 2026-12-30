-- Personal Journey: one button that turns the server's .journey on and off.
local PREFIX = "PJ"
local on = nil   -- unknown until the server says

-- a round button on the minimap ring, like the game's own ring buttons (skins that restyle them find it there)
local b = CreateFrame("Button", "PersonalJourneyMinimapButton", Minimap)
b:SetSize(31, 31)
b:SetFrameStrata("MEDIUM")
b:SetFrameLevel(Minimap:GetFrameLevel() + 8)
b:RegisterForDrag("LeftButton")
b:RegisterForClicks("LeftButtonUp")

local icon = b:CreateTexture("$parentIcon", "ARTWORK")
b.icon = icon   -- found by name, so UIs with round minimap buttons (Hearthbound) can ring it
icon:SetTexture("Interface\\Icons\\INV_Misc_Map_01")
icon:SetSize(20, 20)
icon:SetPoint("TOPLEFT", 7, -6)

local border = b:CreateTexture(nil, "OVERLAY")
border:SetTexture("Interface\\Minimap\\MiniMap-TrackingBorder")
border:SetSize(53, 53)
border:SetPoint("TOPLEFT")

local glow = b:CreateTexture(nil, "OVERLAY")
glow:SetTexture("Interface\\Buttons\\CheckButtonHilight")
glow:SetBlendMode("ADD")
glow:SetAllPoints(icon)

b:SetHighlightTexture("Interface\\Minimap\\UI-Minimap-ZoomButton-Highlight", "ADD")

local function Show()
  icon:SetDesaturated(on ~= true)
  icon:SetVertexColor(on and 1 or 0.6, on and 1 or 0.6, on and 1 or 0.6)
  if on then glow:Show() else glow:Hide() end
end

-- the angle on the ring, in degrees (0 = right, counter-clockwise); 250 sits low left, clear of the zone bar
local function Place()
  local a = math.rad((PersonalJourneyDB and PersonalJourneyDB.angle) or 250)
  local r = Minimap:GetWidth() / 2 + 8
  b:ClearAllPoints()
  b:SetPoint("CENTER", Minimap, "CENTER", math.cos(a) * r, math.sin(a) * r)
end

local function Command(arg)
  SendChatMessage(".journey " .. arg, "SAY")
end

b:SetScript("OnClick", function()
  Command(on and "off" or "on")
end)
-- shift-drag slides it round the ring
local function Follow()
  local mx, my = Minimap:GetCenter()
  local cx, cy = GetCursorPosition()
  local s = Minimap:GetEffectiveScale()
  PersonalJourneyDB = PersonalJourneyDB or {}
  PersonalJourneyDB.angle = math.deg(math.atan2(cy / s - my, cx / s - mx)) % 360
  Place()
end
b:SetScript("OnDragStart", function(self) if IsShiftKeyDown() then self:SetScript("OnUpdate", Follow) end end)
b:SetScript("OnDragStop", function(self) self:SetScript("OnUpdate", nil) end)
b:SetScript("OnEnter", function(self)
  GameTooltip:SetOwner(self, "ANCHOR_LEFT")
  GameTooltip:AddLine("Personal Journey")
  if on == nil then GameTooltip:AddLine("Waiting for the realm...", 0.7, 0.7, 0.7)
  elseif on then GameTooltip:AddLine("On: people near you write tasks for you.", 0.4, 1, 0.4)
  else GameTooltip:AddLine("Off: the usual quests.", 1, 0.8, 0.4) end
  GameTooltip:AddLine("Click to turn it " .. (on and "off" or "on") .. ".", 1, 1, 1)
  GameTooltip:AddLine("Shift-drag to slide it round the map.", 0.7, 0.7, 0.7)
  GameTooltip:Show()
end)
b:SetScript("OnLeave", function() GameTooltip:Hide() end)

-- Decline in the quest window turns a journey task down for good: the giver thinks of another kind of task
if QuestFrameDeclineButton then
  -- the title tells the realm which: a favour on offer, or the saga's task
  QuestFrameDeclineButton:HookScript("OnClick", function() if on then Command("decline " .. (GetTitleText() or "")) end end)
end

-- The quest log's headers for journey tasks: the saga's under "Epic", favours under "Reputation" (sorts the client
-- has); shown as "Saga" and "Favours". The saga's tasks are the realm's own, so no other quest is renamed while on.
local HEADS = { Epic = "Saga", Episch = "Saga", Reputation = "Favours", Ruf = "Gefallen" }
local function NameHeads()
  if not on then return end
  local buttons = QuestLogScrollFrame and QuestLogScrollFrame.buttons
  if not buttons then   -- an older quest log: numbered rows
    buttons = {}
    for i = 1, QUESTS_DISPLAYED or 6 do buttons[i] = _G["QuestLogTitle" .. i] end
  end
  for _, button in ipairs(buttons) do
    local id = button and button:IsShown() and button:GetID()
    if id and id > 0 then
      local title, _, _, _, isHeader = GetQuestLogTitle(id)
      if isHeader and title and HEADS[title] then
        button:SetText(HEADS[title])
        -- the row was sized for the old word ("Epic"): sized again, or "Saga" shows as "Sa..."
        if QuestLogTitleButton_Resize then
          QuestLogTitleButton_Resize(button)
        else
          local fs = button:GetFontString()
          if fs then fs:SetWidth(fs:GetStringWidth() + 8) end
        end
      end
    end
  end
end
if QuestLog_Update then hooksecurefunc("QuestLog_Update", NameHeads) end

-- Journey texts read aloud when the quest window opens, through Companion Voice, in the voice of the speaker's people
local titles, looks, speaking = {}, {}, false

local function Speak(text)
  local CV = CompanionVoice
  if not (CV and CV.preview and CV.voiceFor and text and text:find("%a")) then return end
  local name = UnitName("npc")
  if not name then return end
  local look, guid = looks[name], UnitGUID("npc")
  local race, sex
  if CV.npcInfo then                                      -- this very giver as the client sees it, then the realm's word
    race, sex = CV.npcInfo(name, guid, look)
  else
    local raw = look and look.race
    sex = look and look.sex or UnitSex("npc")
    if AFKUnitInfo and guid then
      local s, r = AFKUnitInfo(guid)
      if s == 2 or s == 3 then sex = s end
      raw = r or raw
    end
    race = raw and CV.raceVoice and CV.raceVoice(raw) or nil
  end
  local take, variant = CV.voiceFor(name, race, sex)
  if CV.heard then CV.heard("quest", name, guid, race, sex, take, variant) end
  if not take then return end
  if speaking and CV.stop then CV.stop() end
  CV.preview(take, variant, text)
  speaking = true
end

local voice = CreateFrame("Frame")
voice:RegisterEvent("QUEST_DETAIL")
voice:RegisterEvent("QUEST_PROGRESS")
voice:RegisterEvent("QUEST_COMPLETE")
voice:RegisterEvent("QUEST_FINISHED")
voice:SetScript("OnEvent", function(_, event)
  if event == "QUEST_FINISHED" then
    if speaking and CompanionVoice and CompanionVoice.stop then CompanionVoice.stop() end
    speaking = false
    return
  end
  if not titles[GetTitleText() or ""] then return end
  if event == "QUEST_DETAIL" then
    local objective = GetObjectiveText()
    Speak(GetQuestText() .. (objective and objective ~= "" and (" " .. objective) or ""))
  elseif event == "QUEST_PROGRESS" then Speak(GetProgressText())
  else Speak(GetRewardText()) end
end)

-- titles of honour the journey gave (\".journey title\"): shown under a hero's name in their tooltip
local heroTitles = {}
GameTooltip:HookScript("OnTooltipSetUnit", function(tip)
  local _, unit = tip:GetUnit()
  if not unit or not UnitIsPlayer(unit) then return end
  local t = heroTitles[UnitGUID(unit)]
  if t then tip:AddLine("<" .. t .. ">", 1, 0.82, 0) tip:Show() end
end)

-- CoA's "Quest Discovered!" boxes in the objectives: on a journey such a quest cannot be taken, so its box goes
local function NoOffers()
  if not (GetNumAutoQuestPopUps and GetAutoQuestPopUp and RemoveAutoQuestPopUp) then return end
  local gone
  for i = GetNumAutoQuestPopUps() or 0, 1, -1 do
    local id, kind = GetAutoQuestPopUp(i)
    if id and kind == "OFFER" then RemoveAutoQuestPopUp(id) gone = true end
  end
  if gone and WatchFrame_Update then pcall(WatchFrame_Update) end
end

local ev = CreateFrame("Frame")
ev:RegisterEvent("PLAYER_LOGIN")
ev:RegisterEvent("CHAT_MSG_ADDON")
ev:SetScript("OnEvent", function(_, event, prefix, msg, channel, sender)
  if event == "PLAYER_LOGIN" then
    Place(); Show()
    b:Hide()   -- shown once the realm answers, so it never sits there on a realm without the module
    local t = 0
    ev:SetScript("OnUpdate", function(self, e)
      t = t + e
      if t > 3 then self:SetScript("OnUpdate", nil); if on == nil then Command("sync") end end
    end)
  elseif prefix == PREFIX and sender == UnitName("player") then
    local pg, pt = msg:match("^PT\t([^\t]+)\t(.*)$")
    if pg then heroTitles[pg] = pt ~= "" and pt or nil; return end
    local title = msg:match("^TITLE\t(.+)$")
    if title then titles[title] = true; return end
    local name, race, sex = msg:match("^VOICE\t([^\t]+)\t(%a*)\t(%d)$")
    if name then looks[name] = { race = race ~= "" and race or nil, sex = tonumber(sex) }; return end
    if msg == "NOOFFERS" then NoOffers() return end
    if msg ~= "ON" and msg ~= "OFF" then return end   -- the other files' messages (journal, saga, letters)
    on = (msg == "ON")
    b:Show(); Show()
  end
end)
