-- The saga's choices (an act ends, or news comes) and a quest giver's two ways: the server sends the scene and both
-- ways in pieces (addon messages being short); a click answers with .journey choose 1|2 or .journey way 1|2.
local PREFIX = "PJ"

local W, PAD = 580, 26
local f = CreateFrame("Frame", "PersonalJourneyChoice", UIParent)
f:SetSize(W, 190)
f:SetPoint("CENTER", 0, 120)
f:SetFrameStrata("DIALOG")
f:SetBackdrop({ bgFile = "Interface\\DialogFrame\\UI-DialogBox-Background", edgeFile = "Interface\\DialogFrame\\UI-DialogBox-Border",
                tile = true, tileSize = 32, edgeSize = 32, insets = { left = 11, right = 12, top = 12, bottom = 11 } })
f:EnableMouse(true)
f:SetMovable(true)
f:RegisterForDrag("LeftButton")
f:SetScript("OnDragStart", f.StartMoving)
f:SetScript("OnDragStop", f.StopMovingOrSizing)
f:Hide()
tinsert(UISpecialFrames, "PersonalJourneyChoice")   -- Escape puts it away; the server asks again later

local head = f:CreateFontString(nil, "OVERLAY", "GameFontNormalLarge")
head:SetPoint("TOP", 0, -20)
head:SetText("A Choice")

-- a font string wraps only with a width and a height: measured after the text is set
local function Wrap(fs, width, s)
  fs:SetWidth(width); fs:SetHeight(1000); fs:SetText(s or "")
  local h = math.ceil(fs:GetStringHeight()) + 2
  fs:SetHeight(h)
  return h
end

-- what happened (the scene the storyteller tells first), then the question itself in gold
local scene = f:CreateFontString(nil, "OVERLAY", "GameFontHighlight")
scene:SetJustifyH("LEFT")
scene:SetJustifyV("TOP")
scene:SetSpacing(2)
local text = f:CreateFontString(nil, "OVERLAY", "GameFontNormal")
text:SetJustifyH("CENTER")
text:SetJustifyV("TOP")

-- each way is a card of its own under the question: its number, and its whole text over as many lines as it needs
local function Way(n)
  local b = CreateFrame("Button", nil, f)
  b:SetWidth(W - 2 * PAD)
  b:SetBackdrop({ bgFile = "Interface\\Tooltips\\UI-Tooltip-Background", edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
                  tile = true, tileSize = 16, edgeSize = 14, insets = { left = 4, right = 4, top = 4, bottom = 4 } })
  b:SetBackdropColor(0.10, 0.07, 0.04, 0.9)
  b:SetBackdropBorderColor(0.75, 0.6, 0.3, 1)
  b:SetHighlightTexture("Interface\\QuestFrame\\UI-QuestTitleHighlight", "ADD")
  b.num = b:CreateFontString(nil, "OVERLAY", "GameFontNormalLarge")
  b.num:SetPoint("TOPLEFT", 12, -9)
  b.num:SetText(n .. ".")
  b.label = b:CreateFontString(nil, "OVERLAY", "GameFontHighlight")
  b.label:SetPoint("TOPLEFT", 36, -10)
  b.label:SetJustifyH("LEFT")
  b.label:SetJustifyV("TOP")
  b:SetScript("OnClick", function()
    SendChatMessage(f.command .. " " .. n, "SAY")
    f:Hide()
  end)
  b:SetScript("OnEnter", function(self) self:SetBackdropBorderColor(1, 0.82, 0, 1) end)
  b:SetScript("OnLeave", function(self) self:SetBackdropBorderColor(0.75, 0.6, 0.3, 1) end)
  return b
end
local a, b = Way(1), Way(2)

local function Show(q, optA, optB, title, command)
  head:SetText(title or "A Choice")
  f.command = command or ".journey choose"
  -- the realm sends "scene\n\nquestion"; an older one the question alone
  local story, ask = q:match("^(.*)\n\n(.-)$")
  if not story then story, ask = "", q end
  local y = 48
  scene:ClearAllPoints(); scene:SetPoint("TOP", f, "TOP", 0, -y)
  if story ~= "" then
    y = y + Wrap(scene, W - 2 * PAD, story) + 12
    scene:Show()
  else
    scene:Hide()
  end
  text:ClearAllPoints(); text:SetPoint("TOP", f, "TOP", 0, -y)
  y = y + Wrap(text, W - 2 * PAD, ask) + 14
  for _, w in ipairs({ { a, optA }, { b, optB } }) do
    local card, s = w[1], w[2]
    local h = math.max(34, Wrap(card.label, W - 2 * PAD - 48, s) + 20)
    card:SetHeight(h)
    card:ClearAllPoints(); card:SetPoint("TOP", f, "TOP", 0, -y)
    y = y + h + 8
  end
  f:SetHeight(y + 14)
  f:Show()
  PlaySound("igQuestListOpen")
end

local question, wayA, wayB = "", "", ""
local giverScene, giverA, giverB = "", "", ""
local ev = CreateFrame("Frame")
ev:RegisterEvent("CHAT_MSG_ADDON")
ev:SetScript("OnEvent", function(_, _, prefix, msg, _, sender)
  if prefix ~= PREFIX or sender ~= UnitName("player") then return end
  local herald = msg:match("^HERALD\t(.*)$")
  if herald then
    -- the raid warning's place and size, without its alarm sound
    RaidNotice_AddMessage(RaidWarningFrame, herald, { r = 1, g = 0.82, b = 0 })
    return
  end
  local part = msg:match("^DECIDEQ\t(.*)$")
  if part then question = question .. part return end
  part = msg:match("^DECIDEA\t(.*)$")
  if part then wayA = wayA .. part return end
  part = msg:match("^DECIDEB\t(.*)$")
  if part then wayB = wayB .. part return end
  part = msg:match("^WAYQ\t(.*)$")
  if part then giverScene = giverScene .. part return end
  part = msg:match("^WAYA\t(.*)$")
  if part then giverA = giverA .. part return end
  part = msg:match("^WAYB\t(.*)$")
  if part then giverB = giverB .. part return end
  local giver = msg:match("^WAY\t(.*)$")
  if giver then
    -- a quest giver's trouble, told in their own words, and the two ways they named
    Show(giverScene .. "\n\nWhich way will you take?", giverA, giverB, giver, ".journey way")
    giverScene, giverA, giverB = "", "", ""
    return
  end
  if msg == "WAYGONE" then
    if f.command == ".journey way" then f:Hide() end
    return
  end
  local optA, optB = msg:match("^DECIDE\t([^\t]*)\t(.*)$")
  if optA then
    -- whole options came in pieces; an older realm sends only the short ones here
    Show(question, wayA ~= "" and wayA or optA, wayB ~= "" and wayB or optB)
    question, wayA, wayB = "", "", ""
  elseif msg == "DECIDED" then
    if f.command ~= ".journey way" then f:Hide() end
  end
end)
