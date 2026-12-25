-- The journal: two books, the diary and the novel, each in volumes. A book reads like a letter (its text is the
-- character's own); while one is open, two pens write the next entry (a diary page or a novel chapter), a third button
-- gives the volume a title, a fourth copies the text out (for Discord and the like) and a fifth writes the newest entry
-- again. In the bags each volume shows its title in the tooltip.
local BOOKS = { ["Adventurer's Journal"] = 0, ["Adventurer's Novel"] = 1 }
local STYLE = { [0] = "Diary", [1] = "Novel" }
local PREFIX = "PJ"

local function Mine() return ItemTextGetItem and BOOKS[ItemTextGetItem() or ""] ~= nil end

local bar = CreateFrame("Frame", "PersonalJournalBar", ItemTextFrame)
bar:SetSize(424, 26)
bar:SetPoint("TOP", ItemTextFrame, "BOTTOM", -12, 58)
bar:SetFrameLevel(ItemTextFrame:GetFrameLevel() + 10)
bar:Hide()

local function Button(text, x, onClick)
  local btn = CreateFrame("Button", nil, bar, "UIPanelButtonTemplate")
  btn:SetSize(80, 22)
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

local diary = Button("Diary entry", -168, function() Pen("diary") end)
local novel = Button("Novel chapter", -84, function() Pen("novel") end)

-- which volume is open: the book's second line says it ("The Diary of Name, Volume 2")
local function OpenVolume()
  local style, vol = (ItemTextGetText() or ""):match("\nThe (%a+) of [^\n]-, Volume (%d+)")
  if not style then return end
  return style:lower(), tonumber(vol)
end

StaticPopupDialogs["PERSONALJOURNAL_TITLE"] = {
  text = "A title for this volume (empty: the first page's title)", button1 = ACCEPT, button2 = CANCEL,
  hasEditBox = 1, maxLetters = 80, timeout = 0, whileDead = 1, hideOnEscape = 1,
  OnAccept = function(self, data)
    local t = (self.editBox:GetText() or ""):gsub("[|\t\n]", "")
    SendChatMessage((".journal title %s %d %s"):format(data.style, data.vol, t), "SAY")
  end,
  EditBoxOnEnterPressed = function(self, data)
    local t = (self:GetText() or ""):gsub("[|\t\n]", "")
    SendChatMessage((".journal title %s %d %s"):format(data.style, data.vol, t), "SAY")
    self:GetParent():Hide()
  end,
  EditBoxOnEscapePressed = function(self) self:GetParent():Hide() end,
}
local titleBtn = Button("Title", 0, function()
  local style, vol = OpenVolume()
  if style then StaticPopup_Show("PERSONALJOURNAL_TITLE", nil, nil, { style = style, vol = vol }) end
end)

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
local copyHead = copy:CreateFontString(nil, "OVERLAY", "GameFontNormal")
copyHead:SetPoint("TOP", 0, -16)
copyHead:SetText("Press Ctrl+C to copy, Esc to close")
local copyScroll = CreateFrame("ScrollFrame", "PersonalJournalCopyScroll", copy, "UIPanelScrollFrameTemplate")
copyScroll:SetPoint("TOPLEFT", 20, -38)
copyScroll:SetPoint("BOTTOMRIGHT", -36, 20)
local box = CreateFrame("EditBox", nil, copyScroll)
box:SetMultiLine(true); box:SetAutoFocus(true); box:SetFontObject(ChatFontNormal); box:SetWidth(390)
box:SetScript("OnEscapePressed", function() copy:Hide() end)
copyScroll:SetScrollChild(box)

local copyBtn = Button("Copy text", 84, function()
  box:SetText(ItemTextGetText() or "")
  copy:Show()
  box:HighlightText(); box:SetFocus()
end)

-- the newest entry of this book's kind, torn out and written again from the same days
StaticPopupDialogs["PERSONALJOURNAL_REWRITE"] = {
  text = "Tear out the newest %s and write it again?", button1 = ACCEPT, button2 = CANCEL,
  timeout = 0, whileDead = 1, hideOnEscape = 1,
  OnAccept = function(self, data)
    if writing then return end
    writing = true
    status:SetText("Writing ...")
    SendChatMessage(".journal rewrite " .. data, "SAY")
  end,
}
local rewriteBtn = Button("Rewrite", 168, function()
  local style = OpenVolume()
  if style then StaticPopup_Show("PERSONALJOURNAL_REWRITE", style == "novel" and "chapter" or "diary page", nil, style) end
end)

-- Pages instead of a scroll: each entry starts on a new page, paragraphs fill a page as far as they fit, a paragraph
-- too long for what is left is split at a sentence. Dark ink on the parchment.
local pager = CreateFrame("Frame", nil, ItemTextFrame)
pager:SetAllPoints(ItemTextScrollFrame)
pager:SetFrameLevel(ItemTextFrame:GetFrameLevel() + 5)
pager:Hide()
local INK = { 0.18, 0.11, 0.05 }
local W, H = 270, 318
local function Font(fs, size)
  fs:SetFont("Fonts\\FRIZQT__.TTF", size)
  fs:SetTextColor(INK[1], INK[2], INK[3])
  fs:SetShadowOffset(0, 0)
  fs:SetJustifyH("LEFT"); fs:SetJustifyV("TOP")
  fs:SetWidth(W)
end
local text = pager:CreateFontString(nil, "OVERLAY")
Font(text, 12)
text:SetPoint("TOPLEFT", pager, "TOPLEFT", 4, -8)
text:SetSpacing(2)
local measure = pager:CreateFontString(nil, "OVERLAY")
Font(measure, 12); measure:SetSpacing(2); measure:Hide()
local counter = pager:CreateFontString(nil, "OVERLAY")
Font(counter, 11); counter:SetWidth(120); counter:SetJustifyH("CENTER")
counter:SetPoint("BOTTOM", pager, "BOTTOM", 0, 4)

local pages, at = {}, 1
local function Fits(s) measure:SetText(s); return measure:GetStringHeight() <= H - 24 end

local function Paginate(all)
  pages = {}
  local blocks = {}
  for line in (all .. "\n"):gmatch("(.-)\n") do
    if line:find("^~ ") then blocks[#blocks + 1] = {} end
    if #blocks == 0 then blocks[1] = {} end
    table.insert(blocks[#blocks], line)
  end
  for _, b in ipairs(blocks) do
    -- the block's paragraphs (blank lines between), then pages of them
    local paras, cur = {}, {}
    for _, line in ipairs(b) do
      if line:match("^%s*$") then
        if #cur > 0 then paras[#paras + 1] = table.concat(cur, "\n"); cur = {} end
      else cur[#cur + 1] = line end
    end
    if #cur > 0 then paras[#paras + 1] = table.concat(cur, "\n") end
    local page = ""
    local function Flush() if page ~= "" then pages[#pages + 1] = page; page = "" end end
    for _, para in ipairs(paras) do
      local try = page == "" and para or (page .. "\n\n" .. para)
      if Fits(try) then page = try
      else
        -- what does not fit goes on sentence by sentence
        local rest = para
        while rest ~= "" do
          local sentence, after = rest:match("^(.-[%.!%?]%s+)(.*)$")
          if not sentence then sentence, after = rest, "" end
          local t = page == "" and sentence or (page .. (page:sub(-1) == " " and "" or "\n\n") .. sentence)
          if Fits(t) or page == "" then page = t; rest = after
          else Flush() end
        end
      end
    end
    Flush()
  end
  if #pages == 0 then pages[1] = all end
end

local prev, nextBtn
local function Show()
  text:SetText(pages[at] or "")
  counter:SetText(at .. " / " .. #pages)
  if at > 1 then prev:Enable() else prev:Disable() end
  if at < #pages then nextBtn:Enable() else nextBtn:Disable() end
end
local function Arrow(label, x, step)
  local btn = CreateFrame("Button", nil, pager, "UIPanelButtonTemplate")
  btn:SetSize(28, 22)
  btn:SetPoint("BOTTOM", pager, "BOTTOM", x, 0)
  btn:SetText(label)
  btn:SetScript("OnClick", function() at = math.max(1, math.min(#pages, at + step)); Show() end)
  return btn
end
prev = Arrow("<", -80, -1)
nextBtn = Arrow(">", 80, 1)
pager:EnableMouseWheel(true)
pager:SetScript("OnMouseWheel", function(_, d) at = math.max(1, math.min(#pages, at - d)); Show() end)

local function Open()
  ItemTextScrollFrame:Hide()
  Paginate(ItemTextGetText() or "")
  at = 1
  pager:Show()
  Show()
end

local ev = CreateFrame("Frame")
ev:RegisterEvent("ITEM_TEXT_READY")
ev:RegisterEvent("ITEM_TEXT_CLOSED")
ev:RegisterEvent("CHAT_MSG_ADDON")
ev:SetScript("OnEvent", function(_, event, prefix, msg, _, sender)
  if event == "ITEM_TEXT_READY" then
    if Mine() then
      bar:Show()
      -- after the game's own handler has filled and shown its scroll
      pager.wait = pager.wait or CreateFrame("Frame")
      pager.wait:SetScript("OnUpdate", function(self) self:SetScript("OnUpdate", nil); Open() end)
    else bar:Hide(); pager:Hide() end
  elseif event == "ITEM_TEXT_CLOSED" then
    bar:Hide(); pager:Hide()
  elseif prefix == PREFIX and sender == UnitName("player") then
    local what, title = msg:match("^JOURNAL\t(%u+)\t?(.*)$")
    if what == "BOOKS" or what == "BOOK" then return end   -- the tooltips' (below)
    if what == "WRITING" then
      writing = true; status:SetText("Writing ...")
    elseif what == "DONE" then
      writing = false
      -- the open book still shows the old text: closing it lets the next opening fetch the new page
      status:SetText("")
      if bar:IsShown() then CloseItemText() end
    elseif what == "FAILED" then
      writing = false; status:SetText("")
    elseif what == "TITLED" then
      if bar:IsShown() then CloseItemText() end
    end
  end
end)

SLASH_PERSONALJOURNAL1 = "/journal"
SlashCmdList.PERSONALJOURNAL = function(arg)
  arg = (arg or ""):lower()
  Pen(arg == "novel" and "novel" or "diary")
end

-- Tooltips: each volume under its own title. The server tells where the books are; after the bags change, the next
-- look at a book asks again.
local where, stale, asked = {}, true, 0
local function Ask()
  if GetTime() - asked < 3 then return end
  asked = GetTime()
  SendChatMessage(".journal books", "SAY")
end
local function Dress(tt, key)
  local first = _G[tt:GetName() .. "TextLeft1"]
  if not first or BOOKS[first:GetText() or ""] == nil then return end
  local b = where[key]
  if stale or not b then Ask() end
  if not b then return end
  first:SetText(b.title)
  tt:AddLine(STYLE[b.style] .. ", Volume " .. b.vol, 0.82, 0.70, 0.48)
  tt:Show()
end
hooksecurefunc(GameTooltip, "SetBagItem", function(tt, bag, slot) Dress(tt, bag .. ":" .. slot) end)
hooksecurefunc(GameTooltip, "SetInventoryItem", function(tt, unit, inv)
  -- the bank's own slots
  if unit == "player" and inv and inv >= 40 and inv <= 67 then Dress(tt, "-1:" .. (inv - 39)) end
end)
local books = CreateFrame("Frame")
books:RegisterEvent("BAG_UPDATE")
books:RegisterEvent("PLAYERBANKSLOTS_CHANGED")
books:RegisterEvent("CHAT_MSG_ADDON")
books:SetScript("OnEvent", function(_, event, prefix, msg, _, sender)
  if event ~= "CHAT_MSG_ADDON" then stale = true return end
  if prefix ~= PREFIX or sender ~= UnitName("player") then return end
  if msg == "JOURNAL\tBOOKS" then
    wipe(where); stale = false
  else
    local bag, slot, style, vol, title = msg:match("^JOURNAL\tBOOK\t(%-?%d+)\t(%d+)\t(%d)\t(%d+)\t(.*)$")
    if bag then where[bag .. ":" .. slot] = { style = tonumber(style), vol = tonumber(vol), title = title } end
  end
end)
