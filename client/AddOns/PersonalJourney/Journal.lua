-- The journal: the book reads like a letter (its text is the character's own); while it is open, two pens write the
-- next entry (a diary page or a novel chapter) and a third button copies the text out, for Discord and the like.
local BOOK = "Adventurer's Journal"
local PREFIX = "PJ"

local function Mine() return ItemTextGetItem and ItemTextGetItem() == BOOK end

local bar = CreateFrame("Frame", "PersonalJournalBar", ItemTextFrame)
bar:SetSize(300, 26)
bar:SetPoint("TOP", ItemTextFrame, "BOTTOM", -12, 58)
bar:SetFrameLevel(ItemTextFrame:GetFrameLevel() + 10)
bar:Hide()

local function Button(text, x, onClick)
  local btn = CreateFrame("Button", nil, bar, "UIPanelButtonTemplate")
  btn:SetSize(96, 22)
  btn:SetPoint("CENTER", bar, "CENTER", x, 0)
  btn:SetText(text)
  btn:SetScript("OnClick", onClick)
  return btn
end

local status = bar:CreateFontString(nil, "OVERLAY", "GameFontNormalSmall")
status:SetPoint("BOTTOM", bar, "TOP", 0, 2)

local writing = false
local function Pen(style)
  if writing then return end
  writing = true
  status:SetText("Writing ...")
  SendChatMessage(".journal " .. style, "SAY")
end

local diary = Button("Diary entry", -100, function() Pen("diary") end)
local novel = Button("Novel chapter", 0, function() Pen("novel") end)

-- the copy window: the whole text, marked, ready for Ctrl+C
local copy = CreateFrame("Frame", "PersonalJournalCopy", UIParent)
copy:SetSize(460, 360)
copy:SetPoint("CENTER")
copy:SetFrameStrata("DIALOG")
copy:SetBackdrop({ bgFile = "Interface\\DialogFrame\\UI-DialogBox-Background", edgeFile = "Interface\\DialogFrame\\UI-DialogBox-Border",
                   tile = true, tileSize = 32, edgeSize = 32, insets = { left = 11, right = 12, top = 12, bottom = 11 } })
copy:EnableMouse(true); copy:SetMovable(true); copy:RegisterForDrag("LeftButton")
copy:SetScript("OnDragStart", copy.StartMoving); copy:SetScript("OnDragStop", copy.StopMovingOrSizing)
copy:Hide()
tinsert(UISpecialFrames, "PersonalJournalCopy")
local head = copy:CreateFontString(nil, "OVERLAY", "GameFontNormal")
head:SetPoint("TOP", 0, -16)
head:SetText("Press Ctrl+C to copy, Esc to close")
local scroll = CreateFrame("ScrollFrame", "PersonalJournalCopyScroll", copy, "UIPanelScrollFrameTemplate")
scroll:SetPoint("TOPLEFT", 20, -38)
scroll:SetPoint("BOTTOMRIGHT", -36, 20)
local box = CreateFrame("EditBox", nil, scroll)
box:SetMultiLine(true); box:SetAutoFocus(true); box:SetFontObject(ChatFontNormal); box:SetWidth(390)
box:SetScript("OnEscapePressed", function() copy:Hide() end)
scroll:SetScrollChild(box)

local copyBtn = Button("Copy text", 100, function()
  box:SetText(ItemTextGetText() or "")
  copy:Show()
  box:HighlightText(); box:SetFocus()
end)

local ev = CreateFrame("Frame")
ev:RegisterEvent("ITEM_TEXT_READY")
ev:RegisterEvent("ITEM_TEXT_CLOSED")
ev:RegisterEvent("CHAT_MSG_ADDON")
ev:SetScript("OnEvent", function(_, event, prefix, msg, _, sender)
  if event == "ITEM_TEXT_READY" then
    if Mine() then bar:Show() else bar:Hide() end
  elseif event == "ITEM_TEXT_CLOSED" then
    bar:Hide()
  elseif prefix == PREFIX and sender == UnitName("player") then
    local what, title = msg:match("^JOURNAL\t(%u+)\t?(.*)$")
    if what == "WRITING" then
      writing = true; status:SetText("Writing ...")
    elseif what == "DONE" then
      writing = false
      -- the open book still shows the old text: closing it lets the next opening fetch the new page
      status:SetText("")
      if bar:IsShown() then CloseItemText() end
    elseif what == "FAILED" then
      writing = false; status:SetText("")
    end
  end
end)

SLASH_PERSONALJOURNAL1 = "/journal"
SlashCmdList.PERSONALJOURNAL = function(arg)
  arg = (arg or ""):lower()
  Pen(arg == "novel" and "novel" or "diary")
end
