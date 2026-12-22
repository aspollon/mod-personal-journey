-- The saga's choices: when an act ends the hero decides how the story goes on. The server sends the question (in
-- pieces, addon messages being short) and two ways; a click answers with .journey choose 1 or 2.
local PREFIX = "PJ"

local f = CreateFrame("Frame", "PersonalJourneyChoice", UIParent)
f:SetSize(420, 190)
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

local text = f:CreateFontString(nil, "OVERLAY", "GameFontHighlight")
text:SetPoint("TOPLEFT", 24, -46)
text:SetPoint("TOPRIGHT", -24, -46)
text:SetJustifyH("CENTER")
text:SetJustifyV("TOP")

local function Way(x, n)
  local b = CreateFrame("Button", nil, f, "UIPanelButtonTemplate")
  b:SetSize(176, 26)
  b:SetPoint("BOTTOM", x, 20)
  b:SetScript("OnClick", function()
    SendChatMessage(".journey choose " .. n, "SAY")
    f:Hide()
  end)
  return b
end
local a, b = Way(-92, 1), Way(92, 2)

local question = ""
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
  local optA, optB = msg:match("^DECIDE\t([^\t]*)\t(.*)$")
  if optA then
    text:SetText(question)
    a:SetText(optA)
    b:SetText(optB)
    f:SetHeight(math.max(150, text:GetStringHeight() + 110))
    question = ""
    f:Show()
    PlaySound("igQuestListOpen")
  elseif msg == "DECIDED" then
    f:Hide()
  end
end)
