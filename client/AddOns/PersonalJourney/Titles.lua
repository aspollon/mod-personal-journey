-- Titles of honour on the character window: a button with the borne one (next to Hide gear), a click lists
-- all the hero was given and sets one (.journey title n, no typing). The realm sends the list at login and whenever
-- it changes (HTB/HTI/HTE).
local PREFIX = "PJ"
local list, borne, incoming, heard = {}, "", nil, false

-- CoA (Ascension) has its own character window; AFK Hide Gear's button shows the way: a panel button on it
local parent = _G["AscensionCharacterFrame"] or _G["CharacterFrame"] or PaperDollFrame
local b = CreateFrame("Button", "PersonalJourneyTitleButton", parent, "UIPanelButtonTemplate")
b:SetSize(150, 22)
b:SetFrameStrata("DIALOG")
b:SetFrameLevel((parent:GetFrameLevel() or 1) + 30)
b:SetClampedToScreen(true)
b:SetMovable(true)
b:RegisterForDrag("LeftButton")
b:SetScript("OnDragStart", b.StartMoving)
b:SetScript("OnDragStop", function(self)
  self:StopMovingOrSizing()
  local x, y = self:GetLeft() - parent:GetLeft(), self:GetBottom() - parent:GetBottom()
  PersonalJourneyTitleDB = { x = x, y = y }
  self:ClearAllPoints()
  self:SetPoint("BOTTOMLEFT", parent, "BOTTOMLEFT", x, y)
end)
local placed
local function Place()
  if placed then return end
  placed = true
  b:ClearAllPoints()
  if PersonalJourneyTitleDB and PersonalJourneyTitleDB.x then
    b:SetPoint("BOTTOMLEFT", parent, "BOTTOMLEFT", PersonalJourneyTitleDB.x, PersonalJourneyTitleDB.y)
  elseif AFKHideGearButton then
    b:SetPoint("RIGHT", AFKHideGearButton, "LEFT", -6, 0)
  else
    b:SetPoint("BOTTOMRIGHT", parent, "BOTTOMRIGHT", -150, 110)
  end
end

local function Label()
  if #list == 0 then
    b:SetText("Titles: none yet")
  else
    b:SetText(borne ~= "" and ("<" .. borne .. ">") or "Titles of honour")
  end
  b:SetWidth(math.min(260, math.max(130, (b:GetFontString():GetStringWidth() or 120) + 24)))
end

local menu = CreateFrame("Frame", "PersonalJourneyTitleMenu", UIParent, "UIDropDownMenuTemplate")
local function Choose(_, n) SendChatMessage(".journey title " .. n, "SAY") end
UIDropDownMenu_Initialize(menu, function()
  local info = UIDropDownMenu_CreateInfo()
  info.text, info.isTitle, info.notCheckable = "Titles of honour", true, true
  UIDropDownMenu_AddButton(info)
  for i, t in ipairs(list) do
    info = UIDropDownMenu_CreateInfo()
    info.text, info.arg1, info.func, info.checked = t, i, Choose, t == borne
    UIDropDownMenu_AddButton(info)
  end
  info = UIDropDownMenu_CreateInfo()
  info.text, info.arg1, info.func, info.checked = "None", 0, Choose, borne == ""
  UIDropDownMenu_AddButton(info)
end, "MENU")

b:SetScript("OnClick", function(self) if #list > 0 then ToggleDropDownMenu(1, nil, menu, self, 0, 0) end end)
Label()
-- no list yet (a realm without it, or it came before the add-on was ready): ask once when the sheet opens
parent:HookScript("OnShow", function()
  Place()
  if not heard then heard = true; SendChatMessage(".journey sync", "SAY") end
end)
b:SetScript("OnEnter", function(self)
  GameTooltip:SetOwner(self, "ANCHOR_TOP")
  GameTooltip:AddLine("Title of honour")
  GameTooltip:AddLine("Given by the folk of the lands you helped (Personal Journey). Others see it under your name.", 1, 1, 1, true)
  GameTooltip:AddLine("Click to choose. Drag to move.", 0.6, 0.6, 0.6)
  GameTooltip:Show()
end)
b:SetScript("OnLeave", function() GameTooltip:Hide() end)

local ev = CreateFrame("Frame")
ev:RegisterEvent("CHAT_MSG_ADDON")
ev:SetScript("OnEvent", function(_, _, prefix, msg, _, sender)
  if prefix ~= PREFIX or sender ~= UnitName("player") then return end
  local head = msg:match("^HTB\t?(.*)$")
  if head then incoming = {}; borne = head; return end
  local t = msg:match("^HTI\t(.+)$")
  if t and incoming then incoming[#incoming + 1] = t; return end
  if msg == "HTE" and incoming then list, incoming, heard = incoming, nil, true; Label() end
end)
