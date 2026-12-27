-- Letters from NPCs the hero knows: the mail's Reply button is grey for anyone who is not a player. The server names
-- the writers (LETTERS), and their letters get Reply back; the answer goes to the name, which the server takes.
local PREFIX = "PJ"
local writers = {}

local function Free()
  local id = InboxFrame and InboxFrame.openMailID
  if not id or not OpenMailReplyButton then return end
  local sender = select(3, GetInboxHeaderInfo(id))
  if sender and writers[sender:lower()] then OpenMailReplyButton:Enable() end
end

if OpenMail_Update then hooksecurefunc("OpenMail_Update", Free) end

local ev = CreateFrame("Frame")
ev:RegisterEvent("CHAT_MSG_ADDON")
ev:SetScript("OnEvent", function(_, _, prefix, msg, _, sender)
  if prefix ~= PREFIX or sender ~= UnitName("player") then return end
  local list = msg:match("^LETTERS\t(.*)$")
  if not list then return end
  wipe(writers)
  for name in list:gmatch("[^\t|]+") do writers[name:lower()] = true end   -- tabs now; '|' from older realms
  Free()
end)
