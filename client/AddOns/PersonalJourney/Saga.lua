-- The saga's choices (an act ends, or news comes): the server sends where it comes from, the scene and both ways in
-- pieces (addon messages being short); a click answers with .journey choose 1|2, a line of one's own with .journey answer. A quest giver's two ways go into
-- the giver's own talk window instead (WSQ/WSNPC); the older WAY window stays for an older realm.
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
-- where the choice comes from: news someone tells, an act's end, a consequence of an earlier choice
local source = f:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
source:SetPoint("TOP", head, "BOTTOM", 0, -4)
source:SetTextColor(0.85, 0.75, 0.55)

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
  b.rep = b:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")   -- what this way does to your standing
  b.rep:SetJustifyH("LEFT")
  b.rep:SetJustifyV("TOP")
  b:SetScript("OnClick", function()
    SendChatMessage(f.command .. " " .. n, "SAY")
    f:Hide()
  end)
  b:SetScript("OnEnter", function(self) self:SetBackdropBorderColor(1, 0.82, 0, 1) end)
  b:SetScript("OnLeave", function(self) self:SetBackdropBorderColor(0.75, 0.6, 0.3, 1) end)
  return b
end
local a, b = Way(1), Way(2)

-- or neither: the hero says it in their own words, and the realm finds what comes of that
local own = CreateFrame("EditBox", "PersonalJourneyOwnWords", f, "InputBoxTemplate")
own:SetHeight(22)
own:SetWidth(W - 2 * PAD - 110)
own:SetAutoFocus(false)
own:SetMaxLetters(220)
local ownHint = own:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
ownHint:SetPoint("LEFT", 2, 0)
ownHint:SetText("... or say it in your own words")
local say = CreateFrame("Button", nil, f, "UIPanelButtonTemplate")
say:SetWidth(90); say:SetHeight(22)
say:SetPoint("LEFT", own, "RIGHT", 8, 0)
say:SetText("Say it")
local function SayIt()
  local words = own:GetText():gsub("[\r\n|]", " "):gsub("^%s+", ""):gsub("%s+$", "")
  if #words < 3 then return end
  own:SetText(""); own:ClearFocus()
  SendChatMessage(".journey answer " .. words, "SAY")
  f:Hide()
end
say:SetScript("OnClick", SayIt)
own:SetScript("OnEnterPressed", SayIt)
own:SetScript("OnEscapePressed", function(self) self:ClearFocus() end)
own:SetScript("OnTextChanged", function(self) if self:GetText() == "" then ownHint:Show() else ownHint:Hide() end end)

