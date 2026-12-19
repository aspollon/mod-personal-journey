-- Personal Journey: one button that turns the server's .journey on and off.
local PREFIX = "PJ"
local on = nil   -- unknown until the server says

local b = CreateFrame("Button", "PersonalJourneyButton", UIParent)
b:SetSize(36, 36)
b:SetFrameStrata("MEDIUM")
b:SetMovable(true)
b:SetClampedToScreen(true)
b:RegisterForDrag("LeftButton")
b:RegisterForClicks("LeftButtonUp")

local icon = b:CreateTexture(nil, "ARTWORK")
icon:SetTexture("Interface\\Icons\\INV_Misc_Map_01")
icon:SetTexCoord(0.07, 0.93, 0.07, 0.93)
icon:SetPoint("TOPLEFT", 3, -3)
icon:SetPoint("BOTTOMRIGHT", -3, 3)

local border = b:CreateTexture(nil, "OVERLAY")
border:SetTexture("Interface\\Buttons\\UI-Quickslot2")
border:SetPoint("TOPLEFT", -12, 12)
border:SetPoint("BOTTOMRIGHT", 12, -12)

local glow = b:CreateTexture(nil, "OVERLAY")
glow:SetTexture("Interface\\Buttons\\CheckButtonHilight")
glow:SetBlendMode("ADD")
glow:SetAllPoints(icon)

b:SetHighlightTexture("Interface\\Buttons\\ButtonHilight-Square", "ADD")

local function Show()
  icon:SetDesaturated(on ~= true)
  icon:SetVertexColor(on and 1 or 0.6, on and 1 or 0.6, on and 1 or 0.6)
  if on then glow:Show() else glow:Hide() end
end

local function Place()
  b:ClearAllPoints()
  local p = PersonalJourneyDB and PersonalJourneyDB.pos
  if p then b:SetPoint(p[1], UIParent, p[1], p[2], p[3])
  else b:SetPoint("TOPRIGHT", Minimap, "BOTTOMLEFT", 6, -6) end
end

local function Command(arg)
  SendChatMessage(".journey " .. arg, "SAY")
end

b:SetScript("OnClick", function()
  Command(on and "off" or "on")
end)
b:SetScript("OnDragStart", function(self) if IsShiftKeyDown() then self:StartMoving() end end)
b:SetScript("OnDragStop", function(self)
  self:StopMovingOrSizing()
  local point, _, _, x, y = self:GetPoint()
  PersonalJourneyDB = PersonalJourneyDB or {}
  PersonalJourneyDB.pos = { point, x, y }
end)
b:SetScript("OnEnter", function(self)
  GameTooltip:SetOwner(self, "ANCHOR_LEFT")
  GameTooltip:AddLine("Personal Journey")
  if on == nil then GameTooltip:AddLine("Waiting for the realm...", 0.7, 0.7, 0.7)
  elseif on then GameTooltip:AddLine("On: people near you write tasks for you.", 0.4, 1, 0.4)
  else GameTooltip:AddLine("Off: the usual quests.", 1, 0.8, 0.4) end
  GameTooltip:AddLine("Click to turn it " .. (on and "off" or "on") .. ".", 1, 1, 1)
  GameTooltip:AddLine("Shift-drag to move.", 0.7, 0.7, 0.7)
  GameTooltip:Show()
end)
b:SetScript("OnLeave", function() GameTooltip:Hide() end)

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
    on = (msg == "ON")
    b:Show(); Show()
  end
end)
