-- Titles of honour on the character sheet: in CoA's Titles pane (else under the model) the borne one, a click lists
-- all the hero was given and sets one (.journey title n, no typing). The realm sends the list at login and whenever
-- it changes (HTB/HTI/HTE).
local PREFIX = "PJ"
local list, borne, incoming, heard = {}, "", nil, false

local pane = PaperDollTitlesPane                          -- CoA's Titles tab on the character sheet, when it has one
local b = CreateFrame("Button", "PersonalJourneyTitleButton", pane or PaperDollFrame)
b:SetSize(200, 22)
if pane then
  b:SetPoint("BOTTOM", pane, "BOTTOM", 0, 6)
  b:SetFrameLevel(pane:GetFrameLevel() + 10)
else
  b:SetPoint("BOTTOM", CharacterModelFrame or PaperDollFrame, "BOTTOM", 0, 6)
  b:SetFrameLevel((CharacterModelFrame or PaperDollFrame):GetFrameLevel() + 5)
end
b:SetNormalFontObject("GameFontNormalSmall")
b:SetHighlightFontObject("GameFontHighlightSmall")
local bg = b:CreateTexture(nil, "BACKGROUND")
bg:SetAllPoints()
bg:SetTexture(0, 0, 0, 0.45)
b:Hide()

local function Label()
  if #list == 0 then
    b:SetText("|cffaaaaaaTitles of honour: none yet|r")
  else
    b:SetText("Honour: " .. (borne ~= "" and ("<" .. borne .. ">") or "none borne") .. "  |cffaaaaaa(change)|r")
  end
  b:SetWidth(math.min(230, (b:GetFontString():GetStringWidth() or 120) + 20))
  b:Show()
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
PaperDollFrame:HookScript("OnShow", function()
  if not heard then heard = true; SendChatMessage(".journey sync", "SAY") end
end)
b:SetScript("OnEnter", function(self)
  GameTooltip:SetOwner(self, "ANCHOR_TOP")
  GameTooltip:AddLine("Title of honour")
  GameTooltip:AddLine("Given by the folk of the lands you helped (Personal Journey). Others see it under your name.", 1, 1, 1, true)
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