-- the realm's reputation preview of one way ("name~delta~rank now~rank after~in rank~rank size;..."): each faction on
-- a line, gain green and loss red, the standing it leaves you at, and a warning when it moves you up or down a rank
local function RepLines(spec)
  local out = {}
  for entry in (spec or ""):gmatch("[^;]+") do
    local name, delta, r0, r1, inRank, size = strsplit("~", entry)
    delta, r0, r1 = tonumber(delta) or 0, tonumber(r0) or 0, tonumber(r1) or 0
    local label = _G["FACTION_STANDING_LABEL" .. (r1 + 1)] or ""
    local line = (delta > 0 and "|cff40ff40+" or "|cffff5050") .. delta .. " " .. name .. "|r  |cffaaaaaa" .. label ..
                 " " .. (inRank or "?") .. "/" .. (size or "?") .. "|r"
    if r1 ~= r0 then
      local was = _G["FACTION_STANDING_LABEL" .. (r0 + 1)] or ""
      line = line .. (r1 > r0 and "  |cff40ff40(" or "  |cffff5050(") .. was .. " -> " .. label .. "!)|r"
    end
    out[#out + 1] = line
  end
  return table.concat(out, "\n")
end
local repA, repB = "", ""

-- read aloud through Companion Voice: the speaker's people and sex from the client (CoA64), else a storyteller
local function Voice(text, name, guid)
  local CV = CompanionVoice
  if not (CV and CV.preview and CV.voiceFor and text and text:find("%a")) then return end
  local sex, race = 2, nil
  if name and CV.npcInfo then                             -- also when the speaker is out of sight: known by name
    race, sex = CV.npcInfo(name, guid)
  elseif guid and AFKUnitInfo then
    local s, r = AFKUnitInfo(guid)
    if s == 2 or s == 3 then sex = s end
    race = r and CV.raceVoice and CV.raceVoice(r) or nil
  end
  local take, variant = CV.voiceFor(name or "The Storyteller", race, sex)
  if CV.heard then CV.heard("saga", name, guid, race, sex, take, variant) end
  if not take then return end
  if CV.stop then CV.stop() end
  CV.preview(take, variant, text)
end
f:HookScript("OnHide", function() if CompanionVoice and CompanionVoice.stop then CompanionVoice.stop() end end)

local repA0, repB0 = "", ""   -- the standing that belongs to the choice shown
local function Show(q, optA, optB, title, command, from)
  head:SetText(title or "A Choice")
  f.command = command or ".journey choose"
  -- the realm sends "scene\n\nquestion"; an older one the question alone
  local story, ask = q:match("^(.*)\n\n(.-)$")
  if not story then story, ask = "", q end
  local y = 48
  if from and from ~= "" then
    source:SetWidth(W - 2 * PAD); source:SetText(from); source:Show()
    y = y + math.ceil(source:GetStringHeight()) + 8
  else
    source:Hide()
  end
  scene:ClearAllPoints(); scene:SetPoint("TOP", f, "TOP", 0, -y)
  if story ~= "" then
    y = y + Wrap(scene, W - 2 * PAD, story) + 12
    scene:Show()
  else
    scene:Hide()
  end
  text:ClearAllPoints(); text:SetPoint("TOP", f, "TOP", 0, -y)
  y = y + Wrap(text, W - 2 * PAD, ask) + 14
  local reps = command == nil and { repA0, repB0 } or { "", "" }   -- only the saga's choices touch your standing
  for i, w in ipairs({ { a, optA }, { b, optB } }) do
    local card, s = w[1], w[2]
    local h = math.max(34, Wrap(card.label, W - 2 * PAD - 48, s) + 20)
    local lines = RepLines(reps[i])
    card.rep:ClearAllPoints(); card.rep:SetPoint("TOPLEFT", card.label, "BOTTOMLEFT", 0, -4)
    if lines ~= "" then
      h = h + Wrap(card.rep, W - 2 * PAD - 48, lines) + 4
      card.rep:Show()
    else
      card.rep:Hide()
    end
    card:SetHeight(h)
    card:ClearAllPoints(); card:SetPoint("TOP", f, "TOP", 0, -y)
    y = y + h + 8
  end
  if command == nil then
    own:ClearAllPoints(); own:SetPoint("TOPLEFT", f, "TOPLEFT", PAD + 8, -(y + 4)); own:Show(); say:Show()
    y = y + 34
  else
    own:Hide(); say:Hide()
  end
  f:SetHeight(y + 14)
  f:Show()
  PlaySound("igQuestListOpen")
  local said = (story ~= "" and (story .. " ") or "") .. ask .. " One: " .. (optA or "") .. ". Two: " .. (optB or "") .. "."
  local npc = UnitExists("npc") and UnitName("npc")
  if title and npc and title:find(npc, 1, true) then Voice(said, npc, UnitGUID("npc")) else Voice(said, nil, nil) end
end

-- A choice never comes up over a task or a talk being read, nor in a fight: it waits until those windows are closed.
local waiting, waited = nil, 0
local function Busy()
  return UnitExists("npc") or UnitExists("questnpc") or UnitAffectingCombat("player") or (QuestFrame and QuestFrame:IsShown())
      or (GossipFrame and GossipFrame:IsShown()) or (MerchantFrame and MerchantFrame:IsShown()) or (MailFrame and MailFrame:IsShown())
end
local later = CreateFrame("Frame")
later:Hide()
later:SetScript("OnUpdate", function(self, dt)
  waited = waited + dt
  if waited < 1 then return end   -- a full second of quiet: one window often follows another
  if Busy() then waited = 0 return end
  self:Hide()
  local w = waiting
  waiting = nil
  if w then Show(w[1], w[2], w[3], nil, nil, w[4]) end
end)

local question, wayA, wayB, from = "", "", "", ""

-- A quest giver's two ways: their scene stands where their greeting would, and the two ways are the tasks listed
-- under it, named after what the hero would do. Shown only while both are listed for that very giver.
local ways = { scene = "", npc = nil, a = nil, b = nil, pending = "" }
local function Listed(titles)
  local hits = 0
  for _, t in ipairs(titles) do if t == ways.a or t == ways.b then hits = hits + 1 end end
  return hits > 0
end
local function TellWays(fs, titles)
  if ways.npc and UnitGUID("npc") == ways.npc and ways.scene ~= "" and fs and Listed(titles) then
    fs:SetText(ways.scene)
    if ways.told ~= ways.scene then
      ways.told = ways.scene
      Voice(ways.scene, UnitName("npc"), UnitGUID("npc"))
    end
  end
end
-- the window may already be open: the realm sends the two ways right after it lists them
local function TellOpenWindow(event)
  local titles = {}
  if event == "GOSSIP_SHOW" or (not event and GossipFrame and GossipFrame:IsShown()) then
    local list = { GetGossipAvailableQuests() }
    for i = 1, #list, 3 do titles[#titles + 1] = list[i] end   -- title, level, trivial per quest (3.3.5)
    TellWays(GossipGreetingText, titles)
  elseif event == "QUEST_GREETING" or (not event and QuestFrameGreetingPanel and QuestFrameGreetingPanel:IsShown()) then
    for i = 1, GetNumAvailableQuests() do titles[#titles + 1] = GetAvailableTitle(i) end
    TellWays(GreetingText, titles)
  end
end
local gossip = CreateFrame("Frame")
gossip:RegisterEvent("GOSSIP_SHOW")
gossip:RegisterEvent("QUEST_GREETING")
gossip:SetScript("OnEvent", function(_, event) TellOpenWindow(event) end)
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
  part = msg:match("^WSQ\t(.*)$")
  if part then ways.pending = ways.pending .. part return end
  local npc, ta, tb = msg:match("^WSNPC\t([^\t]*)\t([^\t]*)\t(.*)$")
  if npc then
    ways.scene, ways.npc, ways.a, ways.b, ways.pending = ways.pending, npc, ta, tb, ""
    TellOpenWindow(nil)
    return
  end
  if msg == "WSGONE" then
    ways.scene, ways.npc, ways.a, ways.b, ways.pending = "", nil, nil, nil, ""
    return
  end
  part = msg:match("^DECIDEFROM\t(.*)$")
  if part then from = part return end
  local ra, rb = msg:match("^DECIDEREP\t([^\t]*)\t?(.*)$")
  if ra then repA, repB = ra, rb or "" return end
  part = msg:match("^WAYQ\t(.*)$")
  if part then giverScene = giverScene .. part return end
  part = msg:match("^WAYA\t(.*)$")
  if part then giverA = giverA .. part return end
  part = msg:match("^WAYB\t(.*)$")
  if part then giverB = giverB .. part return end
  local giver = msg:match("^WAY\t(.*)$")
  if giver then
    -- a quest giver's trouble, told in their own words, and the two ways they named
    Show(giverScene .. "\n\nWhich way will you take?", giverA, giverB, giver, ".journey way", nil)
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
    repA0, repB0 = repA, repB
    waiting, waited = { question, wayA ~= "" and wayA or optA, wayB ~= "" and wayB or optB, from }, 0
    later:Show()
    question, wayA, wayB, from, repA, repB = "", "", "", "", "", ""
  elseif msg:match("^REPLY\t") then
    Voice(msg:match("^REPLY\t(.*)$"), nil, nil)
  elseif msg == "DECIDED" then
    waiting = nil
    later:Hide()
    if f.command ~= ".journey way" then f:Hide() end
  end
end)
