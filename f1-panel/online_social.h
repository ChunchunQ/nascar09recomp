// [online] NOBK.Friends: friends, game invites, lobbies, ranked info (any game).
// Transport: a small UDP socket to the match relay (xam_net.cpp), relay types
// 10 (request, text) and 11 (reply, text "SOC1" + lines). The server knows the
// player from the relay vip + address, like the P2P control channel.
//   requests:  "hi"                               poll (every 3 s)
//              "inv <info hex 120> <name> [...]"   invite friends to my host session
//              "ans <id> <1|0>"                    accept / decline an invite
//   reply:     SOC1
//              F <online 0|1> <playing 0|1> <xuid hex> <name>
//              I <id> <xuid hex> <name> <info hex 120>
// XamShowGameInviteUI (xam_ui.cpp) shows the friend picker; an incoming
// invite pops up a dialog; accepting stores an XINVITE_INFO for
// XInviteGetAcceptedInfo (xlivebase 0x58023) and sends XN_LIVE_INVITE_ACCEPTED.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct ImFont;  // [mk9theme]

namespace rex {
namespace kernel {
namespace xam {

struct SocialFriend {
  std::string name;
  uint64_t xuid = 0;
  bool online = false;
  bool playing = false;
  std::string avatar;   // site path of the profile picture (PNG), "" = none
  std::string country;  // ISO code, "" = unknown
  bool joinable = false;  // hosts an open lobby we can join without an invite
};

struct SocialMe {          // profile card (game independent)
  std::string name, avatar, country;
  int64_t member_since = 0;  // unix time
  int friends = 0;
};

// [f1v2] one player online in the game now (server "O" lines), for the ONLINE tab's list
struct SocialPlayer {
  int state = 0;         // 0 in the menus, 1 searching for a match, 2 in a match, 3 hosting a lobby
  std::string name;
  std::string opponent;  // in a match: who against ("" = not known)
};

struct SocialServer {
  bool have = false;
  int online = 0, searching = 0, live = 0;
  int ping_ms = -1;
  std::vector<SocialPlayer> players;  // [f1v2] who is on now (empty with an older server)
};

// my ranked line for the panel's ONLINE tab (server "Y" line)
struct SocialStats {
  bool have = false;
  int rating = 0, rank = 0, of = 0;   // rank 0 = still in placement
  int won = 0, drawn = 0, lost = 0;
  std::string last5;                  // "WWLDW", newest first
  int streak = 0, placement_left = 0;
};

// result card after a ranked 1v1 (server "R" line)
struct SocialResult {
  uint32_t match_id = 0;
  std::string opponent;
  char result = 'D';                  // W / D / L
  int goals = 0, opp_goals = 0;
  int delta = 0, opp_delta = 0;
  int before = 0, after = 0, opp_before = 0, opp_after = 0;
  int rank_before = 0, rank_after = 0, opp_rank_before = 0, opp_rank_after = 0;
  int streak = 0, bonus = 0, to_next = 0;
};

struct SocialNoticeLog {
  uint32_t id = 0;
  int kind = 0;  // 0 from NOBK, 1 invite declined
  std::string text;
  int64_t at = 0;  // unix time it arrived
};

// [mk9] party (no voice): the server's P / PM / PI lines
struct SocialPartyMember {
  uint64_t xuid = 0;
  std::string name, avatar;
  int state = 0;        // 0 offline, 1 in the menus, 2 in a game
  bool leader = false;
};
struct SocialPartyInvite {
  uint32_t id = 0;
  uint64_t from_xuid = 0;
  std::string from, avatar;
};

struct SocialInvite {
  uint32_t id = 0;
  uint64_t from_xuid = 0;
  std::string from;
  std::string avatar;     // inviter's profile picture path, "" = none
  uint8_t info[60] = {};  // XSESSION_INFO of the inviter's host session (guest byte order)
};

// xam_net.cpp
void OnlineSocialStart();
// [f1offline] F1 / F7 / holding Back open the panel in every game, signed in or not (SETTINGS, CONTROLLER,
// AWARDS work offline; FRIENDS / PARTY say how to sign in). Once; OnlineSocialStart and OnlineSocialSetSettings
// call it, so a title that signs in later or never still has the panel.
void OnlineSocialPanelKeys();
bool OnlineSocialActive();  // the friends channel runs (signed in and online)
std::vector<SocialFriend> OnlineSocialFriends();
void OnlineSocialSendInvite(const std::vector<std::string>& names);
// Join a friend's open lobby without an invite: the server answers with an "A" line
// (the host's session) and we accept it like an invite.
void OnlineSocialJoin(const std::string& name);
void OnlineSocialAnswer(uint32_t id, bool accept);
void OnlineSocialSetHostSession(const uint8_t* info60);
bool OnlineSocialHasHostSession();
void OnlineSocialPoll();  // ask the server now (panel opened)
bool OnlineSocialAcceptedInfo(uint8_t* out84);  // XINVITE_INFO, guest byte order
// [livemsgs] xlivebase_app.cpp: the title muted this player (XUserMuteListAdd), e.g. for voice.
bool OnlineSocialIsMuted(uint64_t xuid);
// [voice] xam_voice.cpp: the title has a voice object and the PC microphone / speaker are open; the microphone
// hears speech now (push-to-talk held). For an F1 / HUD indicator.
bool OnlineVoiceActive();
bool OnlineVoiceTalking();
void OnlineSocialSetAccepted(const SocialInvite& inv);
std::vector<SocialInvite> OnlineSocialPending();   // invites not answered yet (newest first)
void OnlineSocialAccept(uint32_t id);               // answer yes + XN_LIVE_INVITE_ACCEPTED
void OnlineSocialDecline(uint32_t id);
// Profile picture bytes (PNG) for a site path; false while it is still downloading (queued).
bool OnlineSocialAvatar(const std::string& path, std::vector<uint8_t>* png);
SocialMe OnlineSocialMe();
SocialServer OnlineSocialServer();
SocialStats OnlineSocialStats();
bool OnlineSocialInGame();   // in a started online game (server "G" line)
std::vector<SocialNoticeLog> OnlineSocialNotices();  // newest first, this session
// [mk9] party (xam_net.cpp). The F1 panel shows its PARTY tab once the title used a XamParty* call.
std::vector<SocialPartyMember> OnlineSocialParty();          // empty = not in a party
std::vector<SocialPartyInvite> OnlineSocialPartyInvites();   // party invites not answered yet
void OnlineSocialPartyInvite(const std::string& name);
void OnlineSocialPartyAnswer(uint32_t id, bool accept);
void OnlineSocialPartyLeave();
void OnlineSocialPartyKick(const std::string& name);
void OnlineSocialPartyUsed();                                // the title called XamParty*
bool OnlineSocialPartyTab();
// xam_ui.cpp
void OnlineSocialToast(const SocialInvite& inv);   // top-right notification + sound, never blocks the game
void OnlineSocialToastDismiss(uint32_t id);       // answered: take its notification off the screen
// notice from the server: kind 0 = from NOBK (yellow), 1 = your invite was declined
void OnlineSocialNotice(uint32_t id, int kind, const std::string& text);
void OnlineSocialStartPadWatch();                  // hold Back on a controller: open the panel
void OnlineSocialOpenGuide();                       // F1: friends panel (opens / closes)
void OnlineSocialOpenAchievements();                // F7: the panel on its Achievements tab
void OnlineSocialResult(const SocialResult& r);     // ranked result card (bottom of the screen)
void OnlineSocialStripTick();                       // after each poll: the "F1 NOBK.FRIENDS" strip in menus
// Portraits drawn over the game (MK9 King of the Hill): n names, xyr = n x {x, y, radius} as fractions of the game's
// 16:9 picture (radius of its height), ring = n x {0 white, 1 gold} or null. Call every frame; hidden 0.5 s after
// the last call (n = 0 hides at once).
void OnlineSocialSetPortraits(const char* const* names, const float* xyr, const int* ring, int n);

// [mk9theme] the title's fonts for the F1 panel (call from OnConfigureFonts): body text and titles.
// nullptr = the biggest font in the ImGui atlas (default). Look: cvar online_panel_theme ("" or "kombat").
void OnlineSocialSetFonts(ImFont* body, ImFont* title);
// [achtoast] the achievement card (top right, every game): draw it each frame while it shows. age / seconds: how long
// it has shown / will show; icon: the achievement picture (ImTextureID) or null; first_frame plays the sound.
void OnlineAchievementCard(float age, float seconds, uint32_t id, const std::string& name, const std::string& desc,
                           uint32_t gamerscore, void* icon, bool first_frame);

// [mk9settings] F1 panel SETTINGS tab (shown only when a title sets it). rows(): what to show now, read every
// frame; activate(row, dir): A / Enter (+1) or X / Del (-1) on a row; true = close the panel (e.g. the row
// [mk9nav] dir +2 / -2: right / left on the selected row (step its value; rows that are actions should act
// only on +1). Left / right switch tabs only from the tab bar (up from the first row) or with LB / RB.
// opened the title's own dialog). Called on the UI thread.
struct SocialSettingRow {
  std::string label;
  std::string value;
  std::string hint;
  // [mk9preview] a picture of what the current value does (a PNG / JPEG file path, 16:9 is best), shown beside the
  // panel while the row is selected. Empty = none. Titles pick the file per value, so left / right changes it.
  std::string image;
  // [f1v2] The NOBK F1 system (every game, see docs/notes/NOTE_FOR_GAMES_F1_SYSTEM.md):
  int tab = 0;          // 0 the SETTINGS tab, 1 the CONTROLLER tab (shown when a row has tab 1)
                        // [gfxtab] 2 the GRAPHICS tab (shown when a row has tab 2)
  bool edit = false;    // a value: Enter / A selects it (a glowing frame), left / right change it, Enter / A again
                        // (or Back / B) goes back to the rows; left / right otherwise switch tabs.
                        // false: an action (Enter acts), or an older title's row (left / right step it as before).
  bool child = false;   // a sub-setting of the row above (e.g. "DLSS mode" under Upscaling): drawn indented
  std::string section;  // a heading drawn above this row ("DUALSENSE")
  // [f1polish] every value's picture side by side (the current one framed), instead of only the current one: the
  // player compares without changing the value. images[i] goes with image_labels[i] (the value labels).
  std::vector<std::string> images;
  std::vector<std::string> image_labels;
};
struct SocialSettingsProvider {
  std::vector<SocialSettingRow> (*rows)() = nullptr;
  bool (*activate)(int row, int dir) = nullptr;
  // [f1v2] this build's patch notes, one change per line (shown at the bottom of the ONLINE tab); nullptr = none
  std::string (*patch_notes)() = nullptr;
};
void OnlineSocialSetSettings(const SocialSettingsProvider& provider);
void OnlineSocialOpenSettings();  // opens the panel on the SETTINGS tab
void OnlineSocialOpenController();  // [f1v2] opens the panel on the CONTROLLER tab
void OnlineSocialOpenTab(int tab);  // [gfxtab] opens the panel on that tab (5 SETTINGS, 6 CONTROLLER, 7 GRAPHICS)

}  // namespace xam
}  // namespace kernel
}  // namespace rex
