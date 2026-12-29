// cl_vgui_stub.cpp — Minimal non-VGUI stubs for hlsdk-portable cl_dll on overOS
#include "hud.h"
#include "cl_util.h"
#include "vgui_TeamFortressViewport.h"
#include "vgui_ScorePanel.h"
#include "vgui_SpectatorPanel.h"
#include "voice_status.h"

// gViewPort is defined in cdll_int.cpp

int iNumberOfTeamColors = 5;
int iTeamColors[5][3] = {
    { 255, 170, 0 },
    { 153, 204, 255 },
    { 255, 64, 64 },
    { 255, 255, 102 },
    { 153, 255, 153 }
};

void Scheme_Init(void) {}
void VGui_Startup(void) {}
void VGui_Shutdown(void) {}
void *VGui_GetPanel(void) { return nullptr; }
void VGui_ViewportPaintBackground(int extents[4]) { (void)extents; }

void HACK_GetPlayerUniqueID(int iPlayer, char playerID[16]) {
    (void)iPlayer;
    if (playerID) playerID[0] = 0;
}

void ScorePanel::Update(void) {}
void SpectatorPanel::ShowMenu(bool isVisible) { (void)isVisible; }
void SpectatorPanel::EnableInsetView(bool isEnabled) { (void)isEnabled; }

bool TeamFortressViewport::AllowedToPrintText(void) { return true; }
void TeamFortressViewport::HideCommandMenu(void) {}
void TeamFortressViewport::HideScoreBoard(void) {}
void TeamFortressViewport::HideVGUIMenu(void) {}
void TeamFortressViewport::InputPlayerSpecial(void) {}
void TeamFortressViewport::InputSignalHideCommandMenu(void) {}
bool TeamFortressViewport::IsScoreBoardVisible(void) { return false; }
int  TeamFortressViewport::KeyInput(int down, int keynum, const char *pszCurrentBinding) {
    (void)down; (void)keynum; (void)pszCurrentBinding; return 1;
}
bool TeamFortressViewport::SlotInput(int iSlot) { (void)iSlot; return false; }
void TeamFortressViewport::ShowCommandMenu(int menuIndex) { (void)menuIndex; }
void TeamFortressViewport::ShowMOTD(void) {}
void TeamFortressViewport::ShowScoreBoard(void) {}
void TeamFortressViewport::ShowVGUIMenu(int iMenu) { (void)iMenu; }
void TeamFortressViewport::UpdateCursorState(void) {}
void TeamFortressViewport::UpdateOnPlayerInfo(void) {}
void TeamFortressViewport::UpdateSpectatorPanel(void) {}

int TeamFortressViewport::MsgFunc_AllowSpec(const char *, int, void *) { return 1; }
int TeamFortressViewport::MsgFunc_BuildSt(const char *, int, void *) { return 1; }
int TeamFortressViewport::MsgFunc_Detpack(const char *, int, void *) { return 1; }
int TeamFortressViewport::MsgFunc_Feign(const char *, int, void *) { return 1; }
int TeamFortressViewport::MsgFunc_RandomPC(const char *, int, void *) { return 1; }
int TeamFortressViewport::MsgFunc_ResetFade(const char *, int, void *) { return 1; }
int TeamFortressViewport::MsgFunc_ServerName(const char *, int, void *) { return 1; }
int TeamFortressViewport::MsgFunc_SpecFade(const char *, int, void *) { return 1; }
int TeamFortressViewport::MsgFunc_Spectator(const char *, int, void *) { return 1; }
int TeamFortressViewport::MsgFunc_TeamNames(const char *, int, void *) { return 1; }
int TeamFortressViewport::MsgFunc_ValClass(const char *, int, void *) { return 1; }
int TeamFortressViewport::MsgFunc_VGUIMenu(const char *, int, void *) { return 1; }

void CImageLabel::LoadImage(const char *pImageName) { (void)pImageName; }

static CVoiceStatus s_dummy_voice_mgr;
CVoiceStatus *GetClientVoiceMgr(void) { return &s_dummy_voice_mgr; }
CVoiceStatus::CVoiceStatus() {}
CVoiceStatus::~CVoiceStatus() {}
void CVoiceStatus::UpdateSpeakerStatus(int entindex, qboolean bTalking) { (void)entindex; (void)bTalking; }
void CVoiceStatus::CreateEntities(void) {}
bool CVoiceStatus::IsInSquelchMode(void) { return false; }
int  CVoiceStatus::Init(IVoiceStatusHelper *pHelper, vgui::Panel **pParentPanel) { (void)pHelper; (void)pParentPanel; return 1; }
int  CVoiceStatus::VidInit(void) { return 1; }
void CVoiceStatus::Frame(double frametime) { (void)frametime; }
void CVoiceStatus::StartSquelchMode(void) {}
void CVoiceStatus::StopSquelchMode(void) {}
void CVoiceStatus::UpdateServerState(bool bForce) { (void)bForce; }
void CVoiceStatus::HandleVoiceMaskMsg(int iSize, void *pbuf) { (void)iSize; (void)pbuf; }
void CVoiceStatus::HandleReqStateMsg(int iSize, void *pbuf) { (void)iSize; (void)pbuf; }
